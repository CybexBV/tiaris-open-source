/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * tiaris-exam-dock: the student's only launcher in the GNOME Kiosk exam
 * session. It decides nothing. The root broker decides what is allowed and
 * the compositor recognises this program by its unit cgroup and executable,
 * then places it. The dock only renders broker `state`, sends `open` and
 * `a11y` requests, shows the countdown and toggles the accessibility keys.
 *
 * It never spawns processes, opens user files, URLs or dialogs, and has no
 * file chooser. Broker protocol: plan §2.5 (u32 little-endian length, then
 * UTF-8 JSON, at most 65,536 bytes).
 *
 * Build with -DTIARIS_DOCK_NO_UI to get only the pure model and protocol
 * code (dock-test/model_test.c includes this file that way).
 */
#include <glib.h>
#include <json-glib/json-glib.h>
#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#define DOCK_FRAME_MAX 65536u
#define DOCK_FINAL_MINUTES 5
#define DOCK_ID_MAX 128
#define DOCK_DEFAULT_HEIGHT 56
#define DOCK_SOCKET_PATH "/run/tiaris-exam/broker.sock"

/* ------------------------------------------------------------------------
 * Strings. English only; every user-visible string lives here so a
 * translation table can replace this one later.
 * ---------------------------------------------------------------------- */
static const struct {
  const char *window_title, *connecting, *countdown, *countdown_ended, *countdown_unknown;
  const char *countdown_name, *final_announce, *ended_announce;
  const char *items_group, *kind_website, *kind_app, *kind_tool, *running, *focused;
  const char *opening, *err_not_allowed, *err_unavailable, *err_failed, *err_unauthorized;
  const char *err_connection, *err_generic, *a11y_button, *a11y_menu, *shortcut;
  const char *screen_reader, *magnifier, *high_contrast, *large_text;
  const char *screen_reader_failed, *settings_unavailable;
} S = {
  .window_title = "Exam dock",
  .connecting = "Connecting…",
  /* %s: local end time HH:MM; %d: whole minutes left, rounded up. */
  .countdown = "Ends %s · %d min left",
  .countdown_ended = "Ended %s · time is up",
  .countdown_unknown = "End time unknown",
  .countdown_name = "Exam time",
  .final_announce = "%d min left. Save your work.",
  .ended_announce = "Exam time is up.",
  .items_group = "Exam items",
  .kind_website = "Website",
  .kind_app = "App",
  .kind_tool = "Tool",
  .running = "running",
  .focused = "in front",
  .opening = "Opening %s…",
  .err_not_allowed = "This item is not allowed in this exam.",
  .err_unavailable = "This item is not available right now.",
  .err_failed = "This item could not be opened. Try again.",
  .err_unauthorized = "The exam service refused the dock.",
  .err_connection = "Lost contact with the exam service. Try again.",
  .err_generic = "Something went wrong. Try again.",
  .a11y_button = "Accessibility",
  .a11y_menu = "Accessibility options",
  .shortcut = "Shortcut: %s",
  .screen_reader = "Screen reader",
  .magnifier = "Magnifier",
  .high_contrast = "High contrast",
  .large_text = "Large text",
  .screen_reader_failed = "The screen reader could not be changed. Try again.",
  .settings_unavailable = "This setting is not available.",
};

/* ------------------------------------------------------------------------
 * Model
 * ---------------------------------------------------------------------- */
typedef enum { DOCK_KIND_WEBSITE, DOCK_KIND_APP, DOCK_KIND_TOOL } DockKind;

typedef struct {
  gchar *id, *label;
  DockKind kind;
  gboolean running, focused;
} DockItem;

typedef struct {
  gchar *sitting_name;
  gint64 ends_at_ms;
  GPtrArray *items; /* DockItem* */
  gboolean screen_reader;
} DockState;

static void dock_item_free(gpointer data) {
  DockItem *item = data;
  g_free(item->id);
  g_free(item->label);
  g_free(item);
}

static void dock_state_free(DockState *state) {
  if (!state) return;
  g_free(state->sitting_name);
  g_ptr_array_unref(state->items);
  g_free(state);
}
G_DEFINE_AUTOPTR_CLEANUP_FUNC(DockState, dock_state_free)

static const char *dock_kind_name(DockKind kind) {
  switch (kind) {
  case DOCK_KIND_WEBSITE: return S.kind_website;
  case DOCK_KIND_APP: return S.kind_app;
  default: return S.kind_tool;
  }
}

static const char *dock_kind_css(DockKind kind) {
  switch (kind) {
  case DOCK_KIND_WEBSITE: return "website";
  case DOCK_KIND_APP: return "app";
  default: return "tool";
  }
}

/* Accessible description of one item, e.g. "Website, running, in front". */
static gchar *dock_item_description(const DockItem *item) {
  GString *text = g_string_new(dock_kind_name(item->kind));
  if (item->running) g_string_append_printf(text, ", %s", S.running);
  if (item->focused) g_string_append_printf(text, ", %s", S.focused);
  return g_string_free(text, FALSE);
}

/* TRUE when both lists have the same ids, kinds and labels in the same
 * order; only running/focused may differ. The UI rebuilds its buttons only
 * when the layout changes, so keyboard focus survives state polls. */
static gboolean dock_items_same_layout(GPtrArray *a, GPtrArray *b) {
  if (!a || !b || a->len != b->len) return FALSE;
  for (guint i = 0; i < a->len; i++) {
    const DockItem *x = a->pdata[i], *y = b->pdata[i];
    if (x->kind != y->kind || g_strcmp0(x->id, y->id) != 0 || g_strcmp0(x->label, y->label) != 0)
      return FALSE;
  }
  return TRUE;
}

/* ------------------------------------------------------------------------
 * JSON helpers: type-checked member access (no criticals on wrong types).
 * ---------------------------------------------------------------------- */
static JsonNode *dock_member(JsonObject *object, const char *name, GType type) {
  JsonNode *node = object ? json_object_get_member(object, name) : NULL;
  if (!node || !JSON_NODE_HOLDS_VALUE(node) || json_node_get_value_type(node) != type) return NULL;
  return node;
}

static const char *dock_string(JsonObject *object, const char *name) {
  JsonNode *node = dock_member(object, name, G_TYPE_STRING);
  return node ? json_node_get_string(node) : NULL;
}

/* Returns -1 when missing or of the wrong type, 0/1 otherwise. */
static int dock_boolean(JsonObject *object, const char *name) {
  JsonNode *node = dock_member(object, name, G_TYPE_BOOLEAN);
  return node ? json_node_get_boolean(node) : -1;
}

