/* SPDX-License-Identifier: GPL-2.0-or-later
 * Governed native Mutter event admission. Input is checked before Shell
 * captured events, global shortcuts, gestures and Wayland client forwarding.
 */
#include <json-glib/json-glib.h>
#include <glib-unix.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <string.h>

static guint64 tiaris_generation;
static MetaDisplay *tiaris_display;
static gint64 tiaris_deadline, tiaris_watchdog, tiaris_request_time;
static GHashTable *tiaris_app_owners;
static gboolean tiaris_dedicated;
static gint64 tiaris_student_pid;
static gchar *tiaris_student_executable, *tiaris_student_start;
static int tiaris_socket = -1;
static guint tiaris_source, tiaris_poll_source;
static GByteArray *tiaris_buffer;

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

static gboolean
tiaris_classroom_allowed (MetaWindow *window)
{
  char path[96];
  struct stat facts;
  g_autofree gchar *executable = NULL;
  pid_t pid;
  if (!window || window->client_type != META_WINDOW_CLIENT_TYPE_WAYLAND)
    return FALSE;
  /* Mutter derives this PID from wl_client_get_credentials, never app_id. */
  pid = meta_window_get_pid (window);
  if (pid <= 0) return FALSE;
  /* Root attests executable identity for the pinned non-dumpable indicator.
   * Its /proc/exe is intentionally unreadable to other same-UID processes. */
  if (pid == tiaris_student_pid && tiaris_student_executable) {
    if (!g_str_has_prefix (tiaris_student_executable, "/nix/store/") || stat (tiaris_student_executable, &facts) != 0 || facts.st_uid != 0 || (facts.st_mode & 022) != 0) return FALSE;
    g_snprintf (path, sizeof path, "/proc/%d/stat", pid);
    g_autofree gchar *process_stat = NULL;
    if (!g_file_get_contents (path, &process_stat, NULL, NULL)) return FALSE;
    const gchar *tail = strrchr (process_stat, ')');
    if (!tail || tail[1] != ' ') return FALSE;
    g_auto (GStrv) fields = g_strsplit (tail + 2, " ", 0);
    return g_strv_length (fields) > 19 && g_strcmp0 (fields[19], tiaris_student_start) == 0;
  }
  if (tiaris_boottime () <= 0 || tiaris_boottime () >= tiaris_watchdog) return FALSE;
  g_snprintf (path, sizeof path, "/proc/%d/cgroup", pid);
  g_autofree gchar *cgroup = NULL;
  if (!g_file_get_contents (path, &cgroup, NULL, NULL) || !tiaris_app_owners) return FALSE;
  const gchar * const *executables = g_hash_table_lookup (tiaris_app_owners, g_strchomp (cgroup));
  if (!executables) return FALSE;
  g_snprintf (path, sizeof path, "/proc/%d", pid);
  if (stat (path, &facts) != 0 || facts.st_uid != getuid ()) return FALSE;
  g_snprintf (path, sizeof path, "/proc/%d/exe", pid);
  if (stat (path, &facts) != 0 || facts.st_uid != 0 || (facts.st_mode & 022) != 0) return FALSE;
  executable = g_file_read_link (path, NULL);
  if (!executable || !g_str_has_prefix (executable, "/nix/store/")) return FALSE;
  if (g_strv_contains (executables, executable)) return TRUE;
  return FALSE;
}

/* Passive compositor evidence. No input permission or application identity is
 * inferred from visibility. The broker authenticates this native compositor and
 * independently matches its current root-launched indicator PID/start time. */
static gchar *tiaris_compositor_instance;
static guint64 tiaris_indicator_generation;
static ClutterActor *tiaris_indicator_actor;
static gulong tiaris_indicator_mapped_handler;
static gint64 tiaris_observed_pid;
static gchar *tiaris_observed_start;
static gboolean tiaris_indicator_mapped;
static guint64 tiaris_indicator_maps, tiaris_indicator_unmaps;
static gint64 tiaris_indicator_last_map, tiaris_indicator_last_unmap;

static void
tiaris_indicator_mapping (gboolean mapped)
{
  if (mapped == tiaris_indicator_mapped) return;
  tiaris_indicator_mapped = mapped;
  if (mapped) { tiaris_indicator_maps++; tiaris_indicator_last_map = tiaris_boottime (); }
  else { tiaris_indicator_unmaps++; tiaris_indicator_last_unmap = tiaris_boottime (); }
}

static void
tiaris_indicator_notify (GObject *actor, GParamSpec *property, gpointer unused)
{
  (void) property; (void) unused;
  tiaris_indicator_mapping (clutter_actor_is_mapped (CLUTTER_ACTOR (actor)));
}

static void
tiaris_indicator_destroyed (gpointer unused, GObject *actor)
{
  (void) unused; (void) actor;
  tiaris_indicator_mapping (FALSE);
  tiaris_indicator_actor = NULL;
  tiaris_indicator_mapped_handler = 0;
}

