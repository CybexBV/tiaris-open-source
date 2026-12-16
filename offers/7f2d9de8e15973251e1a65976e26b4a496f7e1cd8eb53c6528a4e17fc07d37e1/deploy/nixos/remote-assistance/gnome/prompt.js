// SPDX-License-Identifier: GPL-2.0-or-later
// The Shell paints the prompt and reports actions. The root agent owns the
// consent and capture deadlines and ends the session if the banner is lost.
import Clutter from 'gi://Clutter';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import Pango from 'gi://Pango';
import St from 'gi://St';

import * as Main from 'resource:///org/gnome/shell/ui/main.js';

export class SocketClient {
    constructor(path, framing, errorPrefix) {
        this._path = path;
        this._framing = framing;
        this._errorPrefix = errorPrefix;
        this._inFlight = new Set();
    }

    async request(message, timeoutMs = 3000) {
        if (!message)
            throw new Error(`${this._errorPrefix}_request_invalid`);
        const frame = this._framing.encodeFrame(message);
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
                            throw new Error(`${this._errorPrefix}_closed`);
                        const bytes = new Uint8Array(received.length + chunk.length);
                        bytes.set(received);
                        bytes.set(chunk, received.length);
                        const state = this._framing.decodeFrame(bytes);
                        if (state.error)
                            throw new Error(state.error);
                        if (state.complete)
                            finish(null, state.value);
                        else
                            read(stream, bytes);
                    } catch (error) {
                        finish(error);
                    }
                });
            };
            new Gio.SocketClient().connect_async(Gio.UnixSocketAddress.new(this._path), cancellable,
                (client, result) => {
                    try {
                        connection = client.connect_finish(result);
                        if (connection.get_socket().get_credentials().get_unix_user() !== 0)
                            throw new Error(`${this._errorPrefix}_untrusted`);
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

const nowMs = () => GLib.get_monotonic_time() / 1000;

function button(label, callback, pointerOnly = false) {
    const actor = new St.Button({label, style_class: 'button', reactive: true, can_focus: !pointerOnly});
    actor.connect('clicked', () => {
        // Accept a local pointer or touch click only. Enter, Space and
        // synthetic button activation have no path to Allow.
        const event = Clutter.get_current_event();
        if (!pointerOnly || event?.type() === Clutter.EventType.BUTTON_RELEASE ||
            event?.type() === Clutter.EventType.TOUCH_END)
            callback();
    });
    return actor;
}

function label(text) {
    const actor = new St.Label({text, y_align: Clutter.ActorAlign.CENTER});
    actor.clutter_text.ellipsize = Pango.EllipsizeMode.NONE;
    actor.clutter_text.line_wrap = true;
    actor.clutter_text.line_wrap_mode = Pango.WrapMode.WORD_CHAR;
    return actor;
}

export class AssistPrompt {
    constructor(logic, extension, version, nameSurface) {
        this._logic = logic;
        this._extension = extension;
        this._version = version;
        this._nameSurface = nameSurface;
        this._locale = this._logic.shellLocale(GLib.get_language_names()[0]);
        this._client = new SocketClient(logic.SOCKET_PATH, logic, 'assist_prompt');
        this._current = null;
        this._closedPrompt = null;
        this._actors = [];
        this._actions = new Map();
        this._grabClicks = new Map();
        this._allow = null;
        this._polling = false;
    }

    enable() {
        this._monitorsId = Main.layoutManager.connect('monitors-changed', () => this._draw());
        // Mutter registers the Classroom filter first. This Shell filter
        // sees admitted events before Clutter routes them to its stage grab.
        this._inputId = Clutter.Event.add_filter(null, event => this._captureEvent(event));
        this._timer = GLib.timeout_add(GLib.PRIORITY_DEFAULT, this._logic.POLL_INTERVAL_MS, () => {
            this._tick();
            return GLib.SOURCE_CONTINUE;
        });
        this._tick();
    }

    disable() {
        if (!this._timer)
            return;
        GLib.source_remove(this._timer);
        this._timer = 0;
        Main.layoutManager.disconnect(this._monitorsId);
        Clutter.Event.remove_filter(this._inputId);
        this._client.destroy();
        this._setView(null);
    }

    _captureEvent(event) {
        const current = this._current;
        if (!current)
            return Clutter.EVENT_PROPAGATE;
        const type = event.type();
        if (current.view.kind === 'prompt' && type === Clutter.EventType.KEY_PRESS &&
            event.get_key_symbol() === Clutter.KEY_Escape && this._showing()) {
            this._answer(current, 'refuse');
            return Clutter.EVENT_STOP;
        }

        // An open Shell menu or overview owns the stage grab. Handle a
        // complete click on a visible assistance button before that grab
        // reroutes it. The prompt and banner never take a grab themselves.
        const mouse = type === Clutter.EventType.BUTTON_PRESS || type === Clutter.EventType.BUTTON_RELEASE;
        const touch = [Clutter.EventType.TOUCH_BEGIN, Clutter.EventType.TOUCH_END,
            Clutter.EventType.TOUCH_CANCEL].includes(type);
        if ((!mouse && !touch) || (mouse && event.get_button() !== Clutter.BUTTON_PRIMARY))
            return Clutter.EVENT_PROPAGATE;
        const key = touch ? event.get_event_sequence()?.get_slot() : event.get_source_device();
        const pressed = type === Clutter.EventType.BUTTON_PRESS || type === Clutter.EventType.TOUCH_BEGIN;
        const grab = global.stage.get_grab_actor();
        const start = this._grabClicks.get(key);
        if (pressed ? !grab : !start)
            return Clutter.EVENT_PROPAGATE;
        const [x, y] = event.get_coords();
        const picked = global.stage.get_actor_at_pos(Clutter.PickMode.REACTIVE, x, y);
        const actor = picked && [...this._actions.keys()].find(button =>
            button.mapped && button.reactive && (button === picked || button.contains(picked)));
        if (pressed) {
            if (!actor || grab.contains(actor))
                return Clutter.EVENT_PROPAGATE;
            this._grabClicks.set(key, actor);
        } else {
            this._grabClicks.delete(key);
            if (start === actor && type !== Clutter.EventType.TOUCH_CANCEL)
                this._actions.get(actor)();
        }
        return Clutter.EVENT_STOP;
    }

    _showing() {
        return this._current && this._actors.length > 0 && this._actors.every(actor => actor.mapped)
            ? this._current.view : null;
    }

    _request(message) {
        return this._client.request(message, this._logic.FRAME_DEADLINE_MS).catch(() => null);
    }

    async _tick() {
        const current = this._current;
        if (current?.view.kind === 'prompt') {
            if (current.expiresAt <= nowMs())
                this._closePrompt(current);
            else
                this._updateAllow();
        }
        if (this._polling || (!this._current && !GLib.file_test(this._logic.ENABLED_MARKER, GLib.FileTest.EXISTS)))
            return;
        this._polling = true;
        const reply = await this._request(this._logic.pollMessage(
            this._extension, this._version, this._locale, this._showing()));
        this._polling = false;
        if (!this._timer)
            return;
        const view = this._logic.parseView(reply);
        if (view !== undefined && !(view?.kind === 'prompt' && view.prompt_id === this._closedPrompt))
            this._setView(view);
        this._acknowledgePaint();
    }

    _setView(view) {
        const current = this._logic.viewIdentity(this._current?.view ?? null);
        const next = this._logic.viewIdentity(view);
        if (current?.id === next?.id && current?.kind === next?.kind)
            return;
        this._current = view && {
            view, painted: false, sentShown: false, allowAt: null,
            expiresAt: nowMs() + (view.expires_in_ms ?? 0), sending: false,
        };
        this._draw();
    }

    _draw() {
        if (this._paintId)
            global.stage.disconnect(this._paintId);
        this._paintId = 0;
        for (const actor of this._actors)
            actor.destroy();
        this._actors = [];
        this._actions.clear();
        this._grabClicks.clear();
        this._allow = null;
        const current = this._current;
        if (!current)
            return;
        const {view} = current;
        const words = this._logic.copy(view, this._locale);
        const monitors = view.kind === 'banner' ? Main.layoutManager.monitors
            : [Main.layoutManager.primaryMonitor].filter(Boolean);
        for (const monitor of monitors)
            this._addSurface(current, monitor, words);
        this._updateAllow();
        if (view.kind === 'prompt' && !current.painted && this._actors.length) {
            this._paintId = global.stage.connect('after-paint', () => {
                if (!this._showing())
                    return;
                global.stage.disconnect(this._paintId);
                this._paintId = 0;
                current.painted = true;
                // With no focused app or Shell actor, Classroom's native
                // filter would drop Escape. Give only the empty seat a
                // named focus target, without taking a grab. Shell 51
                // leaves the key focus on the hidden overview once it
                // closes: an unmapped focus counts as none.
                const focus = global.stage.get_key_focus();
                if (!global.display.focus_window && (!focus || focus === global.stage || !focus.mapped))
                    global.stage.set_key_focus(this._actors[0]);
                current.expiresAt = nowMs() + view.expires_in_ms;
                this._acknowledgePaint();
            });
        }
    }

    _addSurface(current, monitor, words) {
        const prompt = current.view.kind === 'prompt';
        const title = label(words.heading);
        const name = current.view.requester_name;
        title.clutter_text.set_markup(`<b>${GLib.markup_escape_text(name, -1)}</b>` +
            GLib.markup_escape_text(words.heading.slice(name.length), -1));
        const group = new St.BoxLayout({
            orientation: prompt ? Clutter.Orientation.VERTICAL : Clutter.Orientation.HORIZONTAL,
            reactive: true,
            style: 'background-color: #22242b; color: white; border: 2px solid #f5c451;' +
                'border-radius: 0 0 12px 12px; padding: 12px 18px; spacing: 10px;',
        });
        group.add_child(title);
        if (prompt) {
            group.add_child(label(words.detail));
            const actions = new St.BoxLayout({x_align: Clutter.ActorAlign.END, style: 'spacing: 12px;'});
            actions.add_child(this._addButton(words.refuse, () => this._answer(current, 'refuse')));
            this._allow = this._addButton(words.allow, () => this._answer(current, 'allow'), true);
            actions.add_child(this._allow);
            group.add_child(actions);
        } else {
            title.x_expand = true;
            group.add_child(this._addButton(words.stop, () => this._stop(current)));
        }
        const width = Math.min(prompt ? 480 : 680, monitor.width);
        group.set_width(width);
        group.set_position(monitor.x + Math.floor((monitor.width - width) / 2), monitor.y);
        this._actors.push(group);
        if (this._nameSurface(group, prompt ? 'assistPrompt' : 'assistBanner'))
            Main.layoutManager.addTopChrome(group);
    }

    _addButton(label, callback, pointerOnly) {
        const actor = button(label, callback, pointerOnly);
        this._actions.set(actor, callback);
        return actor;
    }

    async _acknowledgePaint() {
        const current = this._current;
        if (current?.view.kind !== 'prompt' || !current.painted || current.sentShown || current.allowAt !== null)
            return;
        current.sentShown = true;
        const reply = await this._request({type: 'assist_shown', prompt_id: current.view.prompt_id});
        if (this._current !== current)
            return;
        current.sentShown = false;
        if (reply?.type === 'ok') {
            current.allowAt = nowMs() + current.view.allow_after_ms;
            this._updateAllow();
        } else if (this._logic.answerClosesPrompt(reply)) {
            this._closePrompt(current);
        }
    }

    _updateAllow() {
        const current = this._current;
        if (!this._allow)
            return;
        this._allow.reactive = !current.sending &&
            this._logic.promptCanAllow(nowMs(), current.allowAt, current.expiresAt);
        this._allow.opacity = this._allow.reactive ? 255 : 130;
    }

    _closePrompt(current) {
        this._closedPrompt = current.view.prompt_id;
        this._setView(null);
    }

    async _answer(current, answer) {
        if (this._current !== current || current.sending || !current.painted || nowMs() >= current.expiresAt ||
            (answer === 'allow' && !this._logic.promptCanAllow(nowMs(), current.allowAt, current.expiresAt)))
            return;
        current.sending = true;
        this._updateAllow();
        const reply = await this._request({type: 'assist_answer', prompt_id: current.view.prompt_id, answer});
        if (this._current !== current)
            return;
        if (this._logic.answerClosesPrompt(reply)) {
            this._closePrompt(current);
        } else {
            current.sending = false;
            if (reply?.type === 'error' && reply.code === 'too_early')
                current.allowAt = nowMs() + this._logic.POLL_INTERVAL_MS;
            this._updateAllow();
        }
    }

    async _stop(current) {
        if (this._current !== current || current.sending)
            return;
        current.sending = true;
        await this._request({type: 'assist_stop', session_id: current.view.session_id});
        // Keep the banner until the agent's view confirms the stream ended.
        current.sending = false;
    }
}
