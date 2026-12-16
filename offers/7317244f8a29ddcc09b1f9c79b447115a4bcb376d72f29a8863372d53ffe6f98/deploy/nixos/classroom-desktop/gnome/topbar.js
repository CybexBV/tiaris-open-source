// SPDX-License-Identifier: GPL-2.0-or-later
// Top-bar controls of the Classroom student session (school Policy
// `top_bar_controls`, delivered as the desktop policy's `top_bar_controls`):
// the clock opens a view-only calendar, the system status icons (the power
// icon) a menu with the volume and brightness sliders the school allows and
// always Lock and Sign out (Logic.systemMenuRows; the Classroom status
// menu's own actions). The Shell's own date and system menus
// (notifications, Power Off, Restart, Settings, network, Bluetooth,
// screenshots) never open: their buttons open the companion's own menus
// instead (input.js REDIRECT), which Mutter admits like the Classroom status
// menu. The clock stays unnamed while the calendar is off, so Mutter keeps
// refusing its input.
//
// GNOME Shell 50.2 hooks (pinned nixpkgs 74cc63f702f7):
//  - panel.js statusArea.dateMenu (DateMenuButton) and statusArea.quickSettings
//    (QuickSettings): panelMenu.js Button, whose click gesture calls
//    this.menu.toggle(), so PopupMenu.open of the Shell menu is redirected.
//  - panel.js Panel.menuManager (popupMenu.js PopupMenuManager.addMenu: the
//    modal grab is the menu actor) and Main.uiGroup, as Button.setMenu does.
//  - calendar.js Calendar with an EmptyEventSource (the month grid only; its
//    day buttons are not reactive without events), styled as in dateMenu.js.
//  - status/volume.js getMixerControl() (Gvc default sink) and the volume
//    rules of StreamSlider._sliderChanged/_updateVolume, capped at 100 %.
//  - misc/brightnessManager.js Main.brightnessManager.globalScale ('changed',
//    notify::value), as status/brightness.js BrightnessItem.
//  - slider.js Slider; popupMenu.js PopupMenuBase.addAction and
//    PopupSeparatorMenuItem (Lock and Sign out below the sliders).
import Clutter from 'gi://Clutter';
import GLib from 'gi://GLib';
import Gvc from 'gi://Gvc';
import St from 'gi://St';

import * as Calendar from 'resource:///org/gnome/shell/ui/calendar.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as PopupMenu from 'resource:///org/gnome/shell/ui/popupMenu.js';
import {Slider} from 'resource:///org/gnome/shell/ui/slider.js';
import * as Volume from 'resource:///org/gnome/shell/ui/status/volume.js';

import * as Logic from './logic.js';

const VOLUME_ICONS = ['audio-volume-muted-symbolic', 'audio-volume-low-symbolic',
    'audio-volume-medium-symbolic', 'audio-volume-high-symbolic'];

export class ClassroomTopBar {
    // `session` holds the Classroom status item's lock() and signOut().
    constructor({input, session}) {
        this._input = input;
        this._session = session;
        this._controls = [];
        this._locale = 'en';
        this._parts = new Map();
    }

    enable() {
        this._enabled = true;
        this.sweep();
    }

    setPolicy(policy) {
        const controls = policy?.topBarControls ?? [];
        const locale = Logic.localeOf(policy?.status, GLib.get_language_names());
        if (controls.join() === this._controls.join() && locale === this._locale)
            return;
        this._controls = controls;
        this._locale = locale;
        this._clear();
        this.sweep();
    }

    // Build the menus the policy allows (cheap and idempotent: every tick, so
    // a button the Shell adds late still gets its menu).
    sweep() {
        if (!this._enabled)
            return;
        const want = new Set(this._controls);
        if (want.has('calendar'))
            this._ensure('clock', Main.panel.statusArea.dateMenu, 0.5, menu => this._fillClock(menu));
        this._ensure('system', Main.panel.statusArea.quickSettings, 0.0, menu => this._fillSystem(menu));
        for (const [kind, part] of this._parts) {
            if (!part.menu)
                continue;
            this._input.name(part.button, `${kind}Button`);
            this._input.name(part.menu.actor, `${kind}Menu`);
        }
    }

    _ensure(kind, button, alignment, fill) {
        if (this._parts.has(kind) || !(button?.menu instanceof PopupMenu.PopupMenu))
            return;
        const menu = new PopupMenu.PopupMenu(button, alignment, St.Side.TOP);
        this._input.ownMenu(menu);
        menu.actor.add_style_class_name('panel-menu');
        Main.uiGroup.add_child(menu.actor);
        menu.actor.hide();
        Main.panel.menuManager.addMenu(menu);
        menu.connect('open-state-changed', (_menu, open) => {
            if (open)
                button.add_style_pseudo_class('active');
            else
                button.remove_style_pseudo_class('active');
        });
        const part = {button, menu};
        this._parts.set(kind, part);
        try {
            fill(menu);
            // Both names or neither: a named button whose menu is refused
            // would open nothing, an unnamed one stays blocked as before.
            if (!this._input.name(menu.actor, `${kind}Menu`) || !this._input.name(button, `${kind}Button`))
                throw new Error(`${kind} keeps a foreign name`);
            this._input.redirectMenu(button.menu, menu);
        } catch (error) {
            console.warn(`classroom companion: top-bar ${kind} stays blocked: ${error}`);
            this._remove(kind);
            // Do not retry every tick; the next policy change tries again.
            this._parts.set(kind, {button, menu: null});
        }
    }