static void
tiaris_observe_indicator (void)
{
  if (!tiaris_compositor_instance) tiaris_compositor_instance = g_uuid_string_random ();
  if (tiaris_student_pid != tiaris_observed_pid ||
      g_strcmp0 (tiaris_student_start, tiaris_observed_start) != 0) {
    if (tiaris_indicator_actor) {
      g_signal_handler_disconnect (tiaris_indicator_actor, tiaris_indicator_mapped_handler);
      g_object_weak_unref (G_OBJECT (tiaris_indicator_actor), tiaris_indicator_destroyed, NULL);
    }
    tiaris_indicator_actor = NULL;
    tiaris_observed_pid = tiaris_student_pid;
    g_free (tiaris_observed_start);
    tiaris_observed_start = g_strdup (tiaris_student_start);
    tiaris_indicator_mapped = FALSE;
    tiaris_indicator_maps = tiaris_indicator_unmaps = 0;
    tiaris_indicator_last_map = tiaris_indicator_last_unmap = 0;
  }
  if (!tiaris_indicator_actor && tiaris_display && tiaris_observed_pid > 0) {
    GSList *windows = meta_display_list_windows (tiaris_display, META_LIST_DEFAULT);
    for (GSList *item = windows; item; item = item->next) {
      MetaWindow *window = item->data;
      if (meta_window_get_pid (window) != tiaris_observed_pid || !tiaris_classroom_allowed (window)) continue;
      ClutterActor *actor = CLUTTER_ACTOR (meta_window_get_compositor_private (window));
      if (!actor) continue;
      tiaris_indicator_actor = actor;
      g_object_weak_ref (G_OBJECT (actor), tiaris_indicator_destroyed, NULL);
      tiaris_indicator_mapped_handler = g_signal_connect (actor, "notify::mapped", G_CALLBACK (tiaris_indicator_notify), NULL);
      tiaris_indicator_mapping (clutter_actor_is_mapped (actor));
      break;
    }
    g_slist_free (windows);
  }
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

static gboolean
tiaris_receive (gint fd, GIOCondition condition, gpointer unused)
{
  guint8 bytes[8192];
  ssize_t count;
  guint32 size;
  g_autoptr (JsonParser) parser = NULL;
  JsonObject *policy;
  JsonArray *rules;
  guint index;
  gboolean accepted = FALSE;
  (void) unused;
  if (condition & (G_IO_ERR | G_IO_HUP)) goto failure;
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
  if (!json_object_has_member (policy, "active") || !json_object_get_boolean_member (policy, "active"))
    { if (json_object_has_member (policy, "cleanup_ack") && json_object_get_boolean_member (policy, "cleanup_ack")) tiaris_generation = 0; tiaris_deadline = tiaris_watchdog = 0; goto failure; }
  if (!json_object_has_member (policy, "app_owners") || !json_object_has_member (policy, "generation") || !json_object_has_member (policy, "hard_boottime_ms") || !json_object_has_member (policy, "lease_boottime_ms") || !json_object_has_member (policy, "watchdog_boottime_ms")) goto failure;
  rules = json_object_get_array_member (policy, "app_owners");
  if (!rules || json_array_get_length (rules) > 256) goto failure;
  g_clear_pointer (&tiaris_app_owners, g_hash_table_unref);
  tiaris_app_owners = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, (GDestroyNotify) g_strfreev);
  for (index = 0; index < json_array_get_length (rules); index++) {
    JsonObject *owner = json_array_get_object_element (rules, index);
    if (!owner || !json_object_has_member (owner, "cgroup") || !json_object_has_member (owner, "executables")) goto failure;
    const gchar *group = json_object_get_string_member (owner, "cgroup");
    JsonArray *identities = json_object_get_array_member (owner, "executables");
    if (!group || !g_str_has_prefix (group, "0::/user.slice/") ||
        !identities || json_array_get_length (identities) == 0 || json_array_get_length (identities) > 400 ||
        g_hash_table_contains (tiaris_app_owners, group)) goto failure;
    gchar **executables = g_new0 (gchar *, json_array_get_length (identities) + 1);
    for (guint identity = 0; identity < json_array_get_length (identities); identity++) {
      const gchar *program = json_array_get_string_element (identities, identity);
      if (!program || !g_str_has_prefix (program, "/nix/store/")) { g_strfreev (executables); goto failure; }
      executables[identity] = g_strdup (program);
    }
    g_hash_table_insert (tiaris_app_owners, g_strdup (group), executables);
  }
  g_clear_pointer (&tiaris_student_executable, g_free);
  g_clear_pointer (&tiaris_student_start, g_free);
  tiaris_student_pid = 0;
  if (json_object_has_member (policy, "student_launcher")) {
    JsonObject *student = json_object_get_object_member (policy, "student_launcher");
    if (student && json_object_has_member (student, "pid") && json_object_has_member (student, "executable") && json_object_has_member (student, "start_time")) {
      tiaris_student_pid = json_object_get_int_member (student, "pid");
      tiaris_student_executable = g_strdup (json_object_get_string_member (student, "executable"));
      tiaris_student_start = g_strdup (json_object_get_string_member (student, "start_time"));
    }
  }
  if (json_array_get_length (rules) == 0) {
    struct stat facts;
    /* Empty app sets are valid only with the separate root-attested indicator
     * identity. Never add its executable to the generic executable allowlist. */
    if (tiaris_student_pid <= 0 || tiaris_student_pid > G_MAXINT ||
        !tiaris_student_start || !*tiaris_student_start ||
        strspn (tiaris_student_start, "0123456789") != strlen (tiaris_student_start) ||
        !tiaris_student_executable || !g_str_has_prefix (tiaris_student_executable, "/nix/store/") ||
        stat (tiaris_student_executable, &facts) != 0 || !S_ISREG (facts.st_mode) ||
        facts.st_uid != 0 || (facts.st_mode & 022) != 0) goto failure;
  }
  tiaris_generation = json_object_get_int_member (policy, "generation");
  tiaris_indicator_generation = tiaris_generation;
  tiaris_deadline = MIN (json_object_get_int_member (policy, "hard_boottime_ms"), json_object_get_int_member (policy, "lease_boottime_ms"));
  tiaris_watchdog = json_object_get_int_member (policy, "watchdog_boottime_ms");
  accepted = TRUE;
failure:
  if (!accepted) tiaris_watchdog = 0;
  tiaris_source = 0;
  tiaris_close_socket ();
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
  tiaris_observe_indicator ();
  /* GTK may hide after the input gate receives cleanup_ack. Keep the last
   * indicator generation independent of input authority, so actual unmapping
   * is attributed to that exact predecessor without renewing its authority. */
  g_autoptr (JsonBuilder) builder = json_builder_new ();
  json_builder_begin_object (builder);
  json_builder_set_member_name (builder, "type"); json_builder_add_string_value (builder, "desktop_poll");
  json_builder_set_member_name (builder, "student_launcher_v1"); json_builder_add_boolean_value (builder, TRUE);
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
  if (tiaris_observed_pid > 0 && tiaris_observed_start) {
    json_builder_set_member_name (builder, "indicator_observation"); json_builder_begin_object (builder);
#define TIARIS_OBSERVE_INT(key, value) json_builder_set_member_name (builder, key); json_builder_add_int_value (builder, value)
    TIARIS_OBSERVE_INT ("schema_version", 1);
    json_builder_set_member_name (builder, "compositor_instance"); json_builder_add_string_value (builder, tiaris_compositor_instance);
    TIARIS_OBSERVE_INT ("generation", tiaris_indicator_generation);
    TIARIS_OBSERVE_INT ("observed_boottime_ms", tiaris_boottime ());
    TIARIS_OBSERVE_INT ("pid", tiaris_observed_pid);
    json_builder_set_member_name (builder, "start_time"); json_builder_add_string_value (builder, tiaris_observed_start);
    json_builder_set_member_name (builder, "mapped"); json_builder_add_boolean_value (builder, tiaris_indicator_mapped);
    TIARIS_OBSERVE_INT ("map_count", tiaris_indicator_maps);
    TIARIS_OBSERVE_INT ("unmap_count", tiaris_indicator_unmaps);
    TIARIS_OBSERVE_INT ("last_mapped_boottime_ms", tiaris_indicator_last_map);
    TIARIS_OBSERVE_INT ("last_unmapped_boottime_ms", tiaris_indicator_last_unmap);
#undef TIARIS_OBSERVE_INT
    json_builder_end_object (builder);
  }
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
  tiaris_observe_indicator ();
  tiaris_poll_source = g_timeout_add (500, tiaris_poll, NULL);
}

