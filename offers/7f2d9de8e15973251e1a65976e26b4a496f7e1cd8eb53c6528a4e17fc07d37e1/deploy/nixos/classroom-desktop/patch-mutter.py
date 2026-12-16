#!/usr/bin/env python3
"""Wire the Tiaris Classroom gate into Mutter 50.2 or 51.1 (run in the unpacked source).

Every anchor must occur exactly once; any upstream change stops the build
instead of silently dropping a security hook. Verified against the pinned
Mutter 50.2 (nixpkgs 74cc63f702f7d60a557e152a57b40fb1fd0f72ac) and 51.1 (NixOS 26.11,
ddb397fda8b255035d717e1d2b9170f57a8edfc7):

- src/core/events.c   meta_display_handle_event(): input filter before captured
                      input; all keybindings off while the gate is active.
- src/core/window.c   meta_window_recalc_features() (skip-taskbar/skip-pager),
                      meta_window_should_be_showing_on_workspace() (hidden
                      actor, no default focus), meta_window_focus(),
                      meta_window_unminimize().
- src/core/delete.c   meta_window_delete(), meta_window_kill() (Force Quit).
- src/meson.build     json-glib for the broker protocol.
- src/core/meta-context-main.c  the window-session manager is never NULL (below).

The filter itself is src/core/tiaris-classroom-input-filter.h (copied from
mutter-input-filter.h by overlay.nix before this script runs).
"""
from pathlib import Path
import sys

FILTER = Path('src/core/tiaris-classroom-input-filter.h')

# Declared once per translation unit (Mutter builds with -Werror=redundant-decls);
# defined in the filter header, which only events.c includes.
PROTOTYPES = (
    '\n/* Tiaris Classroom window policy (tiaris-classroom-input-filter.h). */\n'
    'G_GNUC_INTERNAL gboolean tiaris_classroom_window_presentable (MetaWindow *window);\n'
    'G_GNUC_INTERNAL gboolean tiaris_classroom_kill_refused (MetaWindow *window);\n'
)

HIDDEN = '  if (!tiaris_classroom_window_presentable (window))\n    return{value};\n'

# Mutter keeps window-session data (xdg_session_manager_v1, which Qt 6 apps
# such as Krita use from Mutter 51 on) in g_get_user_data_dir ()/<nick>. The
# Classroom session's XDG_DATA_HOME is a read-only store path, and must stay
# so: it holds the Shell's extensions and the only applications directory.
# Upstream then leaves the manager NULL, and the first get_session or
# restore_toplevel dereferenced it (meta-session-manager.c:301): any Qt 6 app
# crashed the Shell and ended the student's session. A request before
# notify_ready did the same in every session. Instead the manager is created
# on first use, and when its file cannot be opened it lives in an anonymous
# memory file without a name: windows restore within this Shell, and
# meta_session_data_save refuses to write ("Context does not have a name").
SESSION_MANAGER = (
    'static MetaSessionManager *\n'
    'tiaris_session_manager (MetaContext *context)\n'
    '{\n'
    '  MetaContextMain *context_main = META_CONTEXT_MAIN (context);\n'
    '  g_autoptr (GError) error = NULL;\n'
    '  int fd;\n'
    '\n'
    '  if (context_main->session_manager)\n'
    '    return context_main->session_manager;\n'
    '\n'
    '  context_main->session_manager =\n'
    '    meta_session_manager_new (meta_context_get_nick (context), &error);\n'
    '  if (context_main->session_manager)\n'
    '    return context_main->session_manager;\n'
    '\n'
    '  g_message ("Window session data stays in memory: %s", error->message);\n'
    '  g_clear_error (&error);\n'
    '  fd = memfd_create ("mutter-session", MFD_CLOEXEC);\n'
    '  if (fd < 0)\n'
    '    g_error ("Could not create in-memory session data: %s", g_strerror (errno));\n'
    '  context_main->session_manager = meta_session_manager_new_for_fd (NULL, fd, &error);\n'
    '  if (!context_main->session_manager)\n'
    '    g_error ("Could not create in-memory session manager: %s", error->message);\n'
    '  return context_main->session_manager;\n'
    '}\n'
    '\n'
    'static void\n'
    'meta_context_main_notify_ready (MetaContext *context)\n'
    '{\n'
    '  tiaris_session_manager (context);\n'
    '}\n'
    '\n'
    'static MetaSessionManager *\n'
    'meta_context_main_get_session_manager (MetaContext *context)\n'
    '{\n'
    '  return tiaris_session_manager (context);\n'
    '}\n'
)

