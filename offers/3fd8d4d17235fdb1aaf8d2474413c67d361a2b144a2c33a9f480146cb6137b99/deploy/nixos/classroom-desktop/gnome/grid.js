// SPDX-License-Identifier: GPL-2.0-or-later
// The managed Show Applications grid of the Classroom student session
// (plan §2.1). The grid lists only root-written entries of the broker's grid
// directory that the current desktop policy allows; every activation either
// focuses a running app (normal window activation starts nothing) or asks the
// broker for grid_launch. Entries carry Exec= that starts nothing, so a path
// this module misses still cannot start an app; native Mutter keeps gating
// input and hides anything it does not admit. Focus follows the current
// policy first (Logic.routeActivation): a running app the policy no longer
// allows is never focused, also before Mutter hides its windows.
//
// GNOME Shell 50.2 hooks (pinned nixpkgs 74cc63f702f7):
//  - misc/parentalControlsManager.js getDefault().shouldShowApp: the filter
//    AppDisplay._loadApps, FolderView and AppSearchProvider all apply;
//    'app-filter-changed' redisplays the grid.
//  - appDisplay.js AppSearchProvider.prototype.getInitialResultSet (also used
//    by getSubsearchResultSet): drops SystemActions results.
//  - appDisplay.js AppIcon.prototype.activate: grid and app search results.
//  - Shell.App.prototype.{activate,activate_full,open_new_window,launch,
//    launch_action}: Dash to Dock 105 DockAbstractAppIcon.activate and its
//    menus call these.
//  - Meta.Window.prototype.{activate,activate_with_workspace} and
//    Meta.Workspace.prototype.activate_with_focus: main.js activateWindow,
//    which Dash to Dock's window cycling (the student dock's click action)
//    calls for a running app outside the overview.
//  - appDisplay.js AppDisplay.prototype.addFolderDialog: folder dialogs.
//  - overview.js Overview._animateVisible(state): every show and re-show is
//    forced to ControlsState.APP_GRID; overviewControls.js
//    ControlsManager._stateAdjustment: a visible overview headed anywhere but
//    APP_GRID (Show Apps toggled off, gestures, the login overview, which
//    Dash to Dock may leave open in HIDDEN) hides instead;
//    _workspacesDisplay and _thumbnailsBox stay hidden.
//  - layout.js 'startup-complete': students land on their desktop. GNOME
//    Shell starts its login overview before extensions are enabled, so
//    Dash to Dock's disable-overview-on-startup often comes too late; the
//    overview it leaves open closes when startup completes.
import Clutter from 'gi://Clutter';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import Meta from 'gi://Meta';
import Shell from 'gi://Shell';

import * as AppDisplay from 'resource:///org/gnome/shell/ui/appDisplay.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as ParentalControlsManager from 'resource:///org/gnome/shell/misc/parentalControlsManager.js';

import {Overrides, showToast} from './input.js';
import * as Logic from './logic.js';

export class ClassroomGrid {
    constructor({input, broker, uid}) {
        this._input = input;
        this._broker = broker;
        this._uid = uid;
        this._policy = null;
        this._pending = new Set();
        this._overrides = new Overrides();
        this._signals = [];
        this._idle = 0;
        this._waits = new Map();
    }

