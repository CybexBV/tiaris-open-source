/* SPDX-License-Identifier: GPL-2.0-or-later
 * Governed native Mutter event admission and window presentation for the
 * Tiaris Classroom student session. Input is checked before Shell captured
 * events, global shortcuts, gestures and Wayland client forwarding.
 *
 * Hooks, verified against the pinned Mutter 50.2 source (nixpkgs
 * 74cc63f702f7d60a557e152a57b40fb1fd0f72ac); patch-mutter.py wires them and
 * refuses to build when any anchor drifts:
 *  - src/core/events.c meta_display_handle_event(): tiaris_classroom_filter()
 *    runs before meta_display_process_captured_input(); all keybindings
 *    (meta_keybindings_process_event) are skipped while the gate is active.
 *    get_window_for_event() is NULL for Shell actors and during stage grabs.
 *  - Input-only stage grabs (clutter_stage_grab_input_only_inactive(), actor
 *    "input only grab actor", a direct stage child) are not Shell grabs. A
 *    client's xdg_popup (menus, popovers, combo boxes) and drag-and-drop take
 *    one through meta-wayland-input.c, an interactive window move or resize
 *    through meta-window-drag.c. Clutter gives their events to the grab's own
 *    handler, never to a Shell actor. The window that owns the grab decides:
 *    the dragged window, the drag's origin surface, or the toplevel of the
 *    xdg_popup holding Wayland keyboard focus (popup_grab_get_focus_surface()
 *    in meta-wayland-popup.c gives key focus to the top popup).
 *  - clutter_stage_get_event_actor(): pointer/touch events target the picked
 *    actor, key events the key focus. During a grab Clutter delivers an event
 *    whose target lies outside the grab actor to the grab actor only
 *    (clutter_actor_collect_event_actors()), so the grab actor is the target.
 *  - src/core/window.c: meta_window_recalc_features() forces skip-taskbar and
 *    skip-pager (and notifies skip-taskbar, which ShellApp, Dash to Dock
 *    getInterestingWindows(), Alt-Tab and the overview honour);
 *    meta_window_should_be_showing_on_workspace() hides the actor and removes
 *    the window from default focus (workspace.c is_focusable());
 *    meta_window_focus() and meta_window_unminimize() refuse.
 *  - src/core/delete.c: meta_window_delete() and meta_window_kill() refuse.
 */
#include <json-glib/json-glib.h>
#include <glib-unix.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <string.h>

#include "compositor/meta-window-drag.h"
#include "wayland/meta-wayland-data-device.h"
#include "wayland/meta-wayland-keyboard.h"
#include "wayland/meta-wayland-xdg-shell.h"

/* Shell actor names set only by the companion extension. Clients cannot name
 * Shell actors; without the companion nothing is named and all Shell input
 * stays blocked. A deny-named ancestor always wins. */
#define TIARIS_ALLOW_NAME "tiaris-classroom-allow"
#define TIARIS_DENY_NAME "tiaris-classroom-deny"

G_GNUC_INTERNAL gboolean tiaris_classroom_window_presentable (MetaWindow *window);
G_GNUC_INTERNAL gboolean tiaris_classroom_kill_refused (MetaWindow *window);

static guint64 tiaris_generation;
static MetaDisplay *tiaris_display;
static gint64 tiaris_deadline, tiaris_watchdog, tiaris_request_time;
/* Presentation follows the last accepted owner set until that reply's own
 * watchdog. A failed or transient reply withdraws input at once (above), but
 * never minimizes every window for a single broker hiccup, and never shows
 * anything the last accepted reply did not admit. */
static gint64 tiaris_presentation_watchdog;
static gboolean tiaris_presentation_fresh;
static guint64 tiaris_epoch = 1;
/* cgroup -> TiarisOwner of the last accepted reply. */
static GHashTable *tiaris_app_owners;
static gboolean tiaris_dedicated;
static int tiaris_socket = -1;
static guint tiaris_source, tiaris_poll_source;
static GByteArray *tiaris_buffer;
static gchar *tiaris_compositor_instance;