    _fillClock(menu) {
        menu.box.add_style_class_name('datemenu-popover');
        const calendar = new Calendar.Calendar();
        calendar.setEventSource(new Calendar.EmptyEventSource());
        menu.box.add_child(calendar);
        menu.connect('open-state-changed', (_menu, open) => {
            if (open)
                calendar.setDate(new Date());
        });
    }

    _fillSystem(menu) {
        const copy = Logic.copyFor(this._locale);
        for (const row of Logic.systemMenuRows(this._controls)) {
            if (row === 'volume')
                this._addVolume(menu, copy.volume);
            else if (row === 'brightness')
                this._addBrightness(menu, copy.brightness);
            else if (row === 'separator')
                menu.addMenuItem(new PopupMenu.PopupSeparatorMenuItem());
            else if (row === 'lock')
                menu.addAction(copy.lock, () => this._session.lock());
            else if (row === 'signOut')
                menu.addAction(copy.signOut, () => this._session.signOut());
        }
    }

    // A label row and a slider row, as status/brightness.js lists monitors.
    _addSliderRows(menu, label, iconName) {
        menu.addMenuItem(new PopupMenu.PopupMenuItem(label, {reactive: false}));
        const item = new PopupMenu.PopupBaseMenuItem({activate: false});
        const icon = new St.Icon({icon_name: iconName, style_class: 'popup-menu-icon'});
        const slider = new Slider(0);
        slider.accessible_name = label;
        slider.x_expand = true;
        item.add_child(icon);
        item.add_child(slider);
        // Left and Right move the slider from its row (Shell 50 and 51 alike:
        // 51 binds them on the slider itself, so forwarding no longer works).
        item.connect('key-press-event', (_item, event) => {
            const key = event.get_key_symbol();
            if (key !== Clutter.KEY_Left && key !== Clutter.KEY_Right)
                return Clutter.EVENT_PROPAGATE;
            const rtl = slider.get_text_direction() === Clutter.TextDirection.RTL;
            const up = (key === Clutter.KEY_Right) !== rtl;
            slider.value = Math.min(Math.max(slider.value + (up ? 0.1 : -0.1), 0), slider.maximum_value);
            return Clutter.EVENT_STOP;
        });
        menu.addMenuItem(item);
        return {icon, slider, setValue: value => {
            slider._tiarisSetting = true;
            slider.value = value;
            slider._tiarisSetting = false;
        }};
    }

    _addVolume(menu, label) {
        const control = Volume.getMixerControl();
        const {icon, slider, setValue} = this._addSliderRows(menu, label, VOLUME_ICONS[2]);
        slider.maximum_value = 1;
        let stream = null;
        const update = () => {
            const max = control.get_vol_max_norm();
            const level = stream && !stream.is_muted ? Math.min(stream.volume / max, 1) : 0;
            setValue(level);
            slider.reactive = !!stream;
            const step = level <= 0 ? 0 : Math.min(Math.max(Math.ceil(3 * level), 1), 3);
            icon.icon_name = VOLUME_ICONS[step];
        };
        const read = () => {
            stream?.disconnectObject(slider);
            stream = control.get_state() === Gvc.MixerControlState.READY ? control.get_default_sink() : null;
            stream?.connectObject('notify::volume', update, 'notify::is-muted', update, slider);
            update();
        };
        control.connectObject('state-changed', read, 'default-sink-changed', read, slider);
        slider.connect('notify::value', () => {
            if (slider._tiarisSetting || !stream)
                return;
            const volume = slider.value * control.get_vol_max_norm();
            if (volume < 1) {
                stream.volume = 0;
                if (!stream.is_muted)
                    stream.change_is_muted(true);
            } else {
                stream.volume = volume;
                if (stream.is_muted)
                    stream.change_is_muted(false);
            }
            stream.push_volume();
        });
        read();
    }

    _addBrightness(menu, label) {
        const manager = Main.brightnessManager;
        const {slider, setValue} = this._addSliderRows(menu, label, 'display-brightness-symbolic');
        let scale = null;
        const update = () => {
            slider.reactive = !!scale;
            setValue(scale ? scale.value : 0);
        };
        const read = () => {
            scale?.disconnectObject(slider);
            scale = manager?.globalScale ?? null;
            scale?.connectObject('notify::value', update, slider);
            update();
        };
        manager?.connectObject('changed', read, slider);
        slider.connect('notify::value', () => {
            if (!slider._tiarisSetting && scale)
                scale.value = slider.value;
        });
        read();
    }

    _remove(kind) {
        const part = this._parts.get(kind);
        this._parts.delete(kind);
        if (!part)
            return;
        if (part.button?.menu)
            this._input.redirectMenu(part.button.menu, null);
        this._input.unname(part.button);
        if (part.menu) {
            this._input.unname(part.menu.actor);
            // PopupMenu.destroy closes it, destroys its actor and leaves the
            // menu manager ('destroy').
            part.menu.destroy();
        }
        part.button?.remove_style_pseudo_class('active');
    }

    _clear() {
        for (const kind of [...this._parts.keys()])
            this._remove(kind);
    }

    disable() {
        this._clear();
        this._enabled = false;
        this._controls = [];
    }
}