    enable() {
        const self = this;
        const manager = ParentalControlsManager.getDefault();
        this._manager = manager;
        this._overrides.override(manager, 'shouldShowApp', original => function (appInfo) {
            return original.call(this, appInfo) && self.gridAppId(appInfo) !== null;
        });
        this._overrides.override(AppDisplay.AppSearchProvider.prototype, 'getInitialResultSet',
            original => async function (terms, cancellable) {
                const results = await original.call(this, terms, cancellable);
                return results.filter(id => self._gridDesktopId(id));
            });

        this._overrides.override(AppDisplay.AppIcon.prototype, 'activate', () => function (button) {
            self._activateIcon(this, button);
        });
        const appProto = Shell.App.prototype;
        this._focusApp = this._overrides.override(appProto, 'activate', original => function () {
            self._activateApp(this, () => original.call(this));
        });
        this._overrides.override(appProto, 'activate_full', original => function (workspace, timestamp) {
            self._activateApp(this, () => original.call(this, workspace, timestamp));
        });
        // Never a second instance: a running app is focused, a stopped one
        // goes through the broker.
        this._overrides.override(appProto, 'open_new_window', () => function () {
            self._activateApp(this, null);
        });
        this._overrides.override(appProto, 'launch', () => function () {
            self._activateApp(this, null);
            return true;
        });
        this._overrides.override(appProto, 'launch_action', () => function () {
            self._activateApp(this, null);
        });
        // Window activation from JS (Main.activateWindow): the policy first.
        for (const name of ['activate', 'activate_with_workspace']) {
            this._overrides.override(Meta.Window.prototype, name, original => function (...args) {
                return self._mayFocusWindow(this) ? original.call(this, ...args) : undefined;
            });
        }
        this._overrides.override(Meta.Workspace.prototype, 'activate_with_focus', original => function (window, ...args) {
            return self._mayFocusWindow(window) ? original.call(this, window, ...args) : undefined;
        });

        this._overrides.override(AppDisplay.AppDisplay.prototype, 'addFolderDialog', original => function (dialog) {
            original.call(this, dialog);
            self._input.name(dialog, 'folderDialog');
            self._input.name(dialog._editButton, 'folderRename');
        });

        this._enableOverview();
        manager.emit('app-filter-changed');
    }

    _enableOverview() {
        const overview = Main.overview;
        const controls = overview._overview?.controls;
        if (!controls?._stateAdjustment || !controls.appDisplay || !overview.searchEntry)
            throw new Error('classroom overview hooks missing');
        this._overrides.override(overview, '_animateVisible', original => function () {
            return original.call(this, Logic.OverviewState.APP_GRID);
        });
        this._connect(controls._stateAdjustment, 'notify::value', () => this._queue('state'));
        for (const actor of [controls._workspacesDisplay, controls._thumbnailsBox]) {
            if (!actor)
                continue;
            this._connect(actor, 'notify::visible', () => actor.visible && actor.hide());
            actor.hide();
        }
        this._hidden = [controls._workspacesDisplay, controls._thumbnailsBox].filter(Boolean);
        this._connect(overview, 'showing', () => this._queue('focus'));
        this._connect(overview, 'shown', () => this._queue('focus'));
        this._connect(global.stage, 'notify::key-focus', () => this._queue('focus'));
        // Escape in an empty search entry or in the grid (Shell 51 focuses
        // the grid when it opens) closes the grid (keyboard users). On the
        // stage, which captures every event first: Shell 51's search
        // controller handles Escape in a capture-phase action on the entry
        // itself, before the entry's captured-event (and only reactive
        // actors, not the entry's bin, see events).
        this._connect(global.stage, 'captured-event', (_stage, event) => {
            const entry = overview.searchEntry;
            const focus = global.stage.key_focus;
            if (event.type() === Clutter.EventType.KEY_PRESS &&
                event.get_key_symbol() === Clutter.KEY_Escape && overview.visible && focus &&
                ((entry.contains(focus) && entry.get_text() === '') || controls.appDisplay.contains(focus))) {
                overview.hide();
                return Clutter.EVENT_STOP;
            }
            return Clutter.EVENT_PROPAGATE;
        });
        this._state = controls._stateAdjustment;
        // Never hide during the Shell's startup animation: ControlsManager's
        // runStartupAnimation() then waits forever for an allocation, so
        // 'startup-complete' never fires (and Dash to Dock never shows its
        // dock). Enforce the app grid once startup is complete instead.
        if (Main.layoutManager._startingUp)
            this._connect(Main.layoutManager, 'startup-complete', () => this._queue('login'));
        this._queue('login');
    }