# (file, anchor, replacement)
EDITS = [
    # Input admission before Shell captured events, gestures and clients.
    ('src/core/events.c', 'static gboolean\nmeta_display_handle_event',
     '#include "tiaris-classroom-input-filter.h"\n\nstatic gboolean\nmeta_display_handle_event'),
    ('src/core/events.c', '  if (meta_display_process_captured_input (display, event))',
     '  if (tiaris_classroom_filter (display, event, event_actor))\n'
     '    return CLUTTER_EVENT_STOP;\n\n'
     '  if (meta_display_process_captured_input (display, event))'),
    # Every Mutter keybinding (overlay key, Alt+F2, screenshots, media keys,
    # accelerators) stays off while active; the filter handles Alt+Tab itself.
    ('src/core/events.c', '      meta_keybindings_process_event (display, window, event))',
     '      !tiaris_classroom_active () &&\n      meta_keybindings_process_event (display, window, event))'),
    ('src/core/events.c', 'meta_display_init_events (MetaDisplay *display)\n{',
     'meta_display_init_events (MetaDisplay *display)\n{\n  tiaris_classroom_start (display);'),
    ('src/core/events.c', 'meta_display_free_events (MetaDisplay *display)\n{',
     'meta_display_free_events (MetaDisplay *display)\n{\n  tiaris_classroom_stop ();'),
    ('src/meson.build', 'mutter_pkg_private_deps = [',
     "mutter_pkg_private_deps = [\n  dependency('json-glib-1.0'),"),
    # Non-presentable windows: skip-taskbar (ShellWindowTracker, Dash to Dock
    # running icons, Alt-Tab and the overview drop them), hidden actor, no
    # default focus, no focus, no unminimize. The forced skip comes after the
    # has_minimize_func decision so Tiaris can still minimize the window.
    ('src/core/window.c', '#include "core/window-private.h"\n',
     '#include "core/window-private.h"\n' + PROTOTYPES),
    ('src/core/window.c',
     '  if (old_skip_taskbar != window->skip_taskbar)\n'
     '    g_object_notify_by_pspec (G_OBJECT (window), obj_props[PROP_SKIP_TASKBAR]);\n',
     '  if (!tiaris_classroom_window_presentable (window))\n'
     '    {\n'
     '      window->skip_taskbar = TRUE;\n'
     '      window->skip_pager = TRUE;\n'
     '    }\n\n'
     '  if (old_skip_taskbar != window->skip_taskbar)\n'
     '    g_object_notify_by_pspec (G_OBJECT (window), obj_props[PROP_SKIP_TASKBAR]);\n'),
    ('src/core/window.c',
     'meta_window_should_be_showing_on_workspace (MetaWindow    *window,\n'
     '                                            MetaWorkspace *workspace)\n'
     '{\n'
     '  if (!meta_window_is_showable (window))\n'
     '    return FALSE;\n',
     'meta_window_should_be_showing_on_workspace (MetaWindow    *window,\n'
     '                                            MetaWorkspace *workspace)\n'
     '{\n' + HIDDEN.format(value=' FALSE') +
     '  if (!meta_window_is_showable (window))\n'
     '    return FALSE;\n'),
    ('src/core/window.c',
     '  /* This is a oneshot flag */\n'
     '  window->restore_focus_on_map = FALSE;\n',
     '  /* This is a oneshot flag */\n'
     '  window->restore_focus_on_map = FALSE;\n\n' + HIDDEN.format(value='')),
    ('src/core/window.c',
     'meta_window_unminimize (MetaWindow  *window)\n'
     '{\n'
     '  g_return_if_fail (!window->override_redirect);\n',
     'meta_window_unminimize (MetaWindow  *window)\n'
     '{\n'
     '  g_return_if_fail (!window->override_redirect);\n\n' + HIDDEN.format(value='')),
    # Close and kill of suspended or disallowed windows; Force Quit never.
    ('src/core/delete.c', '#include "core/window-private.h"\n',
     '#include "core/window-private.h"\n' + PROTOTYPES),
    ('src/core/delete.c',
     'meta_window_delete (MetaWindow  *window,\n'
     '                    guint32      timestamp)\n'
     '{\n'
     '  g_return_if_fail (!window->unmanaging);\n',
     'meta_window_delete (MetaWindow  *window,\n'
     '                    guint32      timestamp)\n'
     '{\n'
     '  g_return_if_fail (!window->unmanaging);\n\n' + HIDDEN.format(value='')),
    ('src/core/delete.c',
     'meta_window_kill (MetaWindow *window)\n'
     '{\n'
     '  pid_t pid = meta_window_get_pid (window);\n',
     'meta_window_kill (MetaWindow *window)\n'
     '{\n'
     '  pid_t pid;\n\n'
     '  if (tiaris_classroom_kill_refused (window))\n'
     '    return;\n\n'
     '  pid = meta_window_get_pid (window);\n'),
    # Window sessions: never a NULL session manager (SESSION_MANAGER above).
    ('src/core/meta-context-main.c', '#include "core/meta-session-manager.h"\n',
     '#include "core/meta-session-manager.h"\n\n#include <errno.h>\n#include <sys/mman.h>\n'),
    ('src/core/meta-context-main.c',
     'static void\n'
     'meta_context_main_notify_ready (MetaContext *context)\n'
     '{\n'
     '  MetaContextMain *context_main = META_CONTEXT_MAIN (context);\n'
     '  g_autoptr (GError) error = NULL;\n'
     '\n'
     '  context_main->session_manager =\n'
     '    meta_session_manager_new (meta_context_get_nick (context), &error);\n'
     '\n'
     '  if (!context_main->session_manager)\n'
     '    g_critical ("Could not create session manager: %s", error->message);\n'
     '}\n'
     '\n'
     'static MetaSessionManager *\n'
     'meta_context_main_get_session_manager (MetaContext *context)\n'
     '{\n'
     '  MetaContextMain *context_main = META_CONTEXT_MAIN (context);\n'
     '\n'
     '  return context_main->session_manager;\n'
     '}\n',
     SESSION_MANAGER),
]


def apply(root=Path('.')):
    root = Path(root)
    if not (root / FILTER).is_file():
        raise SystemExit(f'Classroom Mutter filter header missing: {FILTER}')
    texts = {}
    for name, anchor, replacement in EDITS:
        if name not in texts:
            texts[name] = (root / name).read_text()
        count = texts[name].count(anchor)
        if count != 1:
            raise SystemExit(f'Classroom Mutter anchor changed in {name}: '
                             f'{anchor.strip()[:72]!r} occurs {count} times')
        texts[name] = texts[name].replace(anchor, replacement)
    # Write only after every anchor matched, so a refused tree stays pristine.
    for name, text in texts.items():
        (root / name).write_text(text)
    return len(EDITS)


def main():
    applied = apply()
    print(f'tiaris-classroom: {applied} of {len(EDITS)} Mutter anchors applied', file=sys.stderr)


if __name__ == '__main__':
    main()
