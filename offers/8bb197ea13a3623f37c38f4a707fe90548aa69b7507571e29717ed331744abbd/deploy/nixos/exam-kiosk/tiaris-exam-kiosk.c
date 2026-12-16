/* SPDX-License-Identifier: GPL-2.0-or-later
 * Tiaris Exam v3 additions to GNOME Kiosk 50.1, wired in by patch-kiosk.py.
 * Public libmutter-18/Clutter/Mtk API only; Mutter is not patched. Patch set
 * K1-K7 of var/exam-kiosk-native-apps/plan.md (sections 1.3, 2.5 and 4):
 * K1 broker channel, K2 admission by kernel identity, K3 dock, K4 confinement
 * above the dock, K5 switching, keybindings and no client shortcut inhibitor,
 * K7 accessibility shortcuts.
 * K6 (no Kiosk D-Bus services, automount or GDM registration) is patcher-only. */
#include <clutter/clutter.h>
#include <meta/display.h>
#include <meta/keybindings.h>
#include <meta/meta-backend.h>
#include <meta/meta-context.h>
#include <meta/meta-external-constraint.h>
#include <meta/meta-inhibit-shortcuts-dialog.h>
#include <meta/meta-monitor-manager.h>
#include <meta/meta-plugin.h>
#include <meta/meta-window-actor.h>
#include <meta/meta-workspace-manager.h>
#include <meta/window.h>
#include <meta/workspace.h>
#include <mtk/mtk.h>
#include <gio/gio.h>
#include <glib-unix.h>
#include <json-glib/json-glib.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>

#define BROKER_SOCKET "/run/tiaris-exam/broker.sock"
#define FRAME_MAX 65536
#define RECORD_KEY "tiaris-exam-record"
#define ID_CHARS "abcdefghijklmnopqrstuvwxyz0123456789-"

void tiaris_exam_kiosk_start (MetaDisplay *display);
gboolean tiaris_exam_kiosk_map (MetaWindowActor *actor);
gboolean tiaris_exam_kiosk_filter_keybinding (MetaKeyBinding *binding);
MetaInhibitShortcutsDialog *tiaris_exam_kiosk_inhibit_shortcuts_dialog (MetaPlugin *plugin, MetaWindow *window);

typedef enum { ROLE_PENDING, ROLE_APP, ROLE_DOCK, ROLE_WINDOWLESS, ROLE_REFUSED } Role;

/* One policy entry: the dock, an app, or a window-less unit (Orca). An
 * installed app's closure: the store paths its executables may lie below. */
typedef struct {
        Role role;
        char *app_id, *cgroup;
        GStrv executables, closure;
} Rule;

/* Admission state of one MetaWindow (object data, freed when unmanaged). */
typedef struct {
        Role role;
        char *app_id, *cgroup, *executable;
        int pidfd;
        guint watch;
} Record;

static struct {
        MetaDisplay *display;
        MetaExternalConstraint *constraint;
        GSettings *applications, *a11y_interface, *interface;
        GPtrArray *rules; /* NULL until the first policy: nothing is admitted */
        guint64 generation, refused;
        int dock_height, dock_monitor;
        MtkRectangle dock_rect;
        MetaWindow *dock;
        int fd;
        guint fd_watch, report, relayout, ticks, accelerators[4];
        GByteArray *input;
        gint64 partial_since;
} T = { .fd = -1 };

static void queue_report (void);
static void queue_update_dock (void);
static void broker_close (void);
static gboolean focus_new (gpointer window);

static Record *record (MetaWindow *window)
{
        return window ? g_object_get_data (G_OBJECT (window), RECORD_KEY) : NULL;
}

static void record_free (Record *r)
{
        g_clear_handle_id (&r->watch, g_source_remove);
        if (r->pidfd >= 0)
                close (r->pidfd);
        g_free (r->app_id);
        g_free (r->cgroup);
        g_free (r->executable);
        g_free (r);
}

static void rule_free (Rule *rule)
{
        g_free (rule->app_id);
        g_free (rule->cgroup);
        g_strfreev (rule->executables);
        g_strfreev (rule->closure);
        g_free (rule);
}

/* ---- K2: admission by kernel identity ----------------------------------- */

static gboolean reviewed (const Rule *rule, const char *exe)
{
        for (guint i = 0; rule->closure && rule->closure[i]; i++) {
                size_t length = strlen (rule->closure[i]);

                if (strncmp (exe, rule->closure[i], length) == 0 && (exe[length] == '/' || exe[length] == '\0'))
                        return TRUE;
        }
        return g_strv_contains ((const char * const *) rule->executables, exe);
}

/* The rule whose exact cgroup holds PID. Window-showing rules also need our
 * uid and a reviewed, root-owned, not group/world-writable /proc/PID/exe
 * (ported from classroom-desktop/mutter-input-filter.h). */