static JsonObject *dock_object(JsonObject *object, const char *name) {
  JsonNode *node = object ? json_object_get_member(object, name) : NULL;
  return node && JSON_NODE_HOLDS_OBJECT(node) ? json_node_get_object(node) : NULL;
}

/* ------------------------------------------------------------------------
 * Framing: u32 little-endian length, then UTF-8 JSON, 1..65,536 bytes.
 * ---------------------------------------------------------------------- */
static gboolean dock_frame_length_valid(guint64 length) {
  return length > 0 && length <= DOCK_FRAME_MAX;
}

static void dock_frame_header_encode(guint32 length, guint8 header[4]) {
  header[0] = length & 0xff;
  header[1] = (length >> 8) & 0xff;
  header[2] = (length >> 16) & 0xff;
  header[3] = (length >> 24) & 0xff;
}

static guint32 dock_frame_header_decode(const guint8 header[4]) {
  return (guint32)header[0] | (guint32)header[1] << 8 | (guint32)header[2] << 16 |
         (guint32)header[3] << 24;
}

typedef enum {
  DOCK_IO_OK,
  DOCK_IO_CLOSED,  /* orderly EOF before the first byte of a frame */
  DOCK_IO_FAILED,  /* error, timeout, short frame or invalid length */
} DockIo;

/* Transfers exactly `length` bytes; *done counts what moved. */
static DockIo dock_transfer(int fd, void *buffer, gsize length, gboolean writing, gsize *done) {
  guint8 *cursor = buffer;
  *done = 0;
  while (*done < length) {
    ssize_t count = writing ? send(fd, cursor + *done, length - *done, MSG_NOSIGNAL)
                            : recv(fd, cursor + *done, length - *done, 0);
    if (count < 0 && errno == EINTR) continue;
    if (count == 0 && !writing) return *done == 0 ? DOCK_IO_CLOSED : DOCK_IO_FAILED;
    if (count <= 0) return DOCK_IO_FAILED;
    *done += (gsize)count;
  }
  return DOCK_IO_OK;
}

static DockIo dock_frame_write(int fd, const char *json) {
  gsize length = strlen(json), done;
  guint8 header[4];
  if (!dock_frame_length_valid(length) || !g_utf8_validate(json, (gssize)length, NULL))
    return DOCK_IO_FAILED;
  dock_frame_header_encode((guint32)length, header);
  if (dock_transfer(fd, header, 4, TRUE, &done) != DOCK_IO_OK) return DOCK_IO_FAILED;
  return dock_transfer(fd, (void *)json, length, TRUE, &done) == DOCK_IO_OK ? DOCK_IO_OK : DOCK_IO_FAILED;
}

/* On success *json is a NUL-terminated, UTF-8 validated frame body. */
static DockIo dock_frame_read(int fd, gchar **json) {
  guint8 header[4];
  gsize done;
  *json = NULL;
  DockIo io = dock_transfer(fd, header, 4, FALSE, &done);
  if (io != DOCK_IO_OK) return io;
  guint32 length = dock_frame_header_decode(header);
  if (!dock_frame_length_valid(length)) return DOCK_IO_FAILED;
  g_autofree gchar *body = g_malloc(length + 1);
  if (dock_transfer(fd, body, length, FALSE, &done) != DOCK_IO_OK) return DOCK_IO_FAILED;
  body[length] = '\0';
  if (memchr(body, '\0', length) || !g_utf8_validate(body, length, NULL)) return DOCK_IO_FAILED;
  *json = g_steal_pointer(&body);
  return DOCK_IO_OK;
}

/* ------------------------------------------------------------------------
 * Requests and replies (plan §2.5).
 * ---------------------------------------------------------------------- */
static const char dock_request_state[] = "{\"op\":\"state\"}";

static gchar *dock_request_open(const char *id) {
  g_autoptr(JsonBuilder) builder = json_builder_new();
  json_builder_begin_object(builder);
  json_builder_set_member_name(builder, "op");
  json_builder_add_string_value(builder, "open");
  json_builder_set_member_name(builder, "id");
  json_builder_add_string_value(builder, id);
  json_builder_end_object(builder);
  g_autoptr(JsonNode) root = json_builder_get_root(builder);
  return json_to_string(root, FALSE);
}

static gchar *dock_request_a11y(gboolean screen_reader) {
  return g_strdup(screen_reader ? "{\"op\":\"a11y\",\"screen_reader\":true}"
                                : "{\"op\":\"a11y\",\"screen_reader\":false}");
}

typedef enum { DOCK_REPLY_OK, DOCK_REPLY_ERROR, DOCK_REPLY_INVALID } DockReply;

/* Parses a broker reply. On OK, *root holds the reply object. On ERROR,
 * *error holds the broker's error code ("invalid" when it sent none). */
static DockReply dock_reply_parse(const char *json, JsonNode **root, gchar **error) {
  g_autoptr(JsonParser) parser = json_parser_new();
  *root = NULL;
  *error = NULL;
  if (!json || !json_parser_load_from_data(parser, json, -1, NULL)) return DOCK_REPLY_INVALID;
  JsonNode *node = json_parser_get_root(parser);
  if (!node || !JSON_NODE_HOLDS_OBJECT(node)) return DOCK_REPLY_INVALID;
  JsonObject *object = json_node_get_object(node);
  int ok = dock_boolean(object, "ok");
  if (ok < 0) return DOCK_REPLY_INVALID;
  if (!ok) {
    const char *code = dock_string(object, "error");
    *error = g_strdup(code && *code ? code : "invalid");
    return DOCK_REPLY_ERROR;
  }
  *root = json_node_copy(node);
  return DOCK_REPLY_OK;
}

static gboolean dock_kind_parse(const char *text, DockKind *kind) {
  if (g_strcmp0(text, "website") == 0) *kind = DOCK_KIND_WEBSITE;
  else if (g_strcmp0(text, "app") == 0) *kind = DOCK_KIND_APP;
  else if (g_strcmp0(text, "tool") == 0) *kind = DOCK_KIND_TOOL;
  else return FALSE;
  return TRUE;
}

static gboolean dock_id_valid(const char *id) {
  if (!id || !*id || strlen(id) > DOCK_ID_MAX) return FALSE;
  for (const char *c = id; *c; c++)
    if (!g_ascii_isalnum(*c) && *c != '-' && *c != '_' && *c != '.') return FALSE;
  return TRUE;
}

/* Parses the `state` member of an ok reply. Items with an unknown kind are
 * skipped (forward compatible); any other malformed field rejects the reply
 * so the dock never renders half-understood state. */
