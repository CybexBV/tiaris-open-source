#!/usr/bin/env python3
"""Native event boundary patch. Refuse changed upstream API instead of downgrading."""
from pathlib import Path
p = Path("src/core/events.c")
s = p.read_text()
needle = "static gboolean\nmeta_display_handle_event"
if s.count(needle) != 1:
    raise SystemExit("Classroom Mutter event handler integration changed")
s = s.replace(needle, '#include "tiaris-classroom-input-filter.h"\n\n' + needle)
needle = "  if (meta_display_process_captured_input (display, event))"
if s.count(needle) != 1:
    raise SystemExit("Classroom Mutter capture boundary changed")
s = s.replace(needle, "  if (tiaris_classroom_filter (display, event, event_actor))\n    return CLUTTER_EVENT_STOP;\n\n" + needle)
needle = "      meta_keybindings_process_event (display, window, event))"
if s.count(needle) != 1:
    raise SystemExit("Classroom Mutter shortcut boundary changed")
s = s.replace(needle, "      !tiaris_classroom_active () &&\n" + needle)
needle = "meta_display_init_events (MetaDisplay *display)\n{"
if s.count(needle) != 1:
    raise SystemExit("Classroom Mutter event initialization changed")
s = s.replace(needle, needle + "\n  tiaris_classroom_start (display);")
needle = "meta_display_free_events (MetaDisplay *display)\n{"
if s.count(needle) != 1:
    raise SystemExit("Classroom Mutter event teardown changed")
s = s.replace(needle, needle + "\n  tiaris_classroom_stop ();")
p.write_text(s)
p = Path("src/meson.build")
s = p.read_text()
needle = "mutter_pkg_private_deps = ["
if s.count(needle) != 1:
    raise SystemExit("Classroom Mutter build dependency integration changed")
p.write_text(s.replace(needle, needle + "\n  dependency('json-glib-1.0'),"))