static const Rule *identify (pid_t pid, char **executable)
{
        char path[64];
        struct stat facts;
        g_autofree char *cgroup = NULL, *exe = NULL;
        const Rule *rule = NULL;

        g_snprintf (path, sizeof path, "/proc/%d/cgroup", pid);
        if (pid <= 0 || T.rules == NULL || !g_file_get_contents (path, &cgroup, NULL, NULL))
                return NULL;
        g_strchomp (cgroup);
        for (guint i = 0; i < T.rules->len && rule == NULL; i++)
                if (g_strcmp0 (((Rule *) T.rules->pdata[i])->cgroup, cgroup) == 0)
                        rule = T.rules->pdata[i];
        if (rule == NULL || rule->role == ROLE_WINDOWLESS)
                return rule;
        g_snprintf (path, sizeof path, "/proc/%d", pid);
        if (stat (path, &facts) != 0 || facts.st_uid != getuid ())
                return NULL;
        g_snprintf (path, sizeof path, "/proc/%d/exe", pid);
        /* Landlock hides /proc/PID/exe between sibling domains: Kiosk and
         * every exam unit run under `tiaris-exam app-exec`, whose ruleset
         * already limits the unit to its reviewed executables. */
        if (stat (path, &facts) != 0 && errno == EACCES) {
                *executable = g_strdup ("landlock");
                return rule;
        }
        if (stat (path, &facts) != 0 || !S_ISREG (facts.st_mode) || facts.st_uid != 0 ||
            (facts.st_mode & 022) != 0 || (exe = g_file_read_link (path, NULL)) == NULL ||
            !reviewed (rule, exe))
                return NULL;
        *executable = g_steal_pointer (&exe);
        return rule;
}

static gboolean process_alive (int pidfd)
{
        struct pollfd poller = { .fd = pidfd, .events = POLLIN };

        return pidfd >= 0 && poll (&poller, 1, 0) == 0;
}

/* Re-check at map and focus: same live process, cgroup and executable. */
static gboolean still_admitted (MetaWindow *window, Record *r)
{
        g_autofree char *exe = NULL;
        const Rule *rule;

        if (r == NULL || (r->role != ROLE_APP && r->role != ROLE_DOCK) || !process_alive (r->pidfd))
                return FALSE;
        rule = identify (meta_window_get_pid (window), &exe);
        return rule && rule->role == r->role && !g_strcmp0 (rule->cgroup, r->cgroup) &&
               !g_strcmp0 (exe, r->executable);
}

/* Never show the window again and kill its process through the pidfd:
 * meta_window_kill () signals the bare pid, which may have been reused. A
 * client whose process is gone (socket passed on) just stays unmapped. */
static void refuse (MetaWindow *window, Record *r, gboolean signal_process)
{
        if (r->role == ROLE_REFUSED)
                return;
        if (r->role == ROLE_APP || r->role == ROLE_DOCK)
                meta_window_inhibit_mapped (window);
        r->role = ROLE_REFUSED;
        T.refused++;
        if (window == T.dock)
                T.dock = NULL;
        if (signal_process && r->pidfd >= 0 && syscall (SYS_pidfd_send_signal, r->pidfd, SIGKILL, NULL, 0) != 0 &&
            errno == EPERM)
                meta_window_kill (window); /* another uid: Mutter disconnects the client */
        queue_report ();
}

/* Kiosk's window-config heuristics make every window that is not
 * screen-sized "above", at each map: an app could then cover the dock's menu
 * and stay over the app the student activates. Only the dock is above. */
static void keep_normal (MetaWindow *window)
{
        if (meta_window_is_above (window))
                meta_window_unmake_above (window);
}

static gboolean on_process_exit (int fd, GIOCondition condition, gpointer window)
{
        Record *r = record (window);

        r->watch = 0;
        refuse (window, r, FALSE);
        return G_SOURCE_REMOVE;
}

static void evaluate (MetaWindow *window, Record *r)
{
        g_autofree char *exe = NULL;
        const Rule *rule;
        pid_t pid = meta_window_get_pid (window);

        if (T.rules == NULL || r->role == ROLE_REFUSED || r->role == ROLE_WINDOWLESS)
                return; /* fail closed: no policy yet, the window stays unmapped */
        if (r->role != ROLE_PENDING) {
                if (!still_admitted (window, r))
                        refuse (window, r, TRUE);
                return;
        }
        if (r->pidfd < 0 && pid > 0)
                r->pidfd = syscall (SYS_pidfd_open, pid, 0);
        rule = meta_window_get_client_type (window) == META_WINDOW_CLIENT_TYPE_WAYLAND ?
               identify (pid, &exe) : NULL;
        if (rule == NULL || !process_alive (r->pidfd)) {
                refuse (window, r, TRUE);
                return;
        }
        r->cgroup = g_strdup (rule->cgroup);
        r->role = rule->role;
        if (rule->role == ROLE_WINDOWLESS) {
                /* Orca's dialogs: close politely, never show or focus. */
                T.refused++;
                meta_window_delete (window, meta_display_get_current_time_roundtrip (T.display));
                queue_report ();
                return;
        }
        if (r->role == ROLE_APP)
                g_signal_connect (window, "notify::above", G_CALLBACK (keep_normal), NULL);
        r->app_id = g_strdup (rule->app_id);
        r->executable = g_steal_pointer (&exe);
        r->watch = g_unix_fd_add (r->pidfd, G_IO_IN, on_process_exit, window);
        meta_window_add_external_constraint (window, T.constraint);
        if (r->role == ROLE_DOCK && meta_window_get_transient_for (window) == NULL) {
                T.dock = window;
                meta_window_set_type (window, META_WINDOW_DOCK);
                meta_window_make_above (window);
                queue_update_dock ();
        }
        meta_window_uninhibit_mapped (window);
        queue_report ();
}