static DockState *dock_state_parse(JsonNode *reply, gchar **why) {
  JsonObject *object = reply && JSON_NODE_HOLDS_OBJECT(reply) ? json_node_get_object(reply) : NULL;
  JsonObject *state = dock_object(object, "state");
  *why = NULL;
  if (!state) { *why = g_strdup("missing state"); return NULL; }
  const char *name = dock_string(state, "sitting_name");
  JsonNode *ends = dock_member(state, "ends_at_unix_ms", G_TYPE_INT64);
  JsonNode *items_node = json_object_get_member(state, "items");
  if (!name) { *why = g_strdup("sitting_name"); return NULL; }
  if (!ends || json_node_get_int(ends) <= 0) { *why = g_strdup("ends_at_unix_ms"); return NULL; }
  if (!items_node || !JSON_NODE_HOLDS_ARRAY(items_node)) { *why = g_strdup("items"); return NULL; }
  g_autoptr(DockState) result = g_new0(DockState, 1);
  result->sitting_name = g_strdup(name);
  result->ends_at_ms = json_node_get_int(ends);
  result->items = g_ptr_array_new_with_free_func(dock_item_free);
  JsonArray *items = json_node_get_array(items_node);
  for (guint i = 0; i < json_array_get_length(items); i++) {
    JsonNode *entry = json_array_get_element(items, i);
    JsonObject *item = JSON_NODE_HOLDS_OBJECT(entry) ? json_node_get_object(entry) : NULL;
    const char *id = dock_string(item, "id"), *label = dock_string(item, "label");
    const char *kind_text = dock_string(item, "kind");
    int running = dock_boolean(item, "running"), focused = dock_boolean(item, "focused");
    DockKind kind;
    if (!item || !dock_id_valid(id) || !label || !*label || !kind_text || running < 0 || focused < 0) {
      *why = g_strdup_printf("items[%u]", i);
      return NULL;
    }
    if (!dock_kind_parse(kind_text, &kind)) continue;
    for (guint j = 0; j < result->items->len; j++)
      if (g_strcmp0(((DockItem *)result->items->pdata[j])->id, id) == 0) {
        *why = g_strdup_printf("items[%u] duplicate id", i);
        return NULL;
      }
    DockItem *parsed = g_new0(DockItem, 1);
    parsed->id = g_strdup(id);
    parsed->label = g_strdup(label);
    parsed->kind = kind;
    parsed->running = running;
    parsed->focused = focused;
    g_ptr_array_add(result->items, parsed);
  }
  JsonObject *a11y = dock_object(state, "a11y");
  int screen_reader = a11y ? dock_boolean(a11y, "screen_reader") : 0;
  if (screen_reader < 0) { *why = g_strdup("a11y.screen_reader"); return NULL; }
  result->screen_reader = screen_reader;
  return g_steal_pointer(&result);
}

/* `open` reply: TRUE when ok; *started reports the broker's flag. */
static gboolean dock_open_parse(JsonNode *reply, gboolean *started) {
  JsonObject *object = reply && JSON_NODE_HOLDS_OBJECT(reply) ? json_node_get_object(reply) : NULL;
  int value = dock_boolean(object, "started");
  *started = value > 0;
  return object != NULL;
}

/* Student-facing text for a broker error code or transport failure. */
static const char *dock_error_message(const char *code) {
  if (g_strcmp0(code, "not_allowed") == 0) return S.err_not_allowed;
  if (g_strcmp0(code, "unavailable") == 0) return S.err_unavailable;
  if (g_strcmp0(code, "failed") == 0) return S.err_failed;
  if (g_strcmp0(code, "unauthorized") == 0) return S.err_unauthorized;
  if (g_strcmp0(code, "connection") == 0) return S.err_connection;
  return S.err_generic;
}

/* ------------------------------------------------------------------------
 * Countdown
 * ---------------------------------------------------------------------- */
typedef enum { DOCK_TIME_NORMAL, DOCK_TIME_FINAL, DOCK_TIME_ENDED } DockTimePhase;

/* "Ends HH:MM · N min left" in local time; N is rounded up, so the text
 * never claims less time than remains. FINAL in the last five minutes. */
static gchar *dock_countdown_text(gint64 now_ms, gint64 ends_ms, DockTimePhase *phase, int *minutes) {
  g_autoptr(GDateTime) end = ends_ms > 0 ? g_date_time_new_from_unix_local(ends_ms / 1000) : NULL;
  *minutes = 0;
  *phase = DOCK_TIME_NORMAL;
  if (!end) return g_strdup(S.countdown_unknown);
  g_autofree gchar *clock = g_date_time_format(end, "%H:%M");
  if (now_ms >= ends_ms) {
    *phase = DOCK_TIME_ENDED;
    return g_strdup_printf(S.countdown_ended, clock);
  }
  gint64 left = (ends_ms - now_ms + 59999) / 60000;
  *minutes = left > G_MAXINT ? G_MAXINT : (int)left;
  if (*minutes <= DOCK_FINAL_MINUTES) *phase = DOCK_TIME_FINAL;
  return g_strdup_printf(S.countdown, clock, *minutes);
}

/* ------------------------------------------------------------------------
 * Broker connection (used only from the worker thread in the UI build).
 * ---------------------------------------------------------------------- */
static const char *dock_socket_path = DOCK_SOCKET_PATH;
/* The real broker runs as root. Test builds also accept their own uid. */
#ifdef TIARIS_DOCK_TEST_BROKER
static gboolean dock_peer_trusted(uid_t uid) { return uid == 0 || uid == geteuid(); }
#else
static gboolean dock_peer_trusted(uid_t uid) { return uid == 0; }
#endif

typedef struct {
  int fd;
  gboolean used; /* a request already succeeded on this connection */
} DockConnection;

static void dock_connection_close(DockConnection *connection) {
  if (connection->fd >= 0) close(connection->fd);
  connection->fd = -1;
  connection->used = FALSE;
}

static gboolean dock_connection_open(DockConnection *connection) {
  struct sockaddr_un address = { .sun_family = AF_UNIX };
  struct ucred credentials;
  socklen_t size = sizeof credentials;
  if (connection->fd >= 0) return TRUE;
  if (strlen(dock_socket_path) >= sizeof address.sun_path) return FALSE;
  g_strlcpy(address.sun_path, dock_socket_path, sizeof address.sun_path);
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return FALSE;
  if (connect(fd, (struct sockaddr *)&address, sizeof address) != 0 ||
      getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &size) != 0 ||
      !dock_peer_trusted(credentials.uid)) {
    close(fd);
    return FALSE;
  }
  connection->fd = fd;
  connection->used = FALSE;
  return TRUE;
}

static void dock_set_timeout(int fd, guint seconds) {
  struct timeval timeout = { .tv_sec = seconds };
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
}

/* One request, one reply. A connection the broker closed while idle is
 * reopened once, but only when the request provably was not delivered
 * (send failed) or the broker closed it without replying at all. On any
 * other failure the connection is closed and NULL returned. */