/* One admitted app unit. `unit` (owner "identity":"unit", Flexible app
 * security) admits any root-owned, non-writable store program in the unit;
 * otherwise only the reviewed `executables`. They stay non-empty either way,
 * so a filter without unit owners never matches an interpreter. */
typedef struct {
  gchar **executables;
  gboolean unit;
} TiarisOwner;

static void
tiaris_owner_free (TiarisOwner *owner)
{
  g_strfreev (owner->executables);
  g_free (owner);
}

typedef struct {
  guint64 epoch;              /* tiaris_epoch of the cached verdict */
  gboolean presentable;
  gboolean reconciled;        /* last_presentable is valid */
  gboolean last_presentable;
  gboolean policy_minimized;  /* minimized by Tiaris, restored by Tiaris */
} TiarisWindowState;

static gint64
tiaris_boottime (void)
{
  struct timespec now;
  return clock_gettime (CLOCK_BOOTTIME, &now) == 0 ? (gint64) now.tv_sec * 1000 + now.tv_nsec / 1000000 : 0;
}

static gboolean
tiaris_classroom_active (void)
{
  gint64 now = tiaris_boottime ();
  return tiaris_dedicated || (tiaris_generation > 0 && now > 0 && now < tiaris_deadline && now < tiaris_watchdog);
}

/* Admitted when the window's Wayland peer runs in a registered app cgroup, as
 * the session user, with a root-owned, non-writable store executable that is
 * one of the owner's reviewed executables (or any such program for a unit
 * owner), under an unexpired policy. */
static gboolean
tiaris_owner_admits (MetaWindow *window, gint64 deadline)
{
  char path[96];
  struct stat facts;
  g_autofree gchar *executable = NULL;
  g_autofree gchar *cgroup = NULL;
  gint64 now;
  pid_t pid;
  if (!window || window->client_type != META_WINDOW_CLIENT_TYPE_WAYLAND)
    return FALSE;
  /* Mutter derives this PID from wl_client_get_credentials, never app_id. */
  pid = meta_window_get_pid (window);
  if (pid <= 0) return FALSE;
  now = tiaris_boottime ();
  if (now <= 0 || now >= deadline) return FALSE;
  g_snprintf (path, sizeof path, "/proc/%d/cgroup", pid);
  if (!g_file_get_contents (path, &cgroup, NULL, NULL) || !tiaris_app_owners) return FALSE;
  const TiarisOwner *owner = g_hash_table_lookup (tiaris_app_owners, g_strchomp (cgroup));
  if (!owner) return FALSE;
  g_snprintf (path, sizeof path, "/proc/%d", pid);
  if (stat (path, &facts) != 0 || facts.st_uid != getuid ()) return FALSE;
  g_snprintf (path, sizeof path, "/proc/%d/exe", pid);
  if (stat (path, &facts) != 0 || facts.st_uid != 0 || (facts.st_mode & 022) != 0) return FALSE;
  executable = g_file_read_link (path, NULL);
  if (!executable || !g_str_has_prefix (executable, "/nix/store/")) return FALSE;
  /* Flexible: the unit, uid and store-program checks above are the identity. */
  if (owner->unit) return TRUE;
  return g_strv_contains ((const gchar * const *) owner->executables, executable);
}

static gboolean
tiaris_classroom_allowed (MetaWindow *window)
{
  return tiaris_owner_admits (window, tiaris_watchdog);
}

static TiarisWindowState *
tiaris_window_state (MetaWindow *window)
{
  static GQuark quark;
  TiarisWindowState *state;
  if (!quark) quark = g_quark_from_static_string ("tiaris-classroom-window-state");
  state = g_object_get_qdata (G_OBJECT (window), quark);
  if (!state) {
    state = g_new0 (TiarisWindowState, 1);
    g_object_set_qdata_full (G_OBJECT (window), quark, state, g_free);
  }
  return state;
}

/* In a dedicated session a client window is presentable only while the last
 * accepted policy admits it (frozen units are never in app_owners). The
 * verdict is cached per policy epoch; every accepted reply starts an epoch. */
