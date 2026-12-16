#!/usr/bin/env python3
"""Wire tiaris-exam-kiosk.c into GNOME Kiosk 50.1 or 51.0 (run in the unpacked source).

Every anchor must occur exactly once; any upstream change stops the build
instead of silently dropping a security hook (as classroom-desktop/patch-mutter.py).
An edit with a pair of anchors takes whichever one the release has (50.1, 51.0).
"""
from pathlib import Path
import sys

HOOKS = '''
void tiaris_exam_kiosk_start (MetaDisplay *display);
gboolean tiaris_exam_kiosk_map (MetaWindowActor *actor);
gboolean tiaris_exam_kiosk_filter_keybinding (MetaKeyBinding *binding);
MetaInhibitShortcutsDialog *tiaris_exam_kiosk_inhibit_shortcuts_dialog (MetaPlugin *plugin, MetaWindow *window);
'''

# Kiosk 51.0 starts its D-Bus services without an error argument and adds three.
SERVICES_51 = ''.join(f'        self->{field} = kiosk_{name}_new (self);\n        kiosk_{name}_start (self->{field});\n'
                      for field, name in (('introspect_service', 'shell_introspect_service'),
                                          ('screenshot_service', 'shell_screenshot_service'), ('shell_service', 'shell_service'),
                                          ('brightness', 'brightness'), ('session_presence', 'session_presence'),
                                          ('screensaver_service', 'screensaver_service')))

# (file, anchor or (50.1 anchor, 51.0 anchor), replacement). K6 drops Kiosk's D-Bus services, automount and
# the display-manager registration; the hooks are K1-K5 and K7.
EDITS = [
    ('compositor/kiosk-compositor.c', '#include "main.h"\n', '#include "main.h"\n' + HOOKS),
    ('compositor/kiosk-compositor.c', '        register_with_display_manager (self);\n',
     '        (void) register_with_display_manager; /* Tiaris exam: not a display-manager session */\n'),
    ('compositor/kiosk-compositor.c', ('        kiosk_service_start (self->service, &error);\n',
                                       '        kiosk_service_start (self->service);\n'), ''),
    ('compositor/kiosk-compositor.c', '        neuter_builtin_keybindings (self);\n',
     '        neuter_builtin_keybindings (self);\n        tiaris_exam_kiosk_start (display);\n'),
    ('compositor/kiosk-compositor.c',
     '        self->automount_manager = kiosk_automount_manager_new (self);\n', ''),
    ('compositor/kiosk-compositor.c',
     ('        self->introspect_service = kiosk_shell_introspect_service_new (self);\n'
      '        kiosk_shell_introspect_service_start (self->introspect_service, &error);\n'
      '        self->screenshot_service = kiosk_shell_screenshot_service_new (self);\n'
      '        kiosk_shell_screenshot_service_start (self->screenshot_service, &error);\n'
      '        self->shell_service = kiosk_shell_service_new (self);\n'
      '        kiosk_shell_service_start (self->shell_service, &error);\n', SERVICES_51), ''),
    ('compositor/kiosk-compositor.c',
     '        window = meta_window_actor_get_meta_window (actor);\n\n'
     '        kiosk_window_config_apply_initial_config',
     '        window = meta_window_actor_get_meta_window (actor);\n\n'
     '        if (!tiaris_exam_kiosk_map (actor))\n                return;\n\n'
     '        kiosk_window_config_apply_initial_config'),
    ('compositor/kiosk-compositor.c',
     '                                    MetaKeyBinding *binding)\n{\n        return FALSE;\n}\n',
     '                                    MetaKeyBinding *binding)\n{\n'
     '        return tiaris_exam_kiosk_filter_keybinding (binding);\n}\n'),
    # K5: client shortcut inhibitors are denied (Mutter's fallback allows them).
    ('compositor/kiosk-compositor.c',
     '        plugin_class->create_close_dialog = kiosk_compositor_create_close_dialog;\n',
     '        plugin_class->create_close_dialog = kiosk_compositor_create_close_dialog;\n'
     '        plugin_class->create_inhibit_shortcuts_dialog = tiaris_exam_kiosk_inhibit_shortcuts_dialog;\n'),
    # K4: the client's own fullscreen request, never Kiosk's default one, and no
    # window-config.ini (it matches windows by client-chosen title, class or tag).
    ('compositor/kiosk-window-config.c',
     '        fullscreen = kiosk_window_config_wants_window_fullscreen (self, window);\n',
     '        fullscreen = meta_window_config_get_is_fullscreen (window_config) ||\n'
     '                     (FALSE && kiosk_window_config_wants_window_fullscreen (self, window));\n'),
    ('compositor/kiosk-window-config.c', '        /* Try user config first */\n',
     '        return FALSE; /* Tiaris exam: window-config.ini is never read */\n'),
    ('meson.build', "        'compositor/main.c',\n",
     "        'compositor/main.c',\n        'compositor/tiaris-exam-kiosk.c',\n"),
    ('meson.build', 'compositor_dependencies += systemd_dependency\n',
     "compositor_dependencies += systemd_dependency\ncompositor_dependencies += dependency('json-glib-1.0')\n"),
]


def main():
    applied = 0
    for name, anchors, replacement in EDITS:
        path = Path(name)
        text = path.read_text()
        options = (anchors,) if isinstance(anchors, str) else anchors
        present = [option for option in options if option in text]
        anchor = present[0] if len(present) == 1 else options[0]
        if text.count(anchor) != 1:
            raise SystemExit(f'Tiaris exam Kiosk anchor changed in {name}: {anchor.strip()[:60]!r} '
                             f'occurs {text.count(anchor)} times')
        path.write_text(text.replace(anchor, replacement))
        applied += 1
    if applied != len(EDITS) or not Path('compositor/tiaris-exam-kiosk.c').is_file():
        raise SystemExit('Tiaris exam Kiosk patch incomplete')
    print(f'tiaris-exam-kiosk: {applied} of {len(EDITS)} anchors applied', file=sys.stderr)


if __name__ == '__main__':
    main()