static gchar *dock_exchange(DockConnection *connection, const char *request, guint timeout_s) {
  for (int attempt = 0; attempt < 2; attempt++) {
    if (!dock_connection_open(connection)) return NULL;
    gboolean reused = connection->used;
    gchar *reply = NULL;
    dock_set_timeout(connection->fd, timeout_s);
    DockIo sent = dock_frame_write(connection->fd, request);
    DockIo io = sent == DOCK_IO_OK ? dock_frame_read(connection->fd, &reply) : sent;
    if (io == DOCK_IO_OK) {
      connection->used = TRUE;
      return reply;
    }
    /* Never after a timeout or a partial reply: the broker may have acted. */
    gboolean retry = reused && (sent != DOCK_IO_OK || io == DOCK_IO_CLOSED);
    dock_connection_close(connection);
    if (!retry) return NULL;
  }
  return NULL;
}

#ifndef TIARIS_DOCK_NO_UI
/* ========================================================================
 * User interface (GTK4)
 * ====================================================================== */
#include <gtk/gtk.h>
#include <sys/prctl.h>

typedef enum { JOB_STATE, JOB_OPEN, JOB_A11Y } JobKind;

typedef struct {
  JobKind kind;
  gchar *request, *item_id;
  gboolean a11y_value;
  /* results */
  gboolean transport_ok;
  DockReply reply;
  gchar *error;
  DockState *state;
  gboolean started;
} Job;

static void job_free(Job *job) {
  g_free(job->request);
  g_free(job->item_id);
  g_free(job->error);
  dock_state_free(job->state);
  g_free(job);
}

enum { TOGGLE_SCREEN_READER, TOGGLE_MAGNIFIER, TOGGLE_HIGH_CONTRAST, TOGGLE_LARGE_TEXT, TOGGLE_COUNT };

static const struct {
  const char *const *label;
  const char *shortcut; /* handled by the compositor, shown as a hint */
} toggle_info[TOGGLE_COUNT] = {
  [TOGGLE_SCREEN_READER] = { &S.screen_reader, "Super+Alt+S" },
  [TOGGLE_MAGNIFIER] = { &S.magnifier, "Super+Alt+8" },
  [TOGGLE_HIGH_CONTRAST] = { &S.high_contrast, "Super+Alt+H" },
  [TOGGLE_LARGE_TEXT] = { &S.large_text, "Super+Alt+T" },
};

#define LARGE_TEXT_FACTOR 1.25

static struct {
  GtkWidget *window, *bar, *sitting, *items_box, *status, *countdown, *countdown_label;
  GtkWidget *menu_button, *toggles[TOGGLE_COUNT];
  GHashTable *buttons; /* item id -> GtkButton */
  GSettings *applications, *a11y_interface, *interface;
  DockState *state;
  gboolean connected, state_pending, open_pending, syncing, items_focused_once;
  gint64 ends_at_ms;
  DockTimePhase phase;
  int announced_minutes;
  guint status_timeout;
  GAsyncQueue *jobs;
  /* screen reader reconciliation with the broker */
  gboolean a11y_pending, a11y_failure_shown;
  gint64 a11y_last_attempt_us;
} D;

/* ---------- countdown widget ----------
 * A focusable leaf with the "timer" role, so Tab reaches it and the screen
 * reader reads it. (A focusable GtkBox never takes focus itself.) */
#define DOCK_TYPE_TIMER (dock_timer_get_type())
G_DECLARE_FINAL_TYPE(DockTimer, dock_timer, DOCK, TIMER, GtkWidget)
struct _DockTimer {
  GtkWidget parent_instance;
  GtkWidget *label;
};
G_DEFINE_FINAL_TYPE(DockTimer, dock_timer, GTK_TYPE_WIDGET)

static void dock_timer_dispose(GObject *object) {
  g_clear_pointer(&DOCK_TIMER(object)->label, gtk_widget_unparent);
  G_OBJECT_CLASS(dock_timer_parent_class)->dispose(object);
}

static void dock_timer_class_init(DockTimerClass *klass) {
  G_OBJECT_CLASS(klass)->dispose = dock_timer_dispose;
  gtk_widget_class_set_layout_manager_type(GTK_WIDGET_CLASS(klass), GTK_TYPE_BIN_LAYOUT);
  gtk_widget_class_set_accessible_role(GTK_WIDGET_CLASS(klass), GTK_ACCESSIBLE_ROLE_TIMER);
}

static void dock_timer_init(DockTimer *timer) {
  timer->label = gtk_label_new(NULL);
  gtk_widget_set_parent(timer->label, GTK_WIDGET(timer));
  gtk_widget_set_focusable(GTK_WIDGET(timer), TRUE);
}

/* ---------- worker thread ---------- */
static gboolean job_done(gpointer data);

static gpointer worker(gpointer unused) {
  (void)unused;
  DockConnection connection = { .fd = -1 };
  for (;;) {
    Job *job = g_async_queue_pop(D.jobs);
    g_autofree gchar *text = dock_exchange(&connection, job->request, job->kind == JOB_STATE ? 2 : 20);
    job->transport_ok = text != NULL;
    if (text) {
      g_autoptr(JsonNode) root = NULL;
      job->reply = dock_reply_parse(text, &root, &job->error);
      if (job->reply == DOCK_REPLY_OK && job->kind == JOB_STATE) {
        g_autofree gchar *why = NULL;
        job->state = dock_state_parse(root, &why);
        if (!job->state) {
          g_warning("tiaris-exam-dock: invalid state reply (%s)", why);
          job->reply = DOCK_REPLY_INVALID;
        }
      } else if (job->reply == DOCK_REPLY_OK && job->kind == JOB_OPEN) {
        dock_open_parse(root, &job->started);
      }
      /* An unparseable reply means the stream can no longer be trusted. */
      if (job->reply == DOCK_REPLY_INVALID) dock_connection_close(&connection);
    }
    g_idle_add(job_done, job);
  }
  return NULL;
}

static void enqueue(JobKind kind, gchar *request, const char *item_id, gboolean a11y_value) {
  Job *job = g_new0(Job, 1);
  job->kind = kind;
  job->request = request;
  job->item_id = g_strdup(item_id);
  job->a11y_value = a11y_value;
  g_async_queue_push(D.jobs, job);
}

/* ---------- status line ---------- */
static gboolean status_clear(gpointer unused) {
  (void)unused;
  D.status_timeout = 0;
  gtk_label_set_text(GTK_LABEL(D.status), D.connected ? "" : S.connecting);
  gtk_widget_remove_css_class(D.status, "error");
  return G_SOURCE_REMOVE;
}

