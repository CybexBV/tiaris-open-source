// SPDX-License-Identifier: GPL-2.0-or-later
// Exam application menu. It only asks the user manager to start the reviewed
// units named in the root-owned manifest and raises their windows; it never
// executes anything. Execution and network limits are enforced by AppArmor and
// the kernel, not here.
import Clutter from 'gi://Clutter';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import St from 'gi://St';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as PanelMenu from 'resource:///org/gnome/shell/ui/panelMenu.js';
import * as PopupMenu from 'resource:///org/gnome/shell/ui/popupMenu.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

const MANIFEST = '/etc/tiaris/exam/launchers.json';
// Root-owned "PID STARTTIME" of the live shell whose guard readiness proved
// from this process's own journal line (exam/readiness.py Guard). Every Exam
// unit requires it (`probe guard`); this extension only waits for it.
const GUARD_MARKER = '/run/tiaris-exam/guard';
const GUARD_POLL_SECONDS = 1;
// The guard's live state, reported this often. Readiness needs a report no
// older than 60 s to keep Exam clients running, so a lost journal line or a
// vacuumed one never leaves a proof standing on old evidence.
const GUARD_HEARTBEAT_SECONDS = 20;
// Retry autostart this long after the proof, in case admission was briefly
// withdrawn while the unit started (StartUnit on a running unit is a no-op).
const AUTOSTART_RETRY_SECONDS = 60;

function launchers() {
    try {
        const [, bytes] = GLib.file_get_contents(MANIFEST);
        const manifest = JSON.parse(new TextDecoder().decode(bytes));
        return manifest.schema_version === 1 && Array.isArray(manifest.launchers) ? manifest.launchers : [];
    } catch (error) {
        logError(error, 'Exam launcher manifest is unavailable');
        return [];
    }
}

function start(unit) {
    Gio.DBus.session.call('org.freedesktop.systemd1', '/org/freedesktop/systemd1',
        'org.freedesktop.systemd1.Manager', 'StartUnit', new GLib.Variant('(ss)', [unit, 'replace']),
        null, Gio.DBusCallFlags.NONE, -1, null, (connection, result) => {
            try {
                connection.call_finish(result);
            } catch (error) {
                logError(error, `Exam launcher could not start ${unit}`);
            }
        });
}

function guardedByThisShell() {
    try {
        const [, bytes] = GLib.file_get_contents(GUARD_MARKER);
        const [pid] = new TextDecoder().decode(bytes).trim().split(' ');
        return pid === String(new Gio.Credentials().get_unix_pid());
    } catch {
        return false;
    }
}

function screenReaderWanted() {
    try {
        return new Gio.Settings({schema_id: 'org.gnome.desktop.a11y.applications'})
            .get_boolean('screen-reader-enabled');
    } catch {
        return false;
    }
}

function raise(windowIds) {
    const window = global.display.list_all_windows().find(candidate =>
        windowIds.includes(candidate.get_gtk_application_id() ?? '') ||
        windowIds.includes(candidate.get_wm_class() ?? ''));
    if (window)
        Main.activateWindow(window);
}

// GNOME Shell 50 opens its screenshot UI from Quick Settings without any
// lockdown check, and disable-save-to-disk only stops the file: the capture
// still lands on the clipboard. Exam has no screenshots, so the UI's single
// entry point is disabled and the Quick Settings button is removed. Volume,
// accessibility and the rest of Quick Settings stay.
const disabledOpen = async () => {};

function screenshotItems() {
    const system = Main.panel.statusArea.quickSettings?._system;
    return (system?._systemItem?.child?.get_children() ?? [])
        .filter(child => child.icon_name === 'screenshooter-symbolic');
}

// This process's start time (field 22 of /proc/self/stat, as a string). It
// binds each guard line to this shell: an earlier shell with the same pid
// reported another start time.
function startTime() {
    try {
        const [, bytes] = GLib.file_get_contents('/proc/self/stat');
        const text = new TextDecoder().decode(bytes);
        return text.slice(text.lastIndexOf(')') + 2).split(' ')[19] ?? '';
    } catch {
        return '';
    }
}

