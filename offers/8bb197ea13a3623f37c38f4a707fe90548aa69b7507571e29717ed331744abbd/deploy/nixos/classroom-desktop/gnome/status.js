// SPDX-License-Identifier: GPL-2.0-or-later
// Top-bar status item of the Classroom student session (plan §2.8): it shows
// "Lesson · ends 14:30" during a lesson or an offline hold and "Classroom"
// otherwise; its menu offers Lock and Sign out through the broker's
// compositor-authenticated shell_session_action. Sign out first lists the
// paused apps whose unsaved work will be lost. The Activities (workspace)
// button does nothing for students, so its top-left pill is hidden
// (presentation only: Mutter blocks its input either way).
//
// During a lesson (policy `attention`, protocol 8) the menu also offers
// Raise hand / Lower hand, the teacher's Eyes on me covers every screen with
// a calm curtain that holds the Shell's modal grab (no app gets input; the
// curtain itself is never named, so Mutter admits nothing in it), and a
// class message shows as a banner with OK at the top. Work is untouched:
// windows stay as they are under the curtain. The curtain goes at its own
// end (`ends_boottime_ms`) or once the policy's watchdog is stale
// (Logic.curtain), so a stopped broker never keeps a student behind it.
//
// GNOME Shell 50.2: panelMenu.js Button, panel.js addToStatusArea and
// statusArea.activities (re-shown by Panel._updatePanel on every session
// mode update), popupMenu.js PopupMenuItem, modalDialog.js ModalDialog,
// dialog.js MessageDialogContent/ListSection/ListSectionItem (in the
// end-session-dialog style a ListSection title is the tinted warning),
// main.js pushModal/popModal, layout.js uiGroup, screenShieldGroup,
// addTopChrome and MonitorConstraint (follows the primary monitor, keeps the
// last allocation while there is none).
import Clutter from 'gi://Clutter';
import GLib from 'gi://GLib';
import Shell from 'gi://Shell';
import St from 'gi://St';

import * as Dialog from 'resource:///org/gnome/shell/ui/dialog.js';
import * as Layout from 'resource:///org/gnome/shell/ui/layout.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as ModalDialog from 'resource:///org/gnome/shell/ui/modalDialog.js';
import * as PanelMenu from 'resource:///org/gnome/shell/ui/panelMenu.js';
import * as PopupMenu from 'resource:///org/gnome/shell/ui/popupMenu.js';

import {showToast} from './input.js';
import * as Logic from './logic.js';

const ROLE = 'tiaris-classroom-status';
// Class messages the student closed; kept while GNOME Shell runs (the
// extension is disabled and enabled again around a screen lock).
const closedMessages = new Set();
const CLOSED_MESSAGES_MAX = 64;

export class ClassroomStatus {
    constructor({input, broker}) {
        this._input = input;
        this._broker = broker;
        this._policy = null;
        this._watchdog = null;
        this._busy = false;
    }

    enable() {
        this._button = new PanelMenu.Button(0.0, 'Classroom', false);
        this._label = new St.Label({y_align: Clutter.ActorAlign.CENTER});
        this._button.add_child(this._label);
        const menu = this._button.menu;
        this._input.ownMenu(menu);
        this._lessonItem = new PopupMenu.PopupMenuItem('', {reactive: false, can_focus: false});
        this._handItem = new PopupMenu.PopupMenuItem('');
        this._handNote = new PopupMenu.PopupMenuItem('', {reactive: false, can_focus: false});
        this._lockItem = new PopupMenu.PopupMenuItem('');
        this._signOutItem = new PopupMenu.PopupMenuItem('');
        this._handItem.connect('activate', () => this._raiseHand());
        this._lockItem.connect('activate', () => this._sessionAction('lock'));
        this._signOutItem.connect('activate', () => this._confirmSignOut());
        menu.addMenuItem(this._lessonItem);
        menu.addMenuItem(this._handItem);
        menu.addMenuItem(this._handNote);
        menu.addMenuItem(this._lockItem);
        menu.addMenuItem(this._signOutItem);
        Main.panel.addToStatusArea(ROLE, this._button, 0, 'right');
        this._input.name(this._button, 'statusItem');
        this._input.name(menu.actor, 'statusMenu');
        // The panel shows its items again on every session mode update.
        this._modeId = Main.sessionMode.connect('updated', () => this.sweep());
        this.sweep();
        this._render();
    }