static void status_show(const char *text, gboolean error, gboolean announce) {
  if (D.status_timeout) g_source_remove(D.status_timeout);
  D.status_timeout = g_timeout_add_seconds(6, status_clear, NULL);
  gtk_label_set_text(GTK_LABEL(D.status), text);
  if (error) gtk_widget_add_css_class(D.status, "error");
  else gtk_widget_remove_css_class(D.status, "error");
  if (announce)
    gtk_accessible_announce(GTK_ACCESSIBLE(D.window), text,
                            error ? GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_HIGH
                                  : GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_MEDIUM);
}

/* ---------- countdown ---------- */
static void countdown_update(void) {
  if (D.ends_at_ms <= 0) {
    gtk_label_set_text(GTK_LABEL(D.countdown_label), S.countdown_unknown);
    gtk_accessible_update_property(GTK_ACCESSIBLE(D.countdown), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   S.countdown_unknown, -1);
    return;
  }
  DockTimePhase phase;
  int minutes;
  g_autofree gchar *text = dock_countdown_text(g_get_real_time() / 1000, D.ends_at_ms, &phase, &minutes);
  /* Only real changes reach the accessibility tree, so the screen reader
   * is not interrupted every second. */
  if (g_strcmp0(gtk_label_get_text(GTK_LABEL(D.countdown_label)), text) != 0) {
    gtk_label_set_text(GTK_LABEL(D.countdown_label), text);
    gtk_accessible_update_property(GTK_ACCESSIBLE(D.countdown), GTK_ACCESSIBLE_PROPERTY_LABEL, text, -1);
  }
  if (phase != D.phase) {
    gtk_widget_remove_css_class(D.countdown, "final");
    gtk_widget_remove_css_class(D.countdown, "ended");
    if (phase == DOCK_TIME_FINAL) gtk_widget_add_css_class(D.countdown, "final");
    if (phase == DOCK_TIME_ENDED) gtk_widget_add_css_class(D.countdown, "ended");
    if (phase == DOCK_TIME_ENDED)
      gtk_accessible_announce(GTK_ACCESSIBLE(D.countdown), S.ended_announce,
                              GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_HIGH);
    D.phase = phase;
  }
  /* Announce entering the final minutes and the last minute, once each. */
  if (phase == DOCK_TIME_FINAL && (minutes == DOCK_FINAL_MINUTES || minutes == 1) &&
      minutes != D.announced_minutes) {
    g_autofree gchar *message = g_strdup_printf(S.final_announce, minutes);
    gtk_accessible_announce(GTK_ACCESSIBLE(D.countdown), message, GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_HIGH);
    D.announced_minutes = minutes;
  }
}

/* ---------- items ---------- */
static void item_clicked(GtkButton *button, gpointer unused) {
  (void)unused;
  const char *id = g_object_get_data(G_OBJECT(button), "item-id");
  const char *label = g_object_get_data(G_OBJECT(button), "item-label");
  if (!id || D.open_pending || !D.connected) return;
  D.open_pending = TRUE;
  g_autofree gchar *message = g_strdup_printf(S.opening, label);
  status_show(message, FALSE, FALSE);
  enqueue(JOB_OPEN, dock_request_open(id), id, FALSE);
}

static void item_apply_state(GtkWidget *button, const DockItem *item) {
  GtkWidget *dot = g_object_get_data(G_OBJECT(button), "item-dot");
  g_autofree gchar *description = dock_item_description(item);
  if (item->running) gtk_widget_add_css_class(button, "running");
  else gtk_widget_remove_css_class(button, "running");
  if (item->focused) gtk_widget_add_css_class(button, "focused");
  else gtk_widget_remove_css_class(button, "focused");
  gtk_widget_set_visible(dot, item->running);
  gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, description, -1);
}

static GtkWidget *item_button(const DockItem *item) {
  GtkWidget *button = gtk_button_new();
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  /* The dot repeats "running" visually without relying on colour; the
   * accessible description already says it, so the dot is presentational. */
  GtkWidget *dot = g_object_new(GTK_TYPE_LABEL, "label", "●", "accessible-role",
                                GTK_ACCESSIBLE_ROLE_PRESENTATION, NULL);
  GtkWidget *label = gtk_label_new(item->label);
  gtk_widget_add_css_class(dot, "item-dot");
  gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(label), 28);
  gtk_box_append(GTK_BOX(box), dot);
  gtk_box_append(GTK_BOX(box), label);
  gtk_button_set_child(GTK_BUTTON(button), box);
  gtk_widget_add_css_class(button, "item");
  gtk_widget_add_css_class(button, dock_kind_css(item->kind));
  gtk_widget_set_tooltip_text(button, item->label);
  gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_LABEL, item->label, -1);
  g_object_set_data_full(G_OBJECT(button), "item-id", g_strdup(item->id), g_free);
  g_object_set_data_full(G_OBJECT(button), "item-label", g_strdup(item->label), g_free);
  g_object_set_data(G_OBJECT(button), "item-dot", dot);
  g_signal_connect(button, "clicked", G_CALLBACK(item_clicked), NULL);
  item_apply_state(button, item);
  return button;
}

static void items_clear(void) {
  GtkWidget *child;
  while ((child = gtk_widget_get_first_child(D.items_box))) gtk_box_remove(GTK_BOX(D.items_box), child);
  g_hash_table_remove_all(D.buttons);
}

static void items_render(DockState *state) {
  if (!D.state || !dock_items_same_layout(D.state->items, state->items)) {
    gboolean had_focus = gtk_widget_get_focus_child(D.items_box) != NULL;
    items_clear();
    for (guint i = 0; i < state->items->len; i++) {
      DockItem *item = state->items->pdata[i];
      GtkWidget *button = item_button(item);
      gtk_box_append(GTK_BOX(D.items_box), button);
      g_hash_table_insert(D.buttons, g_strdup(item->id), button);
    }
    /* Keep keyboard focus in the items across rebuilds; on the first render
     * start there, so Return opens the first item. */
    GtkWidget *first = gtk_widget_get_first_child(D.items_box);
    if ((had_focus || !D.items_focused_once) && first) {
      gtk_widget_grab_focus(first);
      D.items_focused_once = TRUE;
    }
    return;
  }
  for (guint i = 0; i < state->items->len; i++) {
    DockItem *item = state->items->pdata[i];
    GtkWidget *button = g_hash_table_lookup(D.buttons, item->id);
    if (button) item_apply_state(button, item);
  }
}

