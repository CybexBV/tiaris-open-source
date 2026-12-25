// SPDX-License-Identifier: GPL-2.0-or-later
// Shell input surfaces of the Classroom student session. Native Mutter admits
// Shell input only below actors named here (plan §2.2); this module names
// exactly the planned surfaces and disables the menus, drag-and-drop and
// Force Quit that could otherwise be reached inside them.
//
// GNOME Shell 50.2 / Dash to Dock 105 hooks (pinned nixpkgs 74cc63f702f7):
//  - popupMenu.js PopupMenu.prototype.open: every app, dock, panel, entry and
//    preview menu; only menus marked by the companion may open. A Shell menu
//    redirected to a companion menu (topbar.js: the clock and system-icon
//    buttons) toggles that menu instead; quickSettings.js QuickSettingsMenu
//    shows its actor before calling it, so a refused menu is hidden again.
//  - dnd.js _Draggable.prototype._gestureRecognized: every drag start
//    (prototype reached through DND.makeDraggable()).
//  - closeDialog.js CloseDialog.prototype._onClose: the Force Quit button.
//  - overview.dash (Dash to Dock's main DockDash) and the uiGroup docks:
//    dash.showAppsButton and dash._box (the running app icons).
//  - overview controls.appDisplay (AppDisplay), overview.searchEntry and the
//    'applications' provider display of searchController._searchResults.
import Clutter from 'gi://Clutter';
import St from 'gi://St';

import * as CloseDialog from 'resource:///org/gnome/shell/ui/closeDialog.js';
import * as DND from 'resource:///org/gnome/shell/ui/dnd.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as PopupMenu from 'resource:///org/gnome/shell/ui/popupMenu.js';

import * as Logic from './logic.js';

export const OWN_MENU = Symbol('tiaris-classroom-menu');
export const REDIRECT = Symbol('tiaris-classroom-redirect');

// Reversible method overrides on prototypes or single objects.
export class Overrides {
    constructor() {
        this._saved = [];
    }

    override(target, name, create) {
        const hadOwn = Object.hasOwn(target, name);
        const previous = target[name];
        if (typeof previous !== 'function')
            throw new Error(`classroom hook missing: ${name}`);
        target[name] = create(previous);
        this._saved.push({target, name, hadOwn, previous});
        return previous;
    }

    clear() {
        for (const {target, name, hadOwn, previous} of this._saved.reverse()) {
            if (hadOwn)
                target[name] = previous;
            else
                delete target[name];
        }
        this._saved = [];
    }
}

let toast = null;

// A short, non-interactive message near `anchor` (or low on the primary
// monitor; none without a monitor). It never receives input.
export function showToast(text, anchor = null) {
    hideToast();
    const monitor = Main.layoutManager.primaryMonitor;
    if (!monitor)
        return;
    const label = new St.Label({
        text,
        reactive: false,
        style: 'background-color: rgba(30, 30, 30, 0.92); color: #ffffff; border-radius: 999px;' +
            ' padding: 8px 16px; font-weight: bold;',
    });
    toast = label;
    Main.layoutManager.uiGroup.add_child(label);
    Main.layoutManager.uiGroup.set_child_above_sibling(label, null);
    const [width, height] = label.get_preferred_size().slice(2);
    let x = monitor.x + (monitor.width - width) / 2;
    let y = monitor.y + monitor.height * 0.75;
    if (anchor?.mapped) {
        const [ax, ay] = anchor.get_transformed_position();
        const [aw] = anchor.get_transformed_size();
        x = ax + (aw - width) / 2;
        y = ay - height - 8;
    }
    label.set_position(
        Math.round(Math.min(Math.max(x, monitor.x + 8), monitor.x + monitor.width - width - 8)),
        Math.round(Math.min(Math.max(y, monitor.y + 8), monitor.y + monitor.height - height - 8)));
    label.ease({
        opacity: 0,
        delay: 2500,
        duration: 400,
        mode: Clutter.AnimationMode.EASE_OUT_QUAD,
        onComplete: () => {
            if (toast === label)
                hideToast();
        },
    });
}

export function hideToast() {
    if (!toast)
        return;
    const label = toast;
    toast = null;
    label.remove_all_transitions();
    label.destroy();
}

export class ClassroomInput {
    constructor() {
        this._overrides = new Overrides();
        this._named = new Map();
        this._redirected = new Set();
    }