gboolean
tiaris_classroom_window_presentable (MetaWindow *window)
{
  TiarisWindowState *state;
  if (!tiaris_dedicated) return TRUE;
  if (!window) return FALSE;
  state = tiaris_window_state (window);
  if (state->epoch != tiaris_epoch) {
    state->presentable = tiaris_owner_admits (window, tiaris_presentation_watchdog);
    state->epoch = tiaris_epoch;
  }
  return state->presentable;
}

/* Force Quit and other kills are never available to a governed session; the
 * broker owns application lifetime. */
gboolean
tiaris_classroom_kill_refused (MetaWindow *window)
{
  (void) window;
  return tiaris_classroom_active ();
}

/* Non-presentable windows are minimized (recorded), skip-taskbar, hidden and
 * never focused; only windows Tiaris minimized are restored. */
static void
tiaris_reconcile_windows (void)
{
  GSList *windows;
  if (!tiaris_display || !tiaris_dedicated) return;
  windows = meta_display_list_windows (tiaris_display, META_LIST_INCLUDE_OVERRIDE_REDIRECT);
  for (GSList *item = windows; item; item = item->next) {
    MetaWindow *window = item->data;
    TiarisWindowState *state;
    gboolean presentable;
    if (window->unmanaging) continue;
    presentable = tiaris_classroom_window_presentable (window);
    state = tiaris_window_state (window);
    if (state->reconciled && state->last_presentable == presentable) continue;
    state->reconciled = TRUE;
    state->last_presentable = presentable;
    if (!presentable && !window->override_redirect && !window->minimized && window->has_minimize_func) {
      meta_window_minimize (window);
      state->policy_minimized = window->minimized;
    }
    if (!window->override_redirect) meta_window_recalc_features (window);
    meta_window_queue (window, META_QUEUE_CALC_SHOWING);
    if (presentable && state->policy_minimized) {
      state->policy_minimized = FALSE;
      if (!window->override_redirect) meta_window_unminimize (window);
    }
  }
  g_slist_free (windows);
}

static void
tiaris_presentation_tick (gboolean policy_accepted)
{
  gint64 now = tiaris_boottime ();
  gboolean fresh = now > 0 && now < tiaris_presentation_watchdog;
  if (policy_accepted || fresh != tiaris_presentation_fresh) tiaris_epoch++;
  tiaris_presentation_fresh = fresh;
  tiaris_reconcile_windows ();
}

static void
tiaris_observe_window (JsonBuilder *builder, MetaWindow *window)
{
  if (!window || window->client_type != META_WINDOW_CLIENT_TYPE_WAYLAND) {
    json_builder_add_null_value (builder); return;
  }
  pid_t pid = meta_window_get_pid (window);
  char path[96];
  g_snprintf (path, sizeof path, "/proc/%d/stat", pid);
  g_autofree gchar *text = NULL;
  if (pid <= 0 || !g_file_get_contents (path, &text, NULL, NULL)) {
    json_builder_add_null_value (builder); return;
  }
  const gchar *tail = strrchr (text, ')');
  if (!tail || tail[1] != ' ') { json_builder_add_null_value (builder); return; }
  g_auto (GStrv) fields = g_strsplit (tail + 2, " ", 0);
  if (g_strv_length (fields) <= 19) { json_builder_add_null_value (builder); return; }
  ClutterActor *actor = CLUTTER_ACTOR (meta_window_get_compositor_private (window));
  json_builder_begin_object (builder);
  json_builder_set_member_name (builder, "pid"); json_builder_add_int_value (builder, pid);
  json_builder_set_member_name (builder, "start_time"); json_builder_add_string_value (builder, fields[19]);
  json_builder_set_member_name (builder, "mapped"); json_builder_add_boolean_value (builder, actor && clutter_actor_is_mapped (actor));
  json_builder_set_member_name (builder, "admitted"); json_builder_add_boolean_value (builder, tiaris_classroom_allowed (window));
  json_builder_end_object (builder);
}