static void set_connected(gboolean connected) {
  if (connected == D.connected) return;
  D.connected = connected;
  gtk_widget_set_sensitive(D.items_box, connected);
  if (!connected) {
    items_clear();
    dock_state_free(g_steal_pointer(&D.state));
    gtk_label_set_text(GTK_LABEL(D.sitting), "");
    if (D.status_timeout) g_source_remove(D.status_timeout);
    D.status_timeout = 0;
    gtk_label_set_text(GTK_LABEL(D.status), S.connecting);
    gtk_widget_remove_css_class(D.status, "error");
  } else if (!D.status_timeout) {
    gtk_label_set_text(GTK_LABEL(D.status), "");
  }
  countdown_update();
}

/* ---------- accessibility settings ---------- */
static GSettings *settings_for(const char *schema_id, const char *key) {
  GSettingsSchemaSource *source = g_settings_schema_source_get_default();
  g_autoptr(GSettingsSchema) schema = source ? g_settings_schema_source_lookup(source, schema_id, TRUE) : NULL;
  if (!schema || !g_settings_schema_has_key(schema, key)) {
    g_warning("tiaris-exam-dock: GSettings schema %s (key %s) is not available", schema_id, key);
    return NULL;
  }
  return g_settings_new_full(schema, NULL, NULL);
}

static gboolean toggle_value(int which) {
  switch (which) {
  case TOGGLE_SCREEN_READER:
    return D.applications ? g_settings_get_boolean(D.applications, "screen-reader-enabled")
                          : (D.state && D.state->screen_reader);
  case TOGGLE_MAGNIFIER:
    return D.applications && g_settings_get_boolean(D.applications, "screen-magnifier-enabled");
  case TOGGLE_HIGH_CONTRAST:
    return D.a11y_interface && g_settings_get_boolean(D.a11y_interface, "high-contrast");
  default:
    return D.interface && g_settings_get_double(D.interface, "text-scaling-factor") > 1.0;
  }
}

static void toggles_sync(void) {
  D.syncing = TRUE;
  for (int i = 0; i < TOGGLE_COUNT; i++)
    gtk_check_button_set_active(GTK_CHECK_BUTTON(D.toggles[i]), toggle_value(i));
  D.syncing = FALSE;
}

/* Apply high contrast and text scaling to the dock itself, independent of
 * whether GTK found the schemas through XDG_DATA_DIRS. */
static void appearance_apply(void) {
  GtkSettings *settings = gtk_settings_get_default();
  gboolean contrast = toggle_value(TOGGLE_HIGH_CONTRAST);
  double factor = D.interface ? g_settings_get_double(D.interface, "text-scaling-factor") : 1.0;
  if (factor < 0.5 || factor > 3.0) factor = 1.0;
  g_object_set(settings, "gtk-interface-contrast",
               contrast ? GTK_INTERFACE_CONTRAST_MORE : GTK_INTERFACE_CONTRAST_NO_PREFERENCE,
               "gtk-xft-dpi", (int)(96.0 * 1024.0 * factor), NULL);
  if (contrast) gtk_widget_add_css_class(D.window, "high-contrast");
  else gtk_widget_remove_css_class(D.window, "high-contrast");
}

/* The broker starts or stops Orca; the dock only asks. Retries at most
 * every five seconds while the broker's view differs from the setting. */
static void screen_reader_reconcile(gboolean force) {
  if (!D.connected || !D.state || D.a11y_pending) return;
  gboolean wanted = toggle_value(TOGGLE_SCREEN_READER);
  if (wanted == D.state->screen_reader) { D.a11y_failure_shown = FALSE; return; }
  gint64 now = g_get_monotonic_time();
  if (!force && now - D.a11y_last_attempt_us < 5 * G_USEC_PER_SEC) return;
  D.a11y_pending = TRUE;
  D.a11y_last_attempt_us = now;
  enqueue(JOB_A11Y, dock_request_a11y(wanted), NULL, wanted);
}

static void settings_changed(GSettings *settings, const char *key, gpointer unused) {
  (void)settings; (void)unused;
  toggles_sync();
  appearance_apply();
  if (g_strcmp0(key, "screen-reader-enabled") == 0) screen_reader_reconcile(TRUE);
}

static void toggle_toggled(GtkCheckButton *check, gpointer data) {
  int which = GPOINTER_TO_INT(data);
  gboolean active = gtk_check_button_get_active(check);
  if (D.syncing) return;
  switch (which) {
  case TOGGLE_SCREEN_READER:
    if (D.applications) g_settings_set_boolean(D.applications, "screen-reader-enabled", active);
    else if (D.connected && !D.a11y_pending) {
      D.a11y_pending = TRUE;
      D.a11y_last_attempt_us = g_get_monotonic_time();
      enqueue(JOB_A11Y, dock_request_a11y(active), NULL, active);
    }
    break;
  case TOGGLE_MAGNIFIER:
    if (D.applications) g_settings_set_boolean(D.applications, "screen-magnifier-enabled", active);
    break;
  case TOGGLE_HIGH_CONTRAST:
    if (D.a11y_interface) g_settings_set_boolean(D.a11y_interface, "high-contrast", active);
    /* GTK3 applications (LibreOffice) follow the theme name, not the key. */
    if (D.interface && active) g_settings_set_string(D.interface, "gtk-theme", "HighContrast");
    else if (D.interface) g_settings_reset(D.interface, "gtk-theme");
    break;
  default:
    if (D.interface && active) g_settings_set_double(D.interface, "text-scaling-factor", LARGE_TEXT_FACTOR);
    else if (D.interface) g_settings_reset(D.interface, "text-scaling-factor");
    break;
  }
  toggles_sync();
  appearance_apply();
}

/* ---------- job results ---------- */
static gboolean job_done(gpointer data) {
  Job *job = data;
  if (!job->transport_ok) {
    if (job->kind == JOB_STATE) D.state_pending = FALSE;
    if (job->kind == JOB_OPEN) D.open_pending = FALSE;
    if (job->kind == JOB_A11Y) D.a11y_pending = FALSE;
    if (job->kind != JOB_STATE) status_show(dock_error_message("connection"), TRUE, TRUE);
    set_connected(FALSE);
    job_free(job);
    return G_SOURCE_REMOVE;
  }
  switch (job->kind) {
  case JOB_STATE:
    D.state_pending = FALSE;
    if (job->reply != DOCK_REPLY_OK) {
      if (job->reply == DOCK_REPLY_ERROR) g_warning("tiaris-exam-dock: state refused: %s", job->error);
      set_connected(FALSE);
      break;
    }
    set_connected(TRUE);
    items_render(job->state);
    gtk_label_set_text(GTK_LABEL(D.sitting), job->state->sitting_name);
    D.ends_at_ms = job->state->ends_at_ms;
    dock_state_free(D.state);
    D.state = g_steal_pointer(&job->state);
    if (!D.applications) toggles_sync();
    countdown_update();
    screen_reader_reconcile(FALSE);
    break;
  case JOB_OPEN:
    D.open_pending = FALSE;
    if (job->reply == DOCK_REPLY_OK) status_clear(NULL);
    else status_show(dock_error_message(job->error), TRUE, TRUE);
    if (job->reply == DOCK_REPLY_OK && !D.state_pending) {
      D.state_pending = TRUE;
      enqueue(JOB_STATE, g_strdup(dock_request_state), NULL, FALSE);
    }
    break;
  case JOB_A11Y:
    D.a11y_pending = FALSE;
    if (job->reply == DOCK_REPLY_OK) {
      D.a11y_failure_shown = FALSE;
      if (D.state) D.state->screen_reader = job->a11y_value;
    } else if (!D.a11y_failure_shown) {
      D.a11y_failure_shown = TRUE;
      status_show(S.screen_reader_failed, TRUE, TRUE);
    }
    break;
  }
  job_free(job);
  return G_SOURCE_REMOVE;
}