    // Keep the dead Activities pill hidden (cheap, idempotent; every tick),
    // and the curtain on top with its grab.
    sweep() {
        const activities = Main.panel.statusArea.activities?.container;
        if (activities?.visible) {
            activities.hide();
            this._activitiesHidden = true;
        }
        this._renderAttention();
    }

    setPolicy(policy) {
        this._policy = policy;
        this._render();
    }

    // The policy's watchdog (CLOCK_BOOTTIME ms), read every tick before sweep.
    setWatchdog(watchdogBoottimeMs) {
        this._watchdog = watchdogBoottimeMs ?? null;
    }

    _locale() {
        return Logic.localeOf(this._policy?.status, GLib.get_language_names());
    }

    _render() {
        if (!this._button)
            return;
        const locale = this._locale();
        const status = this._policy?.status ?? null;
        const copy = Logic.copyFor(locale);
        const attention = this._policy?.attention ?? null;
        this._label.text = Logic.statusLabel(status, attention, locale);
        this._button.accessible_name = this._label.text;
        const lessonName = status && (status.state === 'lesson' || status.state === 'hold') ? status.lessonName : null;
        this._lessonItem.label.text = lessonName ?? '';
        this._lessonItem.visible = !!lessonName;
        const hand = Logic.handItem(attention, locale);
        this._handItem.label.text = hand?.label ?? '';
        this._handItem.visible = !!hand;
        const note = Logic.handNote(attention, locale);
        this._handNote.label.text = note ?? '';
        this._handNote.visible = !!note;
        if (attention?.hand === 'seen' && this._lastHand !== 'seen')
            showToast(copy.handSeen, this._button);
        this._lastHand = attention?.hand ?? null;
        this._lockItem.label.text = copy.lock;
        this._signOutItem.label.text = copy.signOut;
        this._renderAttention();
    }

    async _raiseHand() {
        const hand = Logic.handItem(this._policy?.attention ?? null, this._locale());
        if (this._busy || !hand)
            return;
        this._busy = true;
        let reply;
        try {
            reply = Logic.parseAcceptedReply(await this._broker.request(Logic.raiseHandRequest(hand.raise)));
        } catch {
            reply = {accepted: false};
        } finally {
            this._busy = false;
        }
        if (!reply.accepted && this._button)
            showToast(Logic.copyFor(this._locale()).actionFailed, this._button);
    }

    // Eyes on me and the class message banner follow the policy; a locked
    // screen shows neither (the lock screen stays usable).
    _renderAttention() {
        if (!this._button)
            return;
        const attention = Main.sessionMode.isLocked ? null : this._policy?.attention ?? null;
        const copy = Logic.copyFor(this._locale());
        const eyesOnMe = Logic.curtain(attention, this._watchdog, boottimeMs());
        if (eyesOnMe)
            this._showCurtain(eyesOnMe, copy);
        else
            this._hideCurtain();
        const message = this._curtain ? null : Logic.visibleMessage(attention, closedMessages);
        if (message)
            this._showMessage(message, attention, copy);
        else
            this._hideMessage();
        this._placeBanner();
    }

