#!/usr/bin/env python3
"""Wire the Tiaris Classroom gate into Mutter 50.2 (run in the unpacked source).

Every anchor must occur exactly once; any upstream change stops the build
instead of silently dropping a security hook. Verified against the pinned
Mutter 50.2 (nixpkgs 74cc63f702f7d60a557e152a57b40fb1fd0f72ac):

- src/core/events.c   meta_display_handle_event(): input filter before captured
                      input; all keybindings off while the gate is active.
- src/core/window.c   meta_window_recalc_features() (skip-taskbar/skip-pager),
                      meta_window_should_be_showing_on_workspace() (hidden
                      actor, no default focus), meta_window_focus(),
                      meta_window_unminimize().
- src/core/delete.c   meta_window_delete(), meta_window_kill() (Force Quit).
- src/meson.build     json-glib for the broker protocol.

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