static gboolean tick(gpointer unused) {
  (void)unused;
  countdown_update();
  if (!D.state_pending) {
    D.state_pending = TRUE;
    enqueue(JOB_STATE, g_strdup(dock_request_state), NULL, FALSE);
  }
  return G_SOURCE_CONTINUE;
}

/* ---------- construction ---------- */
static gboolean popover_key(GtkEventControllerKey *controller, guint keyval, guint keycode,
                            GdkModifierType state, gpointer box) {
  (void)controller; (void)keycode; (void)state;
  /* GtkPopover has no arrow-key focus bindings of its own. */
  if (keyval == GDK_KEY_Up || keyval == GDK_KEY_KP_Up) gtk_widget_child_focus(box, GTK_DIR_UP);
  else if (keyval == GDK_KEY_Down || keyval == GDK_KEY_KP_Down) gtk_widget_child_focus(box, GTK_DIR_DOWN);
  else return FALSE;
  return TRUE;
}

static GtkWidget *a11y_menu(void) {
  GtkWidget *popover = gtk_popover_new();
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  GtkWidget *heading = gtk_label_new(S.a11y_menu);
  gtk_widget_add_css_class(heading, "menu-heading");
  gtk_label_set_xalign(GTK_LABEL(heading), 0);
  gtk_box_append(GTK_BOX(box), heading);
  for (int i = 0; i < TOGGLE_COUNT; i++) {
    GtkWidget *check = gtk_check_button_new();
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24);
    GtkWidget *name = gtk_label_new(*toggle_info[i].label);
    GtkWidget *hint = gtk_label_new(toggle_info[i].shortcut);
    g_autofree gchar *description = g_strdup_printf(S.shortcut, toggle_info[i].shortcut);
    gtk_widget_set_hexpand(name, TRUE);
    gtk_label_set_xalign(GTK_LABEL(name), 0);
    gtk_widget_add_css_class(hint, "shortcut");
    gtk_box_append(GTK_BOX(row), name);
    gtk_box_append(GTK_BOX(row), hint);
    gtk_check_button_set_child(GTK_CHECK_BUTTON(check), row);
    gtk_accessible_update_property(GTK_ACCESSIBLE(check), GTK_ACCESSIBLE_PROPERTY_LABEL, *toggle_info[i].label,
                                   GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, description,
                                   GTK_ACCESSIBLE_PROPERTY_KEY_SHORTCUTS, toggle_info[i].shortcut, -1);
    gboolean available = i == TOGGLE_SCREEN_READER || (i == TOGGLE_MAGNIFIER ? D.applications != NULL
                         : i == TOGGLE_HIGH_CONTRAST ? D.a11y_interface != NULL : D.interface != NULL);
    gtk_widget_set_sensitive(check, available);
    if (!available) gtk_widget_set_tooltip_text(check, S.settings_unavailable);
    g_signal_connect(check, "toggled", G_CALLBACK(toggle_toggled), GINT_TO_POINTER(i));
    gtk_box_append(GTK_BOX(box), check);
    D.toggles[i] = check;
  }
  GtkEventController *keys = gtk_event_controller_key_new();
  g_signal_connect(keys, "key-pressed", G_CALLBACK(popover_key), box);
  gtk_widget_add_controller(box, keys);
  gtk_widget_add_css_class(popover, "a11y-menu");
  gtk_popover_set_position(GTK_POPOVER(popover), GTK_POS_TOP);
  gtk_popover_set_child(GTK_POPOVER(popover), box);
  gtk_accessible_update_property(GTK_ACCESSIBLE(popover), GTK_ACCESSIBLE_PROPERTY_LABEL, S.a11y_menu, -1);
  return popover;
}

/* Open the menu from the dock's top edge: Kiosk fits popups into the work
 * area above the dock (its strut), and GTK closes a popover given less room
 * than it needs, so one anchored inside the dock never opens. */
static void anchor_menu(GtkMenuButton *button, gpointer unused) {
  graphene_point_t top;
  (void)unused;
  if (gtk_widget_compute_point(GTK_WIDGET(D.window), GTK_WIDGET(button), &GRAPHENE_POINT_INIT(0, 0), &top))
    gtk_popover_set_pointing_to(gtk_menu_button_get_popover(button),
                                &(GdkRectangle){0, (int)top.y, gtk_widget_get_width(GTK_WIDGET(button)), 1});
}

static gboolean refuse_close(GtkWindow *window, gpointer unused) {
  (void)window; (void)unused;
  return TRUE;
}