static void
tiaris_next_window (MetaDisplay *display, guint32 timestamp)
{
  GSList *windows = meta_display_list_windows (display, META_LIST_SORTED);
  GSList *current = g_slist_find (windows, display->focus_window);
  GSList *next = current ? current->next : windows;
  for (guint pass = 0; pass < 2; pass++, next = windows) {
    for (GSList *item = next; item; item = item->next) {
      MetaWindow *candidate = item->data;
      if (tiaris_classroom_allowed (candidate)) {
        meta_window_unminimize (candidate);
        meta_window_activate (candidate, timestamp);
        g_slist_free (windows);
        return;
      }
    }
  }
  g_slist_free (windows);
}

static void
tiaris_close_socket (void)
{
  if (tiaris_socket >= 0) { close (tiaris_socket); tiaris_socket = -1; }
  g_clear_pointer (&tiaris_buffer, g_byte_array_unref);
}

/* The broker's managed grid replaces the retired student launcher: an empty
 * app set is valid only when the reply carries a well-formed managed_grid.
 * The grid's length is no fault (the 64 KiB frame bounds it): Mutter never
 * reads its IDs, and refusing a long grid would hide every window. */
static gboolean
tiaris_managed_grid_valid (JsonObject *policy)
{
  JsonNode *node = json_object_get_member (policy, "managed_grid");
  JsonObject *grid;
  JsonNode *ids, *digest;
  const gchar *text;
  if (!node || !JSON_NODE_HOLDS_OBJECT (node)) return FALSE;
  grid = json_node_get_object (node);
  ids = json_object_get_member (grid, "allowed_app_ids");
  digest = json_object_get_member (grid, "grid_digest");
  if (!ids || !JSON_NODE_HOLDS_ARRAY (ids)) return FALSE;
  if (!digest || !JSON_NODE_HOLDS_VALUE (digest) || json_node_get_value_type (digest) != G_TYPE_STRING) return FALSE;
  text = json_node_get_string (digest);
  return text && strlen (text) == 64 && strspn (text, "0123456789abcdef") == 64;
}