static void on_unmanaged (MetaWindow *window)
{
        if (window == T.dock)
                T.dock = NULL;
        g_object_set_data (G_OBJECT (window), RECORD_KEY, NULL);
        queue_report ();
}

static void on_window_created (MetaDisplay *display, MetaWindow *window)
{
        Record *r = g_new0 (Record, 1);

        r->pidfd = -1;
        g_object_set_data_full (G_OBJECT (window), RECORD_KEY, r, (GDestroyNotify) record_free);
        g_signal_connect (window, "unmanaged", G_CALLBACK (on_unmanaged), NULL);
        meta_window_inhibit_mapped (window); /* until the policy admits it */
        evaluate (window, r);
}

/* ---- K3/K4: dock and confinement ---------------------------------------- */

/* Where an admitted non-dock window may be: the work area of the dock's
 * monitor (the primary one), ending above the dock (Mutter ignores a bottom
 * strut when a monitor lies below, so this does not rely on the strut). A
 * second monitor shows no exam window: the dock, with the time left, the
 * help button and the battery, is only on the primary one. */
static void allowed_area (MetaWindow *window, MtkRectangle *area)
{
        meta_window_get_work_area_for_monitor (window, meta_display_get_primary_monitor (T.display), area);
        if (T.dock_height > 0 && area->y + area->height > T.dock_rect.y)
                area->height = MAX (0, T.dock_rect.y - area->y);
}

#define TIARIS_TYPE_CONSTRAINT (tiaris_constraint_get_type ())
G_DECLARE_FINAL_TYPE (TiarisConstraint, tiaris_constraint, TIARIS, CONSTRAINT, GObject)
struct _TiarisConstraint { GObject parent; };

/* Runs last for every admitted window, after fullscreen and maximize. */
static gboolean tiaris_constraint_constrain (MetaExternalConstraint *constraint, MetaWindow *window,
                                             MetaExternalConstraintInfo *info)
{
        MtkRectangle *rect = info->new_rect, area;

        if (window == T.dock) {
                *rect = T.dock_rect;
                return TRUE;
        }
        /* Mutter places an xdg_popup at the client's parent-relative offset
         * after constraints; update_clip keeps popups off the dock instead. */
        if (meta_window_get_window_type (window) == META_WINDOW_DROPDOWN_MENU)
                return FALSE;
        allowed_area (window, &area);
        rect->width = MIN (rect->width, area.width); /* 0 stays 0: the client chooses */
        rect->height = MIN (rect->height, area.height);
        rect->x = CLAMP (rect->x, area.x, area.x + area.width - rect->width);
        rect->y = CLAMP (rect->y, area.y, area.y + area.height - rect->height);
        return TRUE;
}

static void tiaris_constraint_iface_init (MetaExternalConstraintInterface *iface)
{
        iface->constrain = tiaris_constraint_constrain;
}

G_DEFINE_FINAL_TYPE_WITH_CODE (TiarisConstraint, tiaris_constraint, G_TYPE_OBJECT,
                               G_IMPLEMENT_INTERFACE (META_TYPE_EXTERNAL_CONSTRAINT,
                                                      tiaris_constraint_iface_init))
static void tiaris_constraint_class_init (TiarisConstraintClass *klass) { }
static void tiaris_constraint_init (TiarisConstraint *self) { }

/* Paint and pick nothing of a non-dock window outside its frame rectangle
 * and allowed area: popups, subsurfaces and oversized buffers included. */
static void update_clip (ClutterActor *actor)
{
        MetaWindow *window = meta_window_actor_get_meta_window (META_WINDOW_ACTOR (actor));
        MtkRectangle frame, buffer, area, clip = { 0 };

        if (window == NULL || window == T.dock)
                return;
        meta_window_get_frame_rect (window, &frame);
        meta_window_get_buffer_rect (window, &buffer);
        allowed_area (window, &area);
        if (!mtk_rectangle_intersect (&frame, &area, &clip))
                clip = (MtkRectangle) { buffer.x, buffer.y, 0, 0 };
        clutter_actor_set_clip (actor, clip.x - buffer.x, clip.y - buffer.y, clip.width, clip.height);
        /* A floating window resized by its client skips Mutter's constraints. */
        if (!mtk_rectangle_contains_rect (&area, &frame) &&
            meta_window_get_window_type (window) != META_WINDOW_DROPDOWN_MENU)
                queue_update_dock ();
}

/* Dock rectangle at the bottom of the primary monitor, a strut on every
 * workspace, then every admitted window re-constrained and re-clipped. */