    _connect(object, signal, callback) {
        const id = object.connect(signal, (...args) => {
            try {
                return callback(...args);
            } catch (error) {
                console.error(`classroom companion: ${signal}: ${error}`);
                return Clutter.EVENT_PROPAGATE;
            }
        });
        this._signals.push([object, id]);
    }

    // Work deferred out of signal emission (state transitions, key focus).
    _queue(kind) {
        (this._work ??= new Set()).add(kind);
        if (this._idle)
            return;
        this._idle = GLib.idle_add(GLib.PRIORITY_DEFAULT, () => {
            this._idle = 0;
            const work = this._work;
            this._work = new Set();
            if (work.has('state') || work.has('login'))
                this._enforceAppGrid(work.has('login'));
            if (work.has('focus'))
                this._focusSearch();
            return GLib.SOURCE_REMOVE;
        });
    }

    _enforceAppGrid(login = false) {
        if (Main.layoutManager._startingUp)
            return;
        const {finalState} = this._state.getStateTransitionParams();
        if (Logic.overviewAction({visibleTarget: Main.overview.visibleTarget, finalState}) !== 'hide')
            return;
        if (login)
            console.log(`classroom companion: closed the overview open at sign-in (state ${finalState})`);
        Main.overview.hide();
    }

    // Typing searches and Escape closes: Mutter admits keys only for a named
    // key focus, so an overview without focus would ignore the keyboard.
    _focusSearch() {
        if (Main.overview.visibleTarget && !global.stage.key_focus && Main.modalCount <= 1)
            Main.overview.searchEntry.grab_key_focus();
    }

    setPolicy(policy) {
        const changed = !Logic.sameAllowedSet(this._policy, policy) || !this._policy !== !policy;
        this._policy = policy;
        if (changed)
            this._manager?.emit('app-filter-changed');
    }

    get policy() {
        return this._policy;
    }

    _gridEntry(appInfo) {
        if (!(appInfo instanceof Gio.DesktopAppInfo))
            return null;
        return {filename: appInfo.get_filename(), appId: appInfo.get_string(Logic.APP_KEY), uid: this._uid};
    }

    // The Classroom app id of a grid entry that the current policy allows.
    gridAppId(appInfo) {
        const entry = this._gridEntry(appInfo);
        return entry && Logic.gridEntryShown(entry, this._policy) ? Logic.gridEntryAppId(entry) : null;
    }

    // The Classroom app id of a grid entry, whatever the policy says: a
    // running app keeps the entry it was matched to after the policy (and
    // the grid directory) dropped it, and routeActivation must refuse it.
    entryAppId(appInfo) {
        const entry = this._gridEntry(appInfo);
        return entry ? Logic.gridEntryAppId(entry) : null;
    }

    _gridDesktopId(desktopId) {
        if (typeof desktopId !== 'string' || !desktopId.endsWith('.desktop'))
            return false;
        const app = Shell.AppSystem.get_default().lookup_app(desktopId);
        return !!app && this.gridAppId(app.get_app_info()) !== null;
    }

    // App ids the Shell grid model shows: installed entries passing the same
    // filter AppDisplay uses (readiness evidence only).
    renderedAppIds() {
        const ids = [];
        for (const info of Shell.AppSystem.get_default().get_installed()) {
            const id = this._manager?.shouldShowApp(info) ? this.gridAppId(info) : null;
            if (id)
                ids.push(id);
        }
        return ids;
    }

    _activateIcon(icon, _button) {
        const app = icon.app;
        const appId = this.entryAppId(app?.get_app_info());
        const route = Logic.routeActivation({state: app?.state, appId, policy: this._policy});
        if (route.action === 'focus') {
            this._focusApp.call(app);
            Main.overview.hide();
        } else if (route.action === 'launch') {
            this._launch(appId, icon);
        } else if (route.action === 'refuse') {
            this._refused(route.reason, icon, app?.state);
        }
    }

    _activateApp(app, focus) {
        const appId = this.entryAppId(app.get_app_info());
        const route = Logic.routeActivation({state: app.state, appId, policy: this._policy});
        if (route.action === 'focus')
            (focus ?? (() => this._focusApp.call(app)))();
        else if (route.action === 'launch')
            this._launch(appId, null);
        else if (route.action === 'refuse')
            this._refused(route.reason, null, app.state);
    }