static gboolean
tiaris_receive (gint fd, GIOCondition condition, gpointer unused)
{
  guint8 bytes[8192];
  ssize_t count;
  guint32 size;
  g_autoptr (JsonParser) parser = NULL;
  GHashTable *owners = NULL;
  JsonObject *policy;
  JsonArray *rules;
  guint index;
  gboolean accepted = FALSE;
  (void) unused;
  /* The broker closes right after its reply, so HUP usually arrives together
   * with the data: read first; only EOF before a complete frame fails. */
  if (condition & G_IO_ERR) goto failure;
  count = recv (fd, bytes, sizeof bytes, 0);
  if (count <= 0) goto failure;
  g_byte_array_append (tiaris_buffer, bytes, count);
  if (tiaris_buffer->len < 4) return G_SOURCE_CONTINUE;
  memcpy (&size, tiaris_buffer->data, 4);
  if (size == 0 || size > 65536 || tiaris_buffer->len > size + 4) goto failure;
  if (tiaris_buffer->len < size + 4) return G_SOURCE_CONTINUE;
  parser = json_parser_new ();
  if (!json_parser_load_from_data (parser, (const gchar *) tiaris_buffer->data + 4, size, NULL) || !JSON_NODE_HOLDS_OBJECT (json_parser_get_root (parser))) goto failure;
  policy = json_node_get_object (json_parser_get_root (parser));
  /* Transient broker error replies (such as classroom_authority_changed_retry)
   * omit "active", and malformed frames may pass a non-boolean JSON value (e.g.
   * null or a number that JSON-GLib would otherwise coerce): fail closed on
   * input without clearing the presentation watchdog unless "active" is an
   * explicit JSON boolean FALSE. */
  JsonNode *active_node = json_object_get_member (policy, "active");
  if (!active_node || !JSON_NODE_HOLDS_VALUE (active_node) || json_node_get_value_type (active_node) != G_TYPE_BOOLEAN)
    goto failure;
  if (!json_node_get_boolean (active_node))
    {
      if (json_object_has_member (policy, "cleanup_ack") && json_object_get_boolean_member (policy, "cleanup_ack")) tiaris_generation = 0;
      tiaris_deadline = tiaris_watchdog = tiaris_presentation_watchdog = 0;
      goto failure;
    }
  if (!json_object_has_member (policy, "app_owners") || !json_object_has_member (policy, "generation") || !json_object_has_member (policy, "hard_boottime_ms") || !json_object_has_member (policy, "lease_boottime_ms") || !json_object_has_member (policy, "watchdog_boottime_ms")) goto failure;
  rules = json_object_get_array_member (policy, "app_owners");
  if (!rules || json_array_get_length (rules) > 256) goto failure;
  /* Build the replacement set first; a malformed reply never leaves a
   * partially replaced owner table behind. */
  owners = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, (GDestroyNotify) tiaris_owner_free);
  for (index = 0; index < json_array_get_length (rules); index++) {
    JsonObject *owner = json_array_get_object_element (rules, index);
    if (!owner || !json_object_has_member (owner, "cgroup") || !json_object_has_member (owner, "executables")) goto failure;
    const gchar *group = json_object_get_string_member (owner, "cgroup");
    JsonArray *identities = json_object_get_array_member (owner, "executables");
    if (!group || !g_str_has_prefix (group, "0::/user.slice/") ||
        !identities || json_array_get_length (identities) == 0 || json_array_get_length (identities) > 400 ||
        g_hash_table_contains (owners, group)) goto failure;
    /* "identity" is absent (exact executables) or "unit"; anything else
     * refuses the whole reply. */
    const gchar *kind = json_object_has_member (owner, "identity") ? json_object_get_string_member (owner, "identity") : NULL;
    if (json_object_has_member (owner, "identity") && g_strcmp0 (kind, "unit") != 0) goto failure;
    gchar **executables = g_new0 (gchar *, json_array_get_length (identities) + 1);
    for (guint identity = 0; identity < json_array_get_length (identities); identity++) {
      const gchar *program = json_array_get_string_element (identities, identity);
      if (!program || !g_str_has_prefix (program, "/nix/store/")) { g_strfreev (executables); goto failure; }
      executables[identity] = g_strdup (program);
    }
    TiarisOwner *entry = g_new0 (TiarisOwner, 1);
    entry->executables = executables;
    entry->unit = kind != NULL;
    g_hash_table_insert (owners, g_strdup (group), entry);
  }
  /* There is no student-launcher exemption: an empty app set is valid only
   * for the managed grid, whose Shell surfaces the companion names. */
  if (json_array_get_length (rules) == 0 && !tiaris_managed_grid_valid (policy)) goto failure;
  g_clear_pointer (&tiaris_app_owners, g_hash_table_unref);
  tiaris_app_owners = g_steal_pointer (&owners);
  tiaris_generation = json_object_get_int_member (policy, "generation");
  tiaris_deadline = MIN (json_object_get_int_member (policy, "hard_boottime_ms"), json_object_get_int_member (policy, "lease_boottime_ms"));
  tiaris_watchdog = json_object_get_int_member (policy, "watchdog_boottime_ms");
  tiaris_presentation_watchdog = tiaris_watchdog;
  accepted = TRUE;
failure:
  g_clear_pointer (&owners, g_hash_table_unref);
  if (!accepted) tiaris_watchdog = 0;
  tiaris_source = 0;
  tiaris_close_socket ();
  tiaris_presentation_tick (accepted);
  return G_SOURCE_REMOVE;
}