static gboolean update_dock (gpointer unused)
{
        g_autoptr (GList) windows = meta_display_list_all_windows (T.display);
        MtkRectangle monitor;
        int height;

        T.relayout = 0;
        if (T.dock_height <= 0)
                return G_SOURCE_REMOVE;
        T.dock_monitor = meta_display_get_primary_monitor (T.display);
        meta_display_get_monitor_geometry (T.display, T.dock_monitor, &monitor);
        /* A dock taller than its monitor (the waiting screen) fills it. */
        height = MIN (T.dock_height, monitor.height);
        T.dock_rect = (MtkRectangle) { monitor.x, monitor.y + monitor.height - height, monitor.width, height };
        for (GList *l = meta_workspace_manager_get_workspaces (meta_display_get_workspace_manager (T.display));
             l; l = l->next) {
                MetaStrut strut = { T.dock_rect, META_SIDE_BOTTOM };
                GSList struts = { &strut, NULL };

                meta_workspace_set_builtin_struts (l->data, &struts);
        }
        for (GList *l = windows; l; l = l->next) {
                Record *r = record (l->data);
                GObject *actor = meta_window_get_compositor_private (l->data);
                MtkRectangle f;

                if (r == NULL || (r->role != ROLE_APP && r->role != ROLE_DOCK))
                        continue;
                meta_window_get_frame_rect (l->data, &f);
                if (meta_window_get_window_type (l->data) != META_WINDOW_DROPDOWN_MENU)
                        meta_window_move_resize_frame (l->data, FALSE, f.x, f.y, f.width, f.height);
                if (actor != NULL)
                        update_clip (CLUTTER_ACTOR (actor));
        }
        return G_SOURCE_REMOVE;
}

static void queue_update_dock (void)
{
        if (T.relayout == 0)
                T.relayout = g_idle_add (update_dock, NULL);
}

/* Called first in kiosk_compositor_map: FALSE keeps the actor hidden. */
gboolean tiaris_exam_kiosk_map (MetaWindowActor *actor)
{
        MetaWindow *window = meta_window_actor_get_meta_window (actor);
        Record *r = record (window);

        if (!still_admitted (window, r)) {
                if (r != NULL)
                        refuse (window, r, TRUE);
                return FALSE;
        }
        if (g_object_get_data (G_OBJECT (actor), RECORD_KEY) == NULL) {
                g_object_set_data (G_OBJECT (actor), RECORD_KEY, actor);
                g_signal_connect (actor, "notify::allocation", G_CALLBACK (update_clip), NULL);
                /* An app the student opened from the dock gets the keyboard
                 * (focus-stealing prevention would leave it on the last one). */
                if (r->role == ROLE_APP && meta_window_get_transient_for (window) == NULL)
                        g_idle_add_full (G_PRIORITY_DEFAULT, focus_new, g_object_ref (window), g_object_unref);
        }
        update_clip (CLUTTER_ACTOR (actor));
        queue_report ();
        return TRUE;
}

/* ---- K5: switching and keybindings -------------------------------------- */

static gint by_sequence (gconstpointer a, gconstpointer b)
{
        guint first = meta_window_get_stable_sequence (*(MetaWindow **) a);
        guint second = meta_window_get_stable_sequence (*(MetaWindow **) b);

        return first < second ? -1 : first > second;
}

static gboolean is_app_window (MetaWindow *window)
{
        Record *r = record (window);

        return r != NULL && r->role == ROLE_APP && !meta_window_is_hidden (window);
}

static void activate (MetaWindow *window)
{
        if (window != NULL)
                meta_window_activate (window, meta_display_get_current_time_roundtrip (T.display));
}

static gboolean focus_new (gpointer window)
{
        if (is_app_window (window))
                activate (window);
        return G_SOURCE_REMOVE;
}

/* Alt+Tab family: the next admitted app window in a stable order (there is
 * no switcher popup). Ctrl+Alt+Tab (panels) focuses the dock. */
static void on_switch (MetaDisplay *display, MetaWindow *window, const ClutterEvent *event,
                       MetaKeyBinding *binding, gpointer panels)
{
        g_autoptr (GList) tabs = meta_display_get_tab_list (display, META_TAB_LIST_NORMAL, NULL);
        g_autoptr (GPtrArray) cycle = g_ptr_array_new ();
        gboolean reversed = meta_key_binding_is_reversed (binding);
        guint at = 0;

        if (panels != NULL) {
                activate (T.dock);
                return;
        }
        for (GList *l = tabs; l; l = l->next)
                if (is_app_window (l->data))
                        g_ptr_array_add (cycle, l->data);
        if (cycle->len == 0)
                return;
        g_ptr_array_sort (cycle, by_sequence);
        if (!g_ptr_array_find (cycle, meta_display_get_focus_window (display), &at))
                at = reversed ? 0 : cycle->len - 1;
        activate (cycle->pdata[(at + (reversed ? cycle->len - 1 : 1)) % cycle->len]);
}

