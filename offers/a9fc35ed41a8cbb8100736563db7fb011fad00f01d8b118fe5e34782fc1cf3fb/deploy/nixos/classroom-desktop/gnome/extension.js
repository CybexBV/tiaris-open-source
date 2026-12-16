// SPDX-License-Identifier: GPL-2.0-or-later
// Shell presentation/switching companion. Enforcement lives in native Mutter.
import Clutter from 'gi://Clutter';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import Meta from 'gi://Meta';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

export default class Classroom extends Extension {
    enable() {
        this._policy = null;
        this._source = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 500, () => { this._refresh(); return GLib.SOURCE_CONTINUE; });
        this._event = global.stage.connect('captured-event', (_stage, event) => {
            if (!this._active()) return Clutter.EVENT_PROPAGATE;
            if (event.type() === Clutter.EventType.KEY_PRESS && event.get_key_symbol() === Clutter.KEY_Tab && (event.get_state() & Clutter.ModifierType.MOD1_MASK)) {
                this._next(); return Clutter.EVENT_STOP;
            }
            return Clutter.EVENT_PROPAGATE;
        });
    }
    _boottime() {
        const [ok, data] = GLib.file_get_contents('/proc/uptime');
        return ok ? Number(new TextDecoder().decode(data).split(' ')[0]) * 1000 : Infinity;
    }
    _active() {
        const now = this._boottime();
        return this._policy?.active && now < Math.min(this._policy.hard_boottime_ms, this._policy.lease_boottime_ms, this._policy.watchdog_boottime_ms);
    }
    _allowed(window) {
        if (!window || window.get_client_type() !== Meta.WindowClientType.WAYLAND) return false;
        try {
            const student = this._policy.student_launcher;
            if (student && window.get_pid() === student.pid) {
                const [ok, bytes] = GLib.file_get_contents(`/proc/${student.pid}/stat`);
                const stat = ok ? new TextDecoder().decode(bytes) : '';
                return stat.slice(stat.lastIndexOf(')') + 2).trim().split(/\s+/)[19] === student.start_time;
            }
            const process = Gio.File.new_for_path(`/proc/${window.get_pid()}`);
            const facts = process.query_info('unix::uid', Gio.FileQueryInfoFlags.NONE, null);
            if (facts.get_attribute_uint32('unix::uid') !== this._policy.uid) return false;
            const exe = Gio.File.new_for_path(`/proc/${window.get_pid()}/exe`).query_info('standard::symlink-target', Gio.FileQueryInfoFlags.NOFOLLOW_SYMLINKS, null).get_symlink_target();
            return this._policy.executables.includes(exe);
        } catch (_) { return false; }
    }
    _windows() { return global.get_window_actors().map(actor => actor.meta_window).filter(window => this._allowed(window)); }
    _next() {
        const windows = this._windows();
        if (windows.length === 0) return;
        const next = windows[(windows.indexOf(global.display.focus_window) + 1) % windows.length];
        Main.activateWindow(next);
    }
    _refresh() {
        try {
            const file = Gio.File.new_for_path(`/run/tiaris-classroom/desktop-${this._uid()}.json`);
            const facts = file.query_info('unix::uid,unix::mode,standard::size', Gio.FileQueryInfoFlags.NONE, null);
            if (facts.get_attribute_uint32('unix::uid') !== 0 || (facts.get_attribute_uint32('unix::mode') & 0o022) || facts.get_size() > 65536) throw new Error('untrusted policy');
            const [ok, data] = file.load_contents(null);
            this._policy = ok ? JSON.parse(new TextDecoder().decode(data)) : null;
        } catch (_) { this._policy = null; }
        if (this._active() && !Main.sessionMode.isLocked) {
            Main.overview.hide();
            if (!this._allowed(global.display.focus_window)) this._next();
        }
    }
    _uid() {
        const [ok, data] = GLib.file_get_contents('/proc/self/status');
        const match = ok && new TextDecoder().decode(data).match(/^Uid:\s+(\d+)/m);
        return match ? Number(match[1]) : 0;
    }
    disable() {
        if (this._source) GLib.source_remove(this._source);
        if (this._event) global.stage.disconnect(this._event);
        this._source = this._event = 0;
        this._policy = null;
    }
}