static gboolean
tiaris_poll (gpointer unused)
{
  struct sockaddr_un address = { .sun_family = AF_UNIX };
  struct ucred credentials;
  socklen_t credentials_size = sizeof credentials;
  g_autofree gchar *body = NULL;
  g_autoptr (GByteArray) frame = NULL;
  guint32 size;
  guint allowed_windows = 0;
  (void) unused;
  tiaris_presentation_tick (FALSE);
  if (tiaris_socket >= 0)
    {
      if (tiaris_boottime () - tiaris_request_time > 1000)
        { g_source_remove (tiaris_source); tiaris_source = 0; tiaris_close_socket (); }
      return G_SOURCE_CONTINUE;
    }
  tiaris_socket = socket (AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (tiaris_socket < 0) return G_SOURCE_CONTINUE;
  g_strlcpy (address.sun_path, "/run/tiaris-classroom/session.sock", sizeof address.sun_path);
  if (connect (tiaris_socket, (struct sockaddr *) &address, sizeof address) != 0 || getsockopt (tiaris_socket, SOL_SOCKET, SO_PEERCRED, &credentials, &credentials_size) != 0 || credentials.uid != 0)
    { tiaris_close_socket (); return G_SOURCE_CONTINUE; }
  if (tiaris_display) {
    GSList *windows = meta_display_list_windows (tiaris_display, META_LIST_DEFAULT);
    for (GSList *item = windows; item; item = item->next) if (tiaris_classroom_allowed (item->data)) allowed_windows++;
    g_slist_free (windows);
  }
  if (!tiaris_compositor_instance) tiaris_compositor_instance = g_uuid_string_random ();
  g_autoptr (JsonBuilder) builder = json_builder_new ();
  json_builder_begin_object (builder);
  json_builder_set_member_name (builder, "type"); json_builder_add_string_value (builder, "desktop_poll");
  json_builder_set_member_name (builder, "generation"); json_builder_add_int_value (builder, tiaris_generation);
  json_builder_set_member_name (builder, "enforced"); json_builder_add_boolean_value (builder, tiaris_classroom_active ());
  json_builder_set_member_name (builder, "allowed_windows"); json_builder_add_int_value (builder, allowed_windows);
  json_builder_set_member_name (builder, "native_window_observation"); json_builder_begin_object (builder);
  json_builder_set_member_name (builder, "compositor_instance"); json_builder_add_string_value (builder, tiaris_compositor_instance);
  json_builder_set_member_name (builder, "observed_boottime_ms"); json_builder_add_int_value (builder, tiaris_boottime ());
  json_builder_set_member_name (builder, "focused_window"); tiaris_observe_window (builder, tiaris_display ? tiaris_display->focus_window : NULL);
  json_builder_set_member_name (builder, "app_windows"); json_builder_begin_array (builder);
  if (tiaris_display) {
    GSList *windows = meta_display_list_windows (tiaris_display, META_LIST_DEFAULT);
    guint observed = 0;
    for (GSList *item = windows; item && observed < 256; item = item->next) {
      MetaWindow *window = item->data;
      if (window->client_type != META_WINDOW_CLIENT_TYPE_WAYLAND || meta_window_get_pid (window) <= 0) continue;
      char path[96]; struct stat facts;
      g_snprintf (path, sizeof path, "/proc/%d/stat", meta_window_get_pid (window));
      if (stat (path, &facts) != 0) continue;
      tiaris_observe_window (builder, window); observed++;
    }
    g_slist_free (windows);
  }
  json_builder_end_array (builder); json_builder_end_object (builder);
  json_builder_end_object (builder);
  g_autoptr (JsonGenerator) generator = json_generator_new ();
  g_autoptr (JsonNode) root = json_builder_get_root (builder);
  json_generator_set_root (generator, root);
  body = json_generator_to_data (generator, NULL);
  size = strlen (body);
  frame = g_byte_array_new ();
  g_byte_array_append (frame, (const guint8 *) &size, 4);
  g_byte_array_append (frame, (const guint8 *) body, size);
  if (send (tiaris_socket, frame->data, frame->len, MSG_NOSIGNAL) != frame->len)
    { tiaris_close_socket (); return G_SOURCE_CONTINUE; }
  tiaris_request_time = tiaris_boottime ();
  tiaris_buffer = g_byte_array_new ();
  tiaris_source = g_unix_fd_add (tiaris_socket, G_IO_IN | G_IO_HUP | G_IO_ERR, tiaris_receive, NULL);
  return G_SOURCE_CONTINUE;
}

static void
tiaris_classroom_start (MetaDisplay *display)
{
  tiaris_display = display;
  tiaris_dedicated = g_strcmp0 (g_getenv ("TIARIS_CLASSROOM_SESSION"), "1") == 0;
  tiaris_poll_source = g_timeout_add (500, tiaris_poll, NULL);
}

static void
tiaris_classroom_stop (void)
{
  if (tiaris_poll_source) g_source_remove (tiaris_poll_source);
  if (tiaris_source) g_source_remove (tiaris_source);
  tiaris_poll_source = tiaris_source = 0;
  tiaris_close_socket ();
  tiaris_display = NULL;
}

static gboolean
tiaris_shell_event_type_admitted (const ClutterEvent *event, ClutterEventType type)
{
  switch (type)
    {
    case CLUTTER_MOTION:
    case CLUTTER_ENTER:
    case CLUTTER_LEAVE:
    case CLUTTER_SCROLL:
    case CLUTTER_TOUCH_BEGIN:
    case CLUTTER_TOUCH_UPDATE:
    case CLUTTER_TOUCH_END:
    case CLUTTER_TOUCH_CANCEL:
    case CLUTTER_KEY_PRESS:
    case CLUTTER_KEY_RELEASE:
      return TRUE;
    case CLUTTER_BUTTON_PRESS:
    case CLUTTER_BUTTON_RELEASE:
      /* Secondary and middle buttons would open context menus. */
      return clutter_event_get_button (event) == CLUTTER_BUTTON_PRIMARY;
    default:
      return FALSE;
    }
}

/* An allow-named ancestor admits; a deny-named ancestor always blocks. The
 * stage itself and any ancestor that contains the window group (uiGroup)
 * never count as allow, so a mis-named root cannot open everything. */
static gboolean
tiaris_shell_actor_admitted (MetaDisplay *display, ClutterActor *target)
{
  MetaCompositor *compositor = meta_display_get_compositor (display);
  ClutterActor *window_group = compositor ? meta_compositor_get_window_group (compositor) : NULL;
  gboolean allowed = FALSE;
  for (ClutterActor *ancestor = target; ancestor && clutter_actor_get_parent (ancestor); ancestor = clutter_actor_get_parent (ancestor)) {
    const gchar *name = clutter_actor_get_name (ancestor);
    if (g_strcmp0 (name, TIARIS_DENY_NAME) == 0) return FALSE;
    if (g_strcmp0 (name, TIARIS_ALLOW_NAME) == 0 &&
        !(window_group && (ancestor == window_group || clutter_actor_contains (ancestor, window_group))))
      allowed = TRUE;
  }
  return allowed;
}

static gboolean
tiaris_shell_admitted (MetaDisplay *display, const ClutterEvent *event, ClutterEventType type, ClutterActor *target)
{
  ClutterActor *grab;
  if (!tiaris_shell_event_type_admitted (event, type)) return FALSE;
  /* Clutter delivers an event outside the grab actor to the grab actor only. */
  grab = clutter_stage_get_grab_actor (stage_from_display (display));
  if (grab && (!target || (target != grab && !clutter_actor_contains (grab, target))))
    target = grab;
  return target && tiaris_shell_actor_admitted (display, target);
}

/* Clutter's name for the actor of an input-only grab. Only Mutter and the
 * Shell name stage children; clients cannot name actors. */
#define TIARIS_INPUT_ONLY_GRAB_NAME "input only grab actor"

/* The window that owns the topmost stage grab when that grab is input-only:
 * a window move or resize, a Wayland drag-and-drop, or a client's xdg_popup.
 * NULL for a Shell grab, no grab, or a grab whose owner is unknown; the Shell
 * rules (which refuse every such event) then apply, so the gate fails closed. */
static MetaWindow *
tiaris_input_grab_owner (MetaDisplay *display)
{
  ClutterStage *stage = stage_from_display (display);
  ClutterActor *grab = clutter_stage_get_grab_actor (stage);
  MetaCompositor *compositor = meta_display_get_compositor (display);
  MetaWaylandCompositor *wayland = meta_context_get_wayland_compositor (meta_display_get_context (display));
  MetaWindowDrag *drag;
  MetaWaylandDragGrab *dnd;
  MetaWaylandSurface *surface;
  if (!grab || clutter_actor_get_parent (grab) != CLUTTER_ACTOR (stage) ||
      g_strcmp0 (clutter_actor_get_name (grab), TIARIS_INPUT_ONLY_GRAB_NAME) != 0)
    return NULL;
  drag = compositor ? meta_compositor_get_current_window_drag (compositor) : NULL;
  if (drag) return meta_window_drag_get_window (drag);
  if (!wayland || !wayland->seat) return NULL;
  dnd = meta_wayland_data_device_get_current_grab (&wayland->seat->data_device);
  if (dnd) {
    surface = meta_wayland_drag_grab_get_origin (dnd);
    return surface ? meta_wayland_surface_get_toplevel_window (surface) : NULL;
  }
  /* Outside a popup grab Wayland key focus is a toplevel, never a popup. */
  surface = wayland->seat->keyboard ? meta_wayland_keyboard_get_focus_surface (wayland->seat->keyboard) : NULL;
  if (surface && surface->role && META_IS_WAYLAND_XDG_POPUP (surface->role))
    return meta_wayland_surface_get_toplevel_window (surface);
  return NULL;
}

/* A Shell modal grab (the Classroom "Eyes on me" curtain, a Shell menu, the
 * overview) holds the stage: any stage grab except an app's input-only grab.
 * Alt+Tab then moves no focus behind it. */
static gboolean
tiaris_shell_grab_active (MetaDisplay *display)
{
  ClutterStage *stage = stage_from_display (display);
  ClutterActor *grab = clutter_stage_get_grab_actor (stage);
  return grab && !(clutter_actor_get_parent (grab) == CLUTTER_ACTOR (stage) &&
                   g_strcmp0 (clutter_actor_get_name (grab), TIARIS_INPUT_ONLY_GRAB_NAME) == 0);
}

static gboolean
tiaris_classroom_filter (MetaDisplay *display, const ClutterEvent *event, ClutterActor *actor)
{
  ClutterEventType type = clutter_event_type (event);
  ClutterActor *target;
  MetaWindow *window;
  if (!tiaris_classroom_active ()) return FALSE;
  /* The lock groups are server-owned Shell actors, not client names/app IDs.
   * Permit only their descendants so authentication remains usable while the
   * broker independently terminalizes the locked login's lesson authority.
   */
  target = IS_KEY_EVENT (type) ? clutter_stage_get_key_focus (stage_from_display (display)) : actor;
  for (ClutterActor *ancestor = target; ancestor; ancestor = clutter_actor_get_parent (ancestor)) {
    const gchar *name = clutter_actor_get_name (ancestor);
    if (g_strcmp0 (name, "lockScreenGroup") == 0 || g_strcmp0 (name, "lockDialogGroup") == 0) return FALSE;
  }

  if (type == CLUTTER_DEVICE_ADDED || type == CLUTTER_DEVICE_REMOVED || type == CLUTTER_NOTHING) return FALSE;
  if (type == CLUTTER_TOUCHPAD_PINCH || type == CLUTTER_TOUCHPAD_SWIPE || type == CLUTTER_TOUCHPAD_HOLD) return TRUE;
  if ((type == CLUTTER_KEY_PRESS || type == CLUTTER_KEY_RELEASE) &&
      clutter_event_get_key_symbol (event) == CLUTTER_KEY_Tab &&
      (clutter_event_get_state (event) & CLUTTER_MOD1_MASK)) {
    if (type == CLUTTER_KEY_PRESS && !tiaris_shell_grab_active (display))
      tiaris_next_window (display, clutter_event_get_time (event));
    return TRUE;
  }
  /* Pointer/touch actors are compositor-picked; keyboard uses the real focus.
   * Application windows need an admitted owner. Shell surfaces need a
   * companion allow name (dock, app grid, search, status item) and an
   * admitted event type; everything else in the Shell stays blocked.
   * An input-only grab (an app's open menu or popover, a drag, a window
   * move) hides the window from get_window_for_event(); its owner decides,
   * otherwise no click or Escape could ever close the menu.
   */
  window = tiaris_input_grab_owner (display);
  if (window) return !tiaris_classroom_allowed (window);
  window = get_window_for_event (display, event, actor);
  if (window) return !tiaris_classroom_allowed (window);
  return !tiaris_shell_admitted (display, event, type, target);
}