// One journal line from this gnome-shell process. Readiness proves the guard
// from it (exam/readiness.py judge_guard_entry) only through journald's own
// fields (_PID, _UID, _EXE, _SYSTEMD_USER_UNIT), which a client cannot set,
// plus this process's start time.
function reportGuard(event) {
    console.log(`tiaris-exam-guard ${JSON.stringify({
        schema: 'tiaris.exam.screenshot-guard.v1',
        event,
        starttime: startTime(),
        open_overridden: Main.screenshotUI.open === disabledOpen,
        screenshot_items: screenshotItems().length,
    })}`);
}

function disableScreenshots() {
    // Every interactive path (button, keybinding, portal) calls open(). The
    // capture keybindings are also emptied and locked in the Exam dconf.
    Main.screenshotUI.open = disabledOpen;
    // Quick Settings builds its system row asynchronously; remove the button
    // now and whenever the menu opens, so it never shows.
    const quickSettings = Main.panel.statusArea.quickSettings;
    screenshotItems().forEach(item => item.destroy());
    return quickSettings?.menu.connect('open-state-changed', (menu, open) => {
        if (open) {
            screenshotItems().forEach(item => item.destroy());
            reportGuard('quick_settings_opened');
        }
    });
}

export default class ExamLauncher extends Extension {
    enable() {
        // Exam never runs without the screenshot guard: if it cannot be
        // installed, end the shell (and with it the Exam session) instead of
        // leaving the Quick Settings capture reachable.
        try {
            this._screenshotGuard = disableScreenshots();
        } catch (error) {
            logError(error, 'Exam screenshot guard could not be installed');
            global.context.terminate_with_error(error);
            return;
        }
        reportGuard('enabled');
        this._heartbeat = GLib.timeout_add_seconds(GLib.PRIORITY_DEFAULT, GUARD_HEARTBEAT_SECONDS, () => {
            reportGuard('heartbeat');
            return GLib.SOURCE_CONTINUE;
        });
        this._button = new PanelMenu.Button(0.0, 'Exam applications');
        this._button.add_child(new St.Label({text: 'Applications', y_align: Clutter.ActorAlign.CENTER}));
        for (const entry of launchers()) {
            const item = new PopupMenu.PopupMenuItem(String(entry.label));
            item.connect('activate', () => {
                start(String(entry.unit));
                raise(Array.isArray(entry.window_ids) ? entry.window_ids.map(String) : []);
            });
            this._button.menu.addMenuItem(item);
        }
        Main.panel.addToStatusArea('tiaris-exam-launcher', this._button, 0, 'left');
        // The managed browser starts only from here, and only once readiness
        // proved the guard in this shell: without this extension, or before
        // the proof, no Exam client starts (each unit checks the marker too).
        // A screen reader switched on before the proof starts then as well.
        let retries = 0;
        this._autostart = GLib.timeout_add_seconds(GLib.PRIORITY_DEFAULT, GUARD_POLL_SECONDS, () => {
            if (!guardedByThisShell())
                return GLib.SOURCE_CONTINUE;
            for (const entry of launchers()) {
                if (entry.autostart === true)
                    start(String(entry.unit));
            }
            if (screenReaderWanted())
                start('orca.service');
            retries += GUARD_POLL_SECONDS;
            if (retries < AUTOSTART_RETRY_SECONDS)
                return GLib.SOURCE_CONTINUE;
            this._autostart = null;
            return GLib.SOURCE_REMOVE;
        });
    }

    disable() {
        // The screenshot guard stays: an Exam session never regains capture.
        // Without heartbeats readiness withdraws the proof and the clients stop.
        for (const source of [this._autostart, this._heartbeat]) {
            if (source)
                GLib.source_remove(source);
        }
        this._autostart = null;
        this._heartbeat = null;
        this._button?.destroy();
        this._button = null;
    }
}