static void on_close (MetaDisplay *display, MetaWindow *window, const ClutterEvent *event,
                      MetaKeyBinding *binding, gpointer data)
{
        if (window != NULL && window != T.dock)
                meta_window_delete (window, meta_display_get_current_time_roundtrip (display));
}

/* Deny by default (plugin keybinding_filter): only window switching, Alt+F4
 * (never the dock) and Kiosk's own grabbed accelerators run. Move, resize,
 * fullscreen, maximize, workspace, monitor, run dialog and VT bindings do not. */
gboolean tiaris_exam_kiosk_filter_keybinding (MetaKeyBinding *binding)
{
        static const char * const allowed[] = {
                "switch-applications", "switch-windows", "switch-group", "switch-panels",
                "cycle-windows", "cycle-group", "cycle-panels", "close", "external-grab-", NULL
        };

        for (guint i = 0; allowed[i] != NULL; i++)
                if (g_str_has_prefix (meta_key_binding_get_name (binding), allowed[i]))
                        return FALSE;
        return TRUE;
}

/* Every client shortcut inhibitor (zwp_keyboard_shortcuts_inhibitor_v1: a
 * Keyboard Lock page, GTK 4) is denied. Mutter's fallback allows it, and an
 * active one masks every binding above and Kiosk's grabs (the a11y keys);
 * only restore-shortcuts escapes it, and the filter refuses that. */
typedef struct { GObject parent; } DenyDialog;
typedef GObjectClass DenyDialogClass;
static void deny_show (MetaInhibitShortcutsDialog *dialog)
{
        meta_inhibit_shortcuts_dialog_response (dialog, META_INHIBIT_SHORTCUTS_DIALOG_RESPONSE_DENY);
}
static void deny_hide (MetaInhibitShortcutsDialog *dialog) { }
static void deny_iface_init (MetaInhibitShortcutsDialogInterface *iface)
{
        iface->show = deny_show;
        iface->hide = deny_hide;
}
G_DEFINE_TYPE_WITH_CODE (DenyDialog, deny_dialog, G_TYPE_OBJECT,
                         G_IMPLEMENT_INTERFACE (META_TYPE_INHIBIT_SHORTCUTS_DIALOG, deny_iface_init))
static void deny_dialog_class_init (DenyDialogClass *klass) { }
static void deny_dialog_init (DenyDialog *self) { }
MetaInhibitShortcutsDialog *tiaris_exam_kiosk_inhibit_shortcuts_dialog (MetaPlugin *plugin, MetaWindow *window)
{
        return g_object_new (deny_dialog_get_type (), NULL);
}

/* ---- K7: accessibility -------------------------------------------------- */

static void toggle (GSettings *settings, const char *key)
{
        g_settings_set_boolean (settings, key, !g_settings_get_boolean (settings, key));
}

/* Super+Alt+S screen reader, +8 magnifier, +H high contrast, +T text size
 * (normal 1.0, large 1.25, larger 1.5, then normal again; the dock's
 * Large text and Larger text show the same steps). */
static void on_accelerator (MetaDisplay *display, guint action, ClutterInputDevice *device, guint timestamp)
{
        if (action == 0) {
                return;
        } else if (action == T.accelerators[0]) {
                toggle (T.applications, "screen-reader-enabled");
        } else if (action == T.accelerators[1]) {
                toggle (T.applications, "screen-magnifier-enabled");
        } else if (action == T.accelerators[2]) {
                toggle (T.a11y_interface, "high-contrast");
                /* GTK 3 applications follow the theme name, not the a11y key. */
                if (g_settings_get_boolean (T.a11y_interface, "high-contrast"))
                        g_settings_set_string (T.interface, "gtk-theme", "HighContrast");
                else
                        g_settings_reset (T.interface, "gtk-theme");
        } else if (action == T.accelerators[3]) {
                double factor = g_settings_get_double (T.interface, "text-scaling-factor");

                if (factor < 1.2)
                        g_settings_set_double (T.interface, "text-scaling-factor", 1.25);
                else if (factor < 1.4)
                        g_settings_set_double (T.interface, "text-scaling-factor", 1.5);
                else
                        g_settings_reset (T.interface, "text-scaling-factor");
        }
}

/* Re-check identity on focus, and put the focused app on top (no app is
 * "above", see keep_normal, so a raise always shows it). Kiosk's
 * magnifier follows the pointer, so with the magnifier on, the pointer moves
 * to the centre of the newly focused window unless a click or touch focused
 * it (plan 8 O2: the magnifier follows the focused window). */
static void on_focus (MetaDisplay *display)
{
        MetaWindow *window = meta_display_get_focus_window (display);
        Record *r = record (window);
        const ClutterEvent *event = clutter_get_current_event ();
        MtkRectangle frame;

        queue_report ();
        if (window == NULL || r == NULL || r->role == ROLE_WINDOWLESS)
                return;
        if (!still_admitted (window, r)) {
                refuse (window, r, TRUE);
                return;
        }
        if (r->role == ROLE_APP)
                meta_window_raise (window);
        if (!g_settings_get_boolean (T.applications, "screen-magnifier-enabled") ||
            (event && (clutter_event_type (event) == CLUTTER_BUTTON_PRESS ||
                       clutter_event_type (event) == CLUTTER_TOUCH_BEGIN)))
                return;
        meta_window_get_frame_rect (window, &frame);
        clutter_seat_warp_pointer (clutter_backend_get_default_seat (clutter_context_get_backend (clutter_actor_get_context (
                                   meta_backend_get_stage (meta_context_get_backend (meta_display_get_context (display)))))),
                                   frame.x + frame.width / 2, frame.y + frame.height / 2);
}