    // A running window's app, routed like a dock click on its icon. Windows
    // GNOME Shell matched to no grid entry are left to Mutter's admission.
    _mayFocusWindow(window) {
        const app = window ? Shell.WindowTracker.get_default().get_window_app(window) : null;
        const route = Logic.routeActivation({state: Logic.AppState.RUNNING,
            appId: this.entryAppId(app?.get_app_info()), policy: this._policy});
        if (route.action === 'focus')
            return true;
        this._refused(route.reason, null, Logic.AppState.RUNNING);
        return false;
    }

    // One click, one grid_launch; a "not now" answer (a concurrent commit, a
    // busy broker, a policy read a moment too early) is asked again by
    // itself, rebuilt from the current policy, within about 2 s
    // (Logic.launchRetryDelay), before any label appears.
    async _launch(appId, icon) {
        if (!Logic.gridLaunchRequest(this._policy, appId) || this._pending.has(appId))
            return;
        this._pending.add(appId);
        let reply;
        const started = GLib.get_monotonic_time();
        try {
            for (let attempt = 0; ; attempt++) {
                if (!this._manager)
                    return;
                const request = this._policy?.allowedAppIds.includes(appId)
                    ? Logic.gridLaunchRequest(this._policy, appId) : null;
                if (!request) {
                    reply = {accepted: false, reason: this._policy ? 'app_not_allowed' : 'classroom_policy_unavailable'};
                    break;
                }
                try {
                    reply = Logic.parseAcceptedReply(await this._broker.request(request));
                } catch {
                    reply = {accepted: false, reason: 'classroom_broker_unavailable'};
                }
                const elapsedMs = (GLib.get_monotonic_time() - started) / 1000;
                const delay = Logic.launchRetryDelay(reply, attempt, elapsedMs);
                if (delay === null)
                    break;
                console.warn(`classroom companion: grid launch of ${appId} asked again after ${reply.reason}`);
                if (!await this._wait(delay))
                    return;
            }
        } finally {
            this._pending.delete(appId);
        }
        if (!this._manager)
            return;
        if (reply.accepted) {
            if (icon?.mapped)
                icon.animateLaunch?.();
            Main.overview.hide();
        } else {
            this._refused(reply.reason, icon);
        }
    }

    // Resolves true after `ms`, or false at once when the companion is disabled.
    _wait(ms) {
        return new Promise(resolve => {
            if (!this._manager) {
                resolve(false);
                return;
            }
            const id = GLib.timeout_add(GLib.PRIORITY_DEFAULT, ms, () => {
                this._waits.delete(id);
                resolve(true);
                return GLib.SOURCE_REMOVE;
            });
            this._waits.set(id, resolve);
        });
    }

    _refused(reason, icon, state = null) {
        // Reason codes only (bounded by parseAcceptedReply): journal evidence.
        const kind = state === Logic.AppState.RUNNING ? 'activation' : 'grid launch';
        console.warn(`classroom companion: ${kind} refused: ${reason}`);
        const locale = Logic.localeOf(this._policy?.status, GLib.get_language_names());
        showToast(Logic.refusalLabel(reason, locale), icon?.mapped ? icon : null);
    }

    disable() {
        if (this._idle)
            GLib.source_remove(this._idle);
        this._idle = 0;
        for (const [id, resolve] of this._waits) {
            GLib.source_remove(id);
            resolve(false);
        }
        this._waits.clear();
        for (const [object, id] of this._signals)
            object.disconnect(id);
        this._signals = [];
        this._overrides.clear();
        for (const actor of this._hidden ?? [])
            actor.show();
        this._hidden = [];
        Main.overview._overview?.controls?._updateThumbnailsBox?.();
        this._manager?.emit('app-filter-changed');
        this._manager = null;
        this._policy = null;
    }
}