    _showCurtain(eyesOnMe, copy) {
        if (!this._curtain) {
            this._button.menu.close();
            this._dialog?.close();
            Main.overview.hide();
            const curtain = new St.Widget({
                reactive: true,
                style: 'background-color: #1d3b53;',
            });
            curtain.add_constraint(new Clutter.BindConstraint({
                source: global.stage, coordinate: Clutter.BindCoordinate.ALL,
            }));
            // The curtain covers the whole stage; its words sit on the
            // primary monitor, wherever that is now.
            const frame = new St.Widget({layout_manager: new Clutter.BinLayout()});
            frame.add_constraint(new Layout.MonitorConstraint({primary: true}));
            const box = new St.BoxLayout({
                orientation: Clutter.Orientation.VERTICAL,
                x_align: Clutter.ActorAlign.CENTER, y_align: Clutter.ActorAlign.CENTER,
                x_expand: true, y_expand: true,
                style: 'spacing: 18px; max-width: 900px;',
            });
            this._curtainTitle = curtainLabel('font-size: 40pt; font-weight: bold;');
            this._curtainText = curtainLabel('font-size: 22pt;');
            this._curtainNote = curtainLabel('font-size: 13pt; color: rgba(255, 255, 255, 0.72);');
            box.add_child(this._curtainTitle);
            box.add_child(this._curtainText);
            box.add_child(this._curtainNote);
            frame.add_child(box);
            curtain.add_child(frame);
            Main.layoutManager.uiGroup.add_child(curtain);
            this._curtain = curtain;
        }
        // Above every window, panel, menu and dialog; below the lock screen.
        const shield = Main.layoutManager.screenShieldGroup;
        if (shield?.get_parent() === Main.layoutManager.uiGroup)
            Main.layoutManager.uiGroup.set_child_below_sibling(this._curtain, shield);
        else
            Main.layoutManager.uiGroup.set_child_above_sibling(this._curtain, null);
        this._curtainTitle.text = copy.lookAtTeacher;
        this._curtainText.text = eyesOnMe.text ?? '';
        this._curtainText.visible = !!eyesOnMe.text;
        this._curtainNote.text = copy.workStays;
        // Without the grab the focused app would still get keys; take it
        // again on the next tick when another grab held it.
        if (!this._curtainGrab) {
            const grab = Main.pushModal(this._curtain, {actionMode: Shell.ActionMode.SYSTEM_MODAL});
            if (typeof grab?.get_seat_state === 'function' && grab.get_seat_state() !== Clutter.GrabState.ALL)
                Main.popModal(grab);
            else if (grab)
                this._curtainGrab = grab;
        }
    }

    _hideCurtain() {
        if (this._curtainGrab)
            Main.popModal(this._curtainGrab);
        this._curtainGrab = null;
        this._curtain?.destroy();
        this._curtain = this._curtainTitle = this._curtainText = this._curtainNote = null;
    }

    _showMessage(message, attention, copy) {
        if (this._banner?.messageId === message.id)
            return;
        this._hideMessage();
        if (!Main.layoutManager.primaryMonitor)
            return;
        const banner = new St.BoxLayout({
            reactive: true,
            style: 'background-color: #22242b; color: white; border: 2px solid #8ab4f8;' +
                'border-radius: 0 0 12px 12px; padding: 12px 18px; spacing: 14px;',
        });
        const text = new St.BoxLayout({orientation: Clutter.Orientation.VERTICAL, x_expand: true});
        const from = new St.Label({text: copy.messageFrom, style: 'font-weight: bold;'});
        const body = new St.Label({text: message.text});
        body.clutter_text.line_wrap = true;
        text.add_child(from);
        text.add_child(body);
        const close = new St.Button({
            label: copy.close,
            style_class: 'button',
            can_focus: true,
            y_align: Clutter.ActorAlign.CENTER,
        });
        close.connect('clicked', () => {
            // OK closes this message and every older one shown with it.
            for (const {id} of attention.messages)
                closedMessages.add(id);
            while (closedMessages.size > CLOSED_MESSAGES_MAX)
                closedMessages.delete(closedMessages.values().next().value);
            this._renderAttention();
        });
        banner.add_child(text);
        banner.add_child(close);
        banner.accessible_name = `${copy.messageFrom}: ${message.text}`;
        banner.messageId = message.id;
        this._banner = banner;
        if (this._input.name(banner, 'classMessage'))
            Main.layoutManager.addTopChrome(banner);
        else
            this._hideMessage();
    }