/* ---- K1: broker channel (plan 2.5) -------------------------------------- */

/* u32 little-endian length, then UTF-8 JSON. A short write would corrupt the
 * framing, so it reconnects instead. */
static void broker_send (const char *text)
{
        guint32 length = strlen (text), header = GUINT32_TO_LE (length);
        g_autofree guint8 *frame = g_malloc (length + 4);

        memcpy (frame, &header, 4);
        memcpy (frame + 4, text, length);
        if (T.fd >= 0 && length <= FRAME_MAX &&
            send (T.fd, frame, length + 4, MSG_NOSIGNAL | MSG_DONTWAIT) != (ssize_t) length + 4)
                broker_close ();
}

/* App ids are restricted to ID_CHARS by parse_rule, so no JSON escaping. */
static gboolean send_windows (gpointer unused)
{
        g_autoptr (GString) text = g_string_new (NULL);
        g_autoptr (GList) windows = meta_display_list_all_windows (T.display);
        Record *focused = record (meta_display_get_focus_window (T.display));
        GObject *dock = T.dock ? meta_window_get_compositor_private (T.dock) : NULL;
        const char *separator = "";

        T.report = 0;
        if (T.fd < 0 || T.rules == NULL)
                return G_SOURCE_REMOVE;
        g_string_printf (text, "{\"type\":\"windows\",\"generation\":%" G_GUINT64_FORMAT ",\"dock_mapped\":%s,"
                         "\"focused\":%s%s%s,\"admitted\":[", T.generation,
                         dock && clutter_actor_is_mapped (CLUTTER_ACTOR (dock)) ? "true" : "false",
                         focused && focused->role == ROLE_APP ? "\"" : "",
                         focused && focused->role == ROLE_APP ? focused->app_id : "null",
                         focused && focused->role == ROLE_APP ? "\"" : "");
        for (GList *l = windows; l; l = l->next) {
                Record *r = record (l->data);
                GObject *actor = meta_window_get_compositor_private (l->data);

                if (r == NULL || r->role != ROLE_APP)
                        continue;
                g_string_append_printf (text, "%s{\"app_id\":\"%s\",\"pid\":%d,\"mapped\":%s}", separator,
                                        r->app_id, meta_window_get_pid (l->data),
                                        actor && clutter_actor_is_mapped (CLUTTER_ACTOR (actor)) ? "true" : "false");
                separator = ",";
        }
        g_string_append_printf (text, "],\"refused\":%" G_GUINT64_FORMAT "}", T.refused);
        broker_send (text->str);
        return G_SOURCE_REMOVE;
}

/* On change, at most every 250 ms. */
static void queue_report (void)
{
        if (T.report == 0)
                T.report = g_timeout_add (250, send_windows, NULL);
}

static JsonNode *member (JsonObject *object, const char *name, JsonNodeType type)
{
        JsonNode *node = object ? json_object_get_member (object, name) : NULL;

        return node != NULL && JSON_NODE_TYPE (node) == type ? node : NULL;
}

static const char *string_member (JsonObject *object, const char *name)
{
        JsonNode *node = member (object, name, JSON_NODE_VALUE);

        return node && json_node_get_value_type (node) == G_TYPE_STRING ? json_node_get_string (node) : NULL;
}

static gint64 int_member (JsonObject *object, const char *name)
{
        JsonNode *node = member (object, name, JSON_NODE_VALUE);

        return node && json_node_get_value_type (node) == G_TYPE_INT64 ? json_node_get_int (node) : -1;
}

static JsonArray *array_member (JsonObject *object, const char *name)
{
        JsonNode *node = member (object, name, JSON_NODE_ARRAY);

        return node ? json_node_get_array (node) : NULL;
}

