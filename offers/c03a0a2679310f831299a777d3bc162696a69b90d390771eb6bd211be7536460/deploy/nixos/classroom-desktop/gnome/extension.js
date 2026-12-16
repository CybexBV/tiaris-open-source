// SPDX-License-Identifier: GPL-2.0-or-later
// Tiaris Classroom Shell companion for the dedicated student session only
// (TIARIS_CLASSROOM_SESSION=1, the same flag native Mutter reads). Elsewhere
// it stays inert. Authority stays native: Mutter gates input and hides every
// window it does not admit; the root broker decides launches and session
// actions. The companion names the Shell surfaces Mutter may admit
// (input.js), shows the managed app grid (grid.js), the status item
// (status.js), the clock and system-icon menus (topbar.js: the sliders the
// school allows, Lock and Sign out), and reports grid readiness. If any part
// fails to enable, the companion disables itself completely, so nothing is
// named and all Shell input stays blocked (fail closed).
//
// Pinned against GNOME Shell 50.2, Dash to Dock 105 and Mutter 50.2 from
// nixpkgs 74cc63f702f7d60a557e152a57b40fb1fd0f72ac; each module lists the
// exact hooks it relies on. metadata.json admits Shell 50 only.
//
// Broker local IPC (plan §3.4) on /run/tiaris-classroom/session.sock, one
// request per connection, 4-byte native-endian length + JSON. The broker
// authenticates this gnome-shell process as the verified compositor peer.
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';

import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';

import {classroomAssist} from './assist.js';
import {SocketClient} from './assist-prompt.js';
import {ClassroomGrid} from './grid.js';
import {ClassroomInput} from './input.js';
import {ClassroomStatus} from './status.js';
import {ClassroomTopBar} from './topbar.js';
import * as Logic from './logic.js';

export default class ClassroomCompanion extends Extension {
    enable() {
        if (GLib.getenv('TIARIS_CLASSROOM_SESSION') !== '1')
            return;
        this._uid = new Gio.Credentials().get_unix_user();
        this._broker = new SocketClient(Logic.SOCKET_PATH, Logic, 'classroom_broker');
        this._input = new ClassroomInput();
        this._grid = new ClassroomGrid({input: this._input, broker: this._broker, uid: this._uid});
        this._status = new ClassroomStatus({input: this._input, broker: this._broker});
        this._topBar = new ClassroomTopBar({input: this._input, session: this._status});
        this._policy = null;
        this._observed = null;
        this._observedAt = 0;
        this._observing = false;
        try {
            // Launch routing before any surface becomes reachable.
            this._grid.enable();
            this._status.enable();
            this._input.enable();
            this._topBar.enable();
        } catch (error) {
            console.error(`classroom companion disabled, Shell input stays blocked: ${error}`);
            this.disable();
            return;
        }
        this._assist = classroomAssist(this.uuid, this.metadata.version, this._input);
        this._assist.enable();
        this._timer = GLib.timeout_add(GLib.PRIORITY_DEFAULT, Logic.POLICY_INTERVAL_MS, () => {
            this._tick();
            return GLib.SOURCE_CONTINUE;
        });
        this._tick();
    }

    _readPolicy() {
        try {
            const file = Gio.File.new_for_path(Logic.policyPath(this._uid));
            const info = file.query_info('standard::type,standard::size,unix::uid,unix::mode',
                Gio.FileQueryInfoFlags.NOFOLLOW_SYMLINKS, null);
            if (info.get_file_type() !== Gio.FileType.REGULAR || info.get_attribute_uint32('unix::uid') !== 0 ||
                (info.get_attribute_uint32('unix::mode') & 0o022) !== 0 || info.get_size() > Logic.POLICY_MAX_BYTES)
                return null;
            const [, contents] = file.load_contents(null);
            if (contents.length > Logic.POLICY_MAX_BYTES)
                return null;
            const read = Logic.parseDesktopPolicy(new TextDecoder().decode(contents), this._uid);
            return read.policy ? read : null;
        } catch {
            return null;
        }
    }

    _tick() {
        try {
            const read = this._readPolicy();
            const policy = read?.policy ?? null;
            this._status.setWatchdog(read?.watchdogBoottimeMs ?? null);
            if (!Logic.samePolicy(policy, this._policy)) {
                if (policy?.gridTrimmedFrom) {
                    console.warn(`classroom grid trimmed: apps=${policy.gridTrimmedFrom} ` +
                        `shown=${policy.allowedAppIds.length}`);
                }
                this._policy = policy;
                this._grid.setPolicy(policy);
                this._status.setPolicy(policy);
                this._topBar.setPolicy(policy);
            }
            this._input.sweep();
            this._status.sweep();
            this._topBar.sweep();
            this._observe();
        } catch (error) {
            console.error(`classroom companion tick: ${error}`);
        }
    }

    // grid_observation on change and at least every second (readiness only).
    _observe() {
        const now = GLib.get_monotonic_time() / 1000;
        const message = Logic.gridObservation({
            policy: this._policy,
            renderedAppIds: this._grid.renderedAppIds(),
            overviewVisible: Main.overview.visible,
            extensionVersion: String(this.metadata.version),
        });
        if (this._observing || !Logic.observationDue(this._observed, message, now - this._observedAt))
            return;
        this._observing = true;
        this._observed = message;
        this._observedAt = now;
        this._broker.request(message, 1500).catch(() => {
            // Readiness then reports managed_grid_unavailable; retry next tick.
            this._observed = null;
        }).finally(() => {
            this._observing = false;
        });
    }

    disable() {
        if (this._timer)
            GLib.source_remove(this._timer);
        this._timer = 0;
        this._broker?.destroy();
        this._assist?.disable();
        this._assist = null;
        // Remove names first, so no surface stays reachable without routing.
        for (const part of [this._input, this._topBar, this._status, this._grid]) {
            try {
                part?.disable();
            } catch (error) {
                console.error(`classroom companion disable: ${error}`);
            }
        }
        this._input = this._topBar = this._status = this._grid = this._broker = null;
        this._policy = this._observed = null;
    }
}