    // Top centre of the primary monitor; every tick, so the banner follows a
    // monitor change. Without a monitor it stays where it was.
    _placeBanner() {
        const monitor = Main.layoutManager.primaryMonitor;
        if (!this._banner || !monitor)
            return;
        const width = Math.min(680, monitor.width);
        const x = monitor.x + Math.floor((monitor.width - width) / 2);
        if (this._banner.width !== width)
            this._banner.set_width(width);
        if (this._banner.x !== x || this._banner.y !== monitor.y)
            this._banner.set_position(x, monitor.y);
    }

    _hideMessage() {
        this._banner?.destroy();
        this._banner = null;
    }

    // Lock and Sign out for the system-icon menu (topbar.js): the same
    // broker action and confirmation as this item's own menu.
    lock() {
        this._sessionAction('lock');
    }

    signOut() {
        this._confirmSignOut();
    }

    async _sessionAction(action) {
        if (this._busy)
            return;
        this._busy = true;
        let reply;
        try {
            reply = Logic.parseAcceptedReply(await this._broker.request(Logic.shellSessionActionRequest(action)));
        } catch {
            reply = {accepted: false};
        } finally {
            this._busy = false;
        }
        if (!reply.accepted && this._button)
            showToast(Logic.copyFor(this._locale()).actionFailed, this._button);
    }

    _confirmSignOut() {
        if (this._dialog)
            return;
        const copy = Logic.signOutCopy(this._policy?.status ?? null, this._locale());
        const dialog = new ModalDialog.ModalDialog({styleClass: 'end-session-dialog', destroyOnClose: true});
        this._dialog = dialog;
        this._input.name(dialog, 'signOutDialog');
        dialog.connect('destroy', () => {
            if (this._dialog === dialog)
                this._dialog = null;
        });
        dialog.contentLayout.add_child(new Dialog.MessageDialogContent({title: copy.title, description: copy.body}));
        if (copy.pausedTitle) {
            // As GNOME's log-out dialog lists apps with unsaved work: the
            // warning heading, then each paused app.
            const list = new Dialog.ListSection({title: copy.pausedTitle});
            for (const name of copy.apps) {
                list.list.add_child(new Dialog.ListSectionItem({
                    icon_actor: new St.Icon({icon_name: 'media-playback-pause-symbolic', icon_size: 24}),
                    title: name,
                }));
            }
            dialog.contentLayout.add_child(list);
        }
        dialog.setButtons([
            {label: copy.cancel, action: () => dialog.close(), key: Clutter.KEY_Escape},
            {
                label: copy.confirm,
                action: () => {
                    dialog.close();
                    this._sessionAction('logout');
                },
            },
        ]);
        if (!dialog.open())
            dialog.destroy();
    }

    disable() {
        if (this._modeId)
            Main.sessionMode.disconnect(this._modeId);
        this._modeId = 0;
        if (this._activitiesHidden)
            Main.panel.statusArea.activities?.container?.show();
        this._activitiesHidden = false;
        this._dialog?.destroy();
        this._dialog = null;
        this._hideCurtain();
        this._hideMessage();
        this._button?.destroy();
        this._button = null;
        this._label = null;
        this._policy = null;
        this._watchdog = null;
    }
}

// CLOCK_BOOTTIME (ms), the clock of the broker's times; null when unknown
// (then no curtain shows).
function boottimeMs() {
    try {
        const [, contents] = GLib.file_get_contents('/proc/uptime');
        return Logic.uptimeMs(new TextDecoder().decode(contents));
    } catch {
        return null;
    }
}

function curtainLabel(style) {
    const label = new St.Label({style: `color: #ffffff; text-align: center; ${style}`,
        x_align: Clutter.ActorAlign.CENTER});
    label.clutter_text.line_wrap = true;
    return label;
}