static Rule *parse_rule (JsonNode *node, Role role, const char *app_id)
{
        JsonObject *object = node && JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
        const char *cgroup = string_member (object, "cgroup");
        JsonArray *list = array_member (object, "executables");
        guint count = list ? json_array_get_length (list) : 0;
        const char *closure = string_member (object, "closure");
        g_autoptr (GStrvBuilder) paths = g_strv_builder_new ();
        g_auto (GStrv) store = NULL;
        g_autofree char *text = NULL;
        Rule *rule;

        if (role == ROLE_APP)
                app_id = string_member (object, "app_id");
        if (cgroup == NULL || !g_str_has_prefix (cgroup, "0::/") || strchr (cgroup, '\n') || app_id == NULL ||
            *app_id == '\0' || strlen (app_id) > 64 || strspn (app_id, ID_CHARS) != strlen (app_id) ||
            (role != ROLE_WINDOWLESS && (count == 0 || count > 64)))
                return NULL;
        for (guint i = 0; i < count; i++) {
                JsonNode *path = json_array_get_element (list, i);

                if (json_node_get_value_type (path) != G_TYPE_STRING ||
                    !g_str_has_prefix (json_node_get_string (path), "/nix/store/"))
                        return NULL;
                g_strv_builder_add (paths, json_node_get_string (path));
        }
        /* An installed app's closure file: one store path per line. */
        if (closure && (!g_str_has_prefix (closure, "/nix/store/") || !g_file_get_contents (closure, &text, NULL, NULL)))
                return NULL;
        store = closure ? g_strsplit (g_strchomp (text), "\n", 20001) : NULL;
        for (guint i = 0; store && store[i]; i++)
                if (i == 20000 || !g_str_has_prefix (store[i], "/nix/store/") || strchr (store[i] + 11, '/'))
                        return NULL;
        rule = g_new0 (Rule, 1);
        *rule = (Rule) { role, g_strdup (app_id), g_strdup (cgroup), g_strv_builder_end (paths), g_steal_pointer (&store) };
        return rule;
}

/* A valid policy replaces the last one, is acked, and every window is
 * evaluated again; an invalid one closes the connection and keeps the last. */
static gboolean apply_policy (JsonObject *policy)
{
        g_autoptr (GPtrArray) rules = g_ptr_array_new_with_free_func ((GDestroyNotify) rule_free);
        g_autoptr (GList) windows = NULL;
        g_autofree char *ack = NULL;
        JsonNode *dock = member (policy, "dock", JSON_NODE_OBJECT);
        JsonArray *apps = array_member (policy, "apps"), *windowless = array_member (policy, "windowless");
        gint64 generation = int_member (policy, "generation");
        gint64 height = dock ? int_member (json_node_get_object (dock), "height") : -1;

        if (generation < 0 || height < 1 || height > 16384 || apps == NULL || windowless == NULL ||
            json_array_get_length (apps) > 64 || json_array_get_length (windowless) > 64)
                return FALSE;
        g_ptr_array_add (rules, parse_rule (dock, ROLE_DOCK, "dock"));
        for (guint i = 0; i < json_array_get_length (apps); i++)
                g_ptr_array_add (rules, parse_rule (json_array_get_element (apps, i), ROLE_APP, NULL));
        for (guint i = 0; i < json_array_get_length (windowless); i++)
                g_ptr_array_add (rules, parse_rule (json_array_get_element (windowless, i), ROLE_WINDOWLESS, "-"));
        for (guint i = 0; i < rules->len; i++) {
                if (rules->pdata[i] == NULL)
                        return FALSE;
                for (guint j = 0; j < i; j++)
                        if (!g_strcmp0 (((Rule *) rules->pdata[i])->cgroup, ((Rule *) rules->pdata[j])->cgroup))
                                return FALSE;
        }
        g_clear_pointer (&T.rules, g_ptr_array_unref);
        T.rules = g_steal_pointer (&rules);
        T.generation = generation;
        T.dock_height = height;
        ack = g_strdup_printf ("{\"type\":\"ack\",\"generation\":%" G_GINT64_FORMAT "}", generation);
        broker_send (ack);
        queue_update_dock ();
        windows = meta_display_list_all_windows (T.display);
        for (GList *l = windows; l; l = l->next)
                if (record (l->data) != NULL)
                        evaluate (l->data, record (l->data));
        queue_report ();
        return TRUE;
}

/* `activate`: the most recently used admitted window of that app. */
static void activate_app (const char *app_id)
{
        g_autoptr (GList) tabs = meta_display_get_tab_list (T.display, META_TAB_LIST_NORMAL, NULL);

        for (GList *l = tabs; l; l = l->next) {
                if (is_app_window (l->data) && !g_strcmp0 (record (l->data)->app_id, app_id)) {
                        activate (l->data);
                        return;
                }
        }
}

static gboolean handle_message (const guint8 *data, guint32 size)
{
        g_autoptr (JsonParser) parser = json_parser_new ();
        JsonObject *object;
        const char *type;

        if (!g_utf8_validate ((const char *) data, size, NULL) ||
            !json_parser_load_from_data (parser, (const char *) data, size, NULL) ||
            !JSON_NODE_HOLDS_OBJECT (json_parser_get_root (parser)))
                return FALSE;
        object = json_node_get_object (json_parser_get_root (parser));
        type = string_member (object, "type");
        if (g_strcmp0 (type, "policy") == 0)
                return apply_policy (object);
        if (g_strcmp0 (type, "activate") == 0 && T.rules != NULL)
                activate_app (string_member (object, "app_id"));
        return type != NULL;
}