static void build_window(int height) {
  GtkCssProvider *css = gtk_css_provider_new();
  gtk_css_provider_load_from_resource(css, "/com/tiaris/ExamDock/dock.css");
  gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
                                             GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  D.window = gtk_window_new();
  gtk_window_set_title(GTK_WINDOW(D.window), S.window_title);
  gtk_window_set_decorated(GTK_WINDOW(D.window), FALSE);
  gtk_window_set_default_size(GTK_WINDOW(D.window), 1280, height);
  gtk_widget_add_css_class(D.window, "exam-dock");
  g_signal_connect(D.window, "close-request", G_CALLBACK(refuse_close), NULL);

  D.bar = g_object_new(GTK_TYPE_BOX, "orientation", GTK_ORIENTATION_HORIZONTAL, "spacing", 8,
                       "accessible-role", GTK_ACCESSIBLE_ROLE_TOOLBAR, NULL);
  gtk_widget_add_css_class(D.bar, "dock-bar");
  gtk_widget_set_size_request(D.bar, -1, height);
  gtk_widget_set_valign(D.bar, GTK_ALIGN_END);
  gtk_accessible_update_property(GTK_ACCESSIBLE(D.bar), GTK_ACCESSIBLE_PROPERTY_LABEL, S.window_title, -1);

  D.sitting = gtk_label_new("");
  gtk_widget_add_css_class(D.sitting, "sitting");
  gtk_label_set_ellipsize(GTK_LABEL(D.sitting), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(D.sitting), 24);

  D.items_box = g_object_new(GTK_TYPE_BOX, "orientation", GTK_ORIENTATION_HORIZONTAL, "spacing", 6,
                             "accessible-role", GTK_ACCESSIBLE_ROLE_GROUP, NULL);
  gtk_widget_add_css_class(D.items_box, "items");
  gtk_widget_set_valign(D.items_box, GTK_ALIGN_CENTER);
  gtk_accessible_update_property(GTK_ACCESSIBLE(D.items_box), GTK_ACCESSIBLE_PROPERTY_LABEL, S.items_group, -1);
  GtkWidget *scroller = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
  gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroller), TRUE);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), D.items_box);
  /* Only the item buttons take focus; the viewport scrolls to the focused one. */
  gtk_widget_set_focusable(scroller, FALSE);
  gtk_widget_set_focusable(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroller)), FALSE);
  gtk_widget_set_hexpand(scroller, TRUE);
  gtk_widget_set_halign(scroller, GTK_ALIGN_START);

  D.status = g_object_new(GTK_TYPE_LABEL, "label", S.connecting, "accessible-role",
                          GTK_ACCESSIBLE_ROLE_STATUS, NULL);
  gtk_widget_add_css_class(D.status, "status");
  gtk_label_set_ellipsize(GTK_LABEL(D.status), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(D.status), 48);

  /* The countdown's accessible label is its visible text. */
  D.countdown = g_object_new(DOCK_TYPE_TIMER, NULL);
  D.countdown_label = DOCK_TIMER(D.countdown)->label;
  gtk_label_set_text(GTK_LABEL(D.countdown_label), S.countdown_unknown);
  gtk_widget_add_css_class(D.countdown, "countdown");
  gtk_widget_set_valign(D.countdown, GTK_ALIGN_CENTER);
  gtk_accessible_update_property(GTK_ACCESSIBLE(D.countdown), GTK_ACCESSIBLE_PROPERTY_LABEL, S.countdown_unknown,
                                 GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, S.countdown_name, -1);

  D.menu_button = gtk_menu_button_new();
  gtk_menu_button_set_label(GTK_MENU_BUTTON(D.menu_button), S.a11y_button);
  gtk_menu_button_set_always_show_arrow(GTK_MENU_BUTTON(D.menu_button), TRUE);
  gtk_menu_button_set_direction(GTK_MENU_BUTTON(D.menu_button), GTK_ARROW_UP);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(D.menu_button), a11y_menu());
  gtk_menu_button_set_create_popup_func(GTK_MENU_BUTTON(D.menu_button), anchor_menu, NULL, NULL);
  gtk_widget_add_css_class(D.menu_button, "a11y-button");
  gtk_widget_set_valign(D.menu_button, GTK_ALIGN_CENTER);

  gtk_box_append(GTK_BOX(D.bar), D.sitting);
  gtk_box_append(GTK_BOX(D.bar), scroller);
  gtk_box_append(GTK_BOX(D.bar), D.status);
  gtk_box_append(GTK_BOX(D.bar), D.countdown);
  gtk_box_append(GTK_BOX(D.bar), D.menu_button);
  gtk_window_set_child(GTK_WINDOW(D.window), D.bar);
  gtk_widget_set_sensitive(D.items_box, FALSE);
}

/* Fill defaults for the environment the dock needs, without a wrapper, so
 * /proc/PID/exe is this ELF. The session may override each of them. */
static void environment_defaults(void) {
#ifdef TIARIS_DOCK_SCHEMA_DIR
  g_setenv("GSETTINGS_SCHEMA_DIR", TIARIS_DOCK_SCHEMA_DIR, FALSE);
#endif
#ifdef TIARIS_DOCK_GIO_MODULES
  g_setenv("GIO_EXTRA_MODULES", TIARIS_DOCK_GIO_MODULES, FALSE);
#endif
  /* GNOME Kiosk forces this profile for itself; the dock must write to the
   * same database so Kiosk and the apps see the accessibility keys. */
  g_setenv("DCONF_PROFILE", "gnomekiosk", FALSE);
  g_setenv("GDK_BACKEND", "wayland", TRUE);
}

static gboolean parse_arguments(int argc, char **argv, int *height) {
  *height = DOCK_DEFAULT_HEIGHT;
  for (int i = 1; i < argc; i++) {
    if (g_strcmp0(argv[i], "--height") != 0 || i + 1 >= argc) return FALSE;
    gchar *end = NULL;
    gint64 value = g_ascii_strtoll(argv[++i], &end, 10);
    if (!end || *end || value < 32 || value > 256) return FALSE;
    *height = (int)value;
  }
  return TRUE;
}

int main(int argc, char **argv) {
  int height;
  if (getuid() == 0 || prctl(PR_SET_DUMPABLE, 0) != 0) return 1;
  if (!parse_arguments(argc, argv, &height)) {
    g_printerr("usage: tiaris-exam-dock [--height N]\n");
    return 2;
  }
#ifdef TIARIS_DOCK_TEST_BROKER
  const char *socket_override = g_getenv("TIARIS_EXAM_DOCK_SOCKET");
  if (socket_override && *socket_override) dock_socket_path = socket_override;
#endif
  environment_defaults();
  g_set_prgname("com.tiaris.ExamDock");
  g_set_application_name(S.window_title);
  gtk_init();

  D.buttons = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  D.jobs = g_async_queue_new();
  D.phase = DOCK_TIME_NORMAL;
  D.applications = settings_for("org.gnome.desktop.a11y.applications", "screen-reader-enabled");
  D.a11y_interface = settings_for("org.gnome.desktop.a11y.interface", "high-contrast");
  D.interface = settings_for("org.gnome.desktop.interface", "text-scaling-factor");
  build_window(height);
  if (D.applications) g_signal_connect(D.applications, "changed", G_CALLBACK(settings_changed), NULL);
  if (D.a11y_interface) g_signal_connect(D.a11y_interface, "changed", G_CALLBACK(settings_changed), NULL);
  if (D.interface) g_signal_connect(D.interface, "changed", G_CALLBACK(settings_changed), NULL);
  toggles_sync();
  appearance_apply();

  g_thread_unref(g_thread_new("broker", worker, NULL));
  gtk_window_present(GTK_WINDOW(D.window));
  tick(NULL);
  g_timeout_add(1000, tick, NULL);
  GMainLoop *loop = g_main_loop_new(NULL, FALSE);
  g_main_loop_run(loop);
  return 0;
}
#endif /* TIARIS_DOCK_NO_UI */