    enable() {
        // Menus: none open in the student session except the companion's own.
        this._overrides.override(PopupMenu.PopupMenu.prototype, 'open', open => function (...args) {
            if (this[OWN_MENU] === true)
                return open.apply(this, args);
            // Let the owner restore its state (highlight, dock autohide).
            if (!this.isOpen) {
                this.emit('open-state-changed', false);
                this.actor?.hide();
            }
            const target = this[REDIRECT];
            if (target?.[OWN_MENU] === true)
                target.toggle();
            // Shell 51 subclasses check super.open(): the menu did not open.
            return false;
        });

        // Drag-and-drop: no pinning, reordering, folders or drops.
        const probe = new St.Widget();
        try {
            const draggable = Object.getPrototypeOf(DND.makeDraggable(probe));
            this._overrides.override(draggable, '_gestureRecognized', () => function () {});
        } finally {
            probe.destroy();
        }

        // Defense in depth: the "Not responding" dialog cannot kill (Mutter
        // also refuses meta_window_kill and check-alive-timeout is 0).
        this._overrides.override(CloseDialog.CloseDialog.prototype, '_onClose', () => function () {
            this._onWait();
        });

        this.sweep();
    }

    // Name the planned surfaces. Cheap and idempotent: the extension calls it
    // on every policy tick, because docks and search displays are recreated.
    sweep() {
        // Defense in depth: a menu that holds the Shell grab but is not a
        // named companion surface would leave the student stuck (Mutter
        // admits nothing inside it), so it is closed whatever opened it.
        const grab = global.stage.get_grab_actor();
        const menu = grab?._delegate;
        if (menu instanceof PopupMenu.PopupMenu && menu.isOpen && grab.name !== Logic.ALLOW_NAME)
            menu.close();
        const controls = Main.overview._overview?.controls;
        this.name(controls?.appDisplay, 'appDisplay');
        this.name(Main.overview.searchEntry, 'searchEntry');
        const providers = controls?.searchController?._searchResults?._providers ?? [];
        this.name(providers.find(provider => provider.id === 'applications')?.display, 'appSearchResults');
        const dashes = new Set([Main.overview.dash]);
        for (const child of Main.layoutManager.uiGroup.get_children()) {
            if (child?.dash?.showAppsButton)
                dashes.add(child.dash);
        }
        for (const dash of dashes) {
            if (!dash?.showAppsButton)
                continue;
            this.name(dash.showAppsButton, 'showAppsButton');
            this.name(dash._box, 'dockAppIcons');
        }
    }

    // Only the two managed assistance surfaces receive Mutter's allow name.
    nameAssistSurface(actor, role) {
        return (role === 'assistPrompt' || role === 'assistBanner') && this.name(actor, role);
    }

    // Name `actor` for `role`; refuses the stage, the UI roots and any actor
    // that already carries another name (it then stays blocked).
    name(actor, role) {
        const name = Logic.nameForRole(role);
        if (!actor || !name || !(actor instanceof Clutter.Actor))
            return false;
        if (actor === global.stage || actor === Main.layoutManager.uiGroup ||
            actor === global.window_group || actor.contains(global.window_group))
            return false;
        if (!Logic.canName(actor.name)) {
            if (!this._refused?.has(actor)) {
                (this._refused ??= new WeakSet()).add(actor);
                console.warn(`classroom companion: ${role} keeps its own name, input stays blocked`);
            }
            return false;
        }
        if (!this._named.has(actor)) {
            const destroyId = actor.connect('destroy', () => this._named.delete(actor));
            this._named.set(actor, {previous: actor.name ?? null, destroyId});
        }
        if (actor.name !== name)
            actor.name = name;
        return true;
    }

    // Give `actor` back the name it had before name() (a control turned off).
    unname(actor) {
        const saved = actor && this._named.get(actor);
        if (!saved)
            return;
        actor.disconnect(saved.destroyId);
        actor.name = saved.previous;
        this._named.delete(actor);
    }

    // Mark a companion menu as the only kind of menu that may open.
    ownMenu(menu) {
        menu[OWN_MENU] = true;
    }

    // Opening the Shell menu `menu` toggles the companion menu `target`
    // instead; null removes the redirect.
    redirectMenu(menu, target) {
        if (!menu)
            return;
        if (target) {
            menu[REDIRECT] = target;
            this._redirected.add(menu);
        } else {
            delete menu[REDIRECT];
            this._redirected.delete(menu);
        }
    }

    disable() {
        this._overrides.clear();
        for (const menu of this._redirected)
            delete menu[REDIRECT];
        this._redirected.clear();
        for (const [actor, {previous, destroyId}] of this._named) {
            actor.disconnect(destroyId);
            actor.name = previous;
        }
        this._named.clear();
        this._refused = null;
        hideToast();
    }
}