static gboolean broker_read (int fd, GIOCondition condition, gpointer unused)
{
        guint8 buffer[16384];
        ssize_t length = recv (fd, buffer, sizeof buffer, MSG_DONTWAIT);
        guint32 size;

        if (length < 0 && (errno == EAGAIN || errno == EINTR))
                return G_SOURCE_CONTINUE;
        if (length <= 0)
                goto fail;
        if (T.input->len == 0)
                T.partial_since = g_get_monotonic_time ();
        g_byte_array_append (T.input, buffer, length);
        while (T.input->len >= 4) {
                memcpy (&size, T.input->data, 4);
                size = GUINT32_FROM_LE (size);
                if (size > FRAME_MAX)
                        goto fail;
                if (T.input->len < size + 4)
                        break;
                if (!handle_message (T.input->data + 4, size))
                        goto fail;
                if (T.fd < 0) /* a send failed meanwhile and closed the channel */
                        return G_SOURCE_REMOVE;
                g_byte_array_remove_range (T.input, 0, size + 4);
                T.partial_since = g_get_monotonic_time ();
        }
        return G_SOURCE_CONTINUE;
fail:
        T.fd_watch = 0;
        broker_close ();
        return G_SOURCE_REMOVE;
}

static void broker_close (void)
{
        g_clear_handle_id (&T.fd_watch, g_source_remove);
        if (T.fd >= 0)
                close (T.fd);
        T.fd = -1;
        g_byte_array_set_size (T.input, 0);
}

/* Only a root peer speaks for the broker. Non-blocking, so a full backlog
 * never stalls the compositor. */
static void broker_connect (void)
{
        struct sockaddr_un address = { .sun_family = AF_UNIX, .sun_path = BROKER_SOCKET };
        struct ucred peer;
        socklen_t size = sizeof peer;
        int fd = socket (AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);

        if (fd < 0)
                return;
        if (connect (fd, (struct sockaddr *) &address, sizeof address) != 0 ||
            getsockopt (fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) != 0 || peer.uid != 0) {
                close (fd);
                return;
        }
        T.fd = fd;
        T.fd_watch = g_unix_fd_add (fd, G_IO_IN | G_IO_HUP | G_IO_ERR, broker_read, NULL);
        broker_send ("{\"type\":\"hello\",\"schema\":\"tiaris.exam.compositor.v1\"}");
        if (T.rules != NULL)
                queue_report ();
}

/* Every second: reconnect, drop a frame that never completes (5 s), and send
 * a heartbeat `windows` every 2 s (the broker reports compositor_unverified
 * 10 s after the last one and closes a silent connection). */
static gboolean broker_tick (gpointer unused)
{
        if (T.fd < 0)
                broker_connect ();
        else if (T.input->len > 0 && g_get_monotonic_time () - T.partial_since > 5 * G_USEC_PER_SEC)
                broker_close ();
        else if (++T.ticks % 2 == 0)
                queue_report ();
        return G_SOURCE_CONTINUE;
}

/* Called from kiosk_compositor_start. */
void tiaris_exam_kiosk_start (MetaDisplay *display)
{
        static const char * const accelerators[] = { "<Super><Alt>s", "<Super><Alt>8", "<Super><Alt>h",
                                                     "<Super><Alt>t" };
        static const char * const switches[] = {
                "switch-applications", "switch-applications-backward", "switch-windows",
                "switch-windows-backward", "switch-group", "switch-group-backward", "cycle-windows",
                "cycle-windows-backward", "cycle-group", "cycle-group-backward", "switch-panels",
                "switch-panels-backward", "cycle-panels", "cycle-panels-backward"
        };
        MetaBackend *backend = meta_context_get_backend (meta_display_get_context (display));

        T.display = display;
        T.input = g_byte_array_new ();
        T.constraint = g_object_new (TIARIS_TYPE_CONSTRAINT, NULL);
        T.applications = g_settings_new ("org.gnome.desktop.a11y.applications");
        T.a11y_interface = g_settings_new ("org.gnome.desktop.a11y.interface");
        T.interface = g_settings_new ("org.gnome.desktop.interface");
        g_signal_connect (display, "window-created", G_CALLBACK (on_window_created), NULL);
        g_signal_connect (display, "notify::focus-window", G_CALLBACK (on_focus), NULL);
        g_signal_connect (display, "accelerator-activated", G_CALLBACK (on_accelerator), NULL);
        g_signal_connect_swapped (meta_backend_get_monitor_manager (backend), "monitors-changed",
                                  G_CALLBACK (queue_update_dock), NULL);
        g_signal_connect_swapped (meta_display_get_workspace_manager (display), "workspace-added",
                                  G_CALLBACK (queue_update_dock), NULL);
        for (guint i = 0; i < G_N_ELEMENTS (switches); i++)
                meta_keybindings_set_custom_handler (switches[i], on_switch,
                                                     strstr (switches[i], "panels") ? display : NULL, NULL);
        meta_keybindings_set_custom_handler ("close", on_close, NULL, NULL);
        for (guint i = 0; i < G_N_ELEMENTS (accelerators); i++)
                T.accelerators[i] = meta_display_grab_accelerator (display, accelerators[i], META_KEY_BINDING_NONE);
        g_timeout_add_seconds (1, broker_tick, NULL);
        broker_connect ();
}
