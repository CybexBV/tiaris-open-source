// SPDX-License-Identifier: GPL-2.0-or-later
// Top-bar status item of the Classroom student session (plan §2.8): it shows
// "Lesson · ends 14:30" during a lesson or an offline hold and "Classroom"
// otherwise; its menu offers Lock and Sign out through the broker's
// compositor-authenticated shell_session_action. Sign out first lists the
// paused apps whose unsaved work will be lost. The Activities (workspace)
// button does nothing for students, so its top-left pill is hidden
// (presentation only: Mutter blocks its input either way).
//
// GNOME Shell 50.2: panelMenu.js Button, panel.js addToStatusArea and
// statusArea.activities (re-shown by Panel._updatePanel on every session
// mode update), popupMenu.js PopupMenuItem, modalDialog.js ModalDialog,
// dialog.js MessageDialogContent/ListSection/ListSectionItem (in the
// end-session-dialog style a ListSection title is the tinted warning).
import Clutter from 'gi://Clutter';
import GLib from 'gi://GLib';
import St from 'gi://St';

import * as Dialog from 'resource:///org/gnome/shell/ui/dialog.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as ModalDialog from 'resource:///org/gnome/shell/ui/modalDialog.js';
import * as PanelMenu from 'resource:///org/gnome/shell/ui/panelMenu.js';
import * as PopupMenu from 'resource:///org/gnome/shell/ui/popupMenu.js';

import {showToast} from './input.js';
import * as Logic from './logic.js';

const ROLE = 'tiaris-classroom-status';

export class ClassroomStatus {
    constructor({input, broker}) {
        this._input = input;
        this._broker = broker;
        this._policy = null;
        this._busy = false;
    }

    enable() {
        this._button = new PanelMenu.Button(0.0, 'Classroom', false);
        this._label = new St.Label({y_align: Clutter.ActorAlign.CENTER});
        this._button.add_child(this._label);
        const menu = this._button.menu;
        this._input.ownMenu(menu);
        this._lessonItem = new PopupMenu.PopupMenuItem('', {reactive: false, can_focus: false});
        this._lockItem = new PopupMenu.PopupMenuItem('');
        this._signOutItem = new PopupMenu.PopupMenuItem('');
        this._lockItem.connect('activate', () => this._sessionAction('lock'));
        this._signOutItem.connect('activate', () => this._confirmSignOut());
        menu.addMenuItem(this._lessonItem);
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

    // Keep the dead Activities pill hidden (cheap, idempotent; every tick).
    sweep() {
        const activities = Main.panel.statusArea.activities?.container;
        if (activities?.visible) {
            activities.hide();
            this._activitiesHidden = true;
        }
    }

    setPolicy(policy) {
        this._policy = policy;
        this._render();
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
        this._label.text = Logic.statusText(status, locale);
        this._button.accessible_name = this._label.text;
        const lessonName = status && (status.state === 'lesson' || status.state === 'hold') ? status.lessonName : null;
        this._lessonItem.label.text = lessonName ?? '';
        this._lessonItem.visible = !!lessonName;
        this._lockItem.label.text = copy.lock;
        this._signOutItem.label.text = copy.signOut;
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
        this._button?.destroy();
        this._button = null;
        this._label = null;
        this._policy = null;
    }
}
