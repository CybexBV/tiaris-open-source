// SPDX-License-Identifier: GPL-2.0-or-later
// Tiaris Classroom Shell companion for the dedicated student session only
// (TIARIS_CLASSROOM_SESSION=1, the same flag native Mutter reads). Elsewhere
// it stays inert. Authority stays native: Mutter gates input and hides every
// window it does not admit; the root broker decides launches and session
// actions. The companion names the Shell surfaces Mutter may admit
// (input.js), shows the managed app grid (grid.js), the status item
// (status.js) and the clock and system-icon menus the school allows
// (topbar.js), and reports grid readiness. If any part fails to enable, the
// companion disables itself completely, so nothing is named and all Shell
// input stays blocked (fail closed).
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

import {ClassroomGrid} from './grid.js';
import {ClassroomInput} from './input.js';
import {ClassroomStatus} from './status.js';
import {ClassroomTopBar} from './topbar.js';
import * as Logic from './logic.js';

class BrokerClient {
    constructor() {
        this._inFlight = new Set();
    }

    request(message, timeoutMs = 3000) {
        if (!message)
            return Promise.reject(new Error('classroom_request_invalid'));
        const frame = Logic.encodeFrame(message);
        const cancellable = new Gio.Cancellable();
        this._inFlight.add(cancellable);
        return new Promise((resolve, reject) => {
            let connection = null;
            let timer = GLib.timeout_add(GLib.PRIORITY_DEFAULT, timeoutMs, () => {
                timer = 0;
                cancellable.cancel();
                return GLib.SOURCE_REMOVE;
            });
            const finish = (error, value) => {
                if (timer)
                    GLib.source_remove(timer);
                timer = 0;
                this._inFlight.delete(cancellable);
                try {
                    connection?.close(null);
                } catch {}
                if (error)
                    reject(error);
                else
                    resolve(value);
            };
            const read = (stream, received) => {
                stream.read_bytes_async(8192, GLib.PRIORITY_DEFAULT, cancellable, (source, result) => {
                    try {
                        const chunk = source.read_bytes_finish(result).toArray();
                        if (chunk.length === 0)
                            throw new Error('classroom_broker_closed');
                        const bytes = new Uint8Array(received.length + chunk.length);
                        bytes.set(received);
                        bytes.set(chunk, received.length);
                        const frameState = Logic.decodeFrame(bytes);
                        if (frameState.error)
                            throw new Error(frameState.error);
                        if (frameState.complete)
                            finish(null, frameState.value);
                        else
                            read(stream, bytes);
                    } catch (error) {
                        finish(error);
                    }
                });
            };
            new Gio.SocketClient().connect_async(Gio.UnixSocketAddress.new(Logic.SOCKET_PATH), cancellable,
                (client, result) => {
                    try {
                        connection = client.connect_finish(result);
                        // Only the root broker may answer (same check as Mutter).
                        if (connection.get_socket().get_credentials().get_unix_user() !== 0)
                            throw new Error('classroom_broker_untrusted');
                        connection.get_output_stream().write_all_async(frame, GLib.PRIORITY_DEFAULT, cancellable,
                            (stream, written) => {
                                try {
                                    stream.write_all_finish(written);
                                    read(connection.get_input_stream(), new Uint8Array(0));
                                } catch (error) {
                                    finish(error);
                                }
                            });
                    } catch (error) {
                        finish(error);
                    }
                });
        });
    }

    destroy() {
        for (const cancellable of this._inFlight)
            cancellable.cancel();
        this._inFlight.clear();
    }
}

export default class ClassroomCompanion extends Extension {
    enable() {
        if (GLib.getenv('TIARIS_CLASSROOM_SESSION') !== '1')
            return;
        this._uid = new Gio.Credentials().get_unix_user();
        this._broker = new BrokerClient();
        this._input = new ClassroomInput();
        this._grid = new ClassroomGrid({input: this._input, broker: this._broker, uid: this._uid});
        this._status = new ClassroomStatus({input: this._input, broker: this._broker});
        this._topBar = new ClassroomTopBar({input: this._input});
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
            return Logic.parseDesktopPolicy(new TextDecoder().decode(contents), this._uid).policy ?? null;
        } catch {
            return null;
        }
    }

    _tick() {
        try {
            const policy = this._readPolicy();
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