static void
tiaris_classroom_stop (void)
{
  if (tiaris_poll_source) g_source_remove (tiaris_poll_source);
  if (tiaris_source) g_source_remove (tiaris_source);
  tiaris_poll_source = tiaris_source = 0;
  tiaris_close_socket ();
  if (tiaris_indicator_actor) {
    g_signal_handler_disconnect (tiaris_indicator_actor, tiaris_indicator_mapped_handler);
    g_object_weak_unref (G_OBJECT (tiaris_indicator_actor), tiaris_indicator_destroyed, NULL);
  }
  tiaris_indicator_actor = NULL;
  tiaris_display = NULL;
}

static gboolean
tiaris_classroom_filter (MetaDisplay *display, const ClutterEvent *event, ClutterActor *actor)
{
  ClutterEventType type = clutter_event_type (event);
  ClutterActor *target;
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
    if (type == CLUTTER_KEY_PRESS) tiaris_next_window (display, clutter_event_get_time (event));
    return TRUE;
  }
  /* Pointer/touch actors are compositor-picked; keyboard uses the real focus.
   * Shell surfaces (overview, dock, notifications, launchers) have no allowed
   * application window and cannot receive input during the lesson.
   */
  return !tiaris_classroom_allowed (get_window_for_event (display, event, actor));
}
