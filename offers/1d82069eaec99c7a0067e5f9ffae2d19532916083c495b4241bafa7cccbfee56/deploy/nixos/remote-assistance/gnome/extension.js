// SPDX-License-Identifier: GPL-2.0-or-later
import GLib from 'gi://GLib';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

import * as Logic from './logic.js';
import {AssistPrompt} from './prompt.js';

export default class AssistPromptExtension extends Extension {
    enable() {
        if (GLib.getenv('TIARIS_CLASSROOM_SESSION') === '1')
            return;
        this._prompt = new AssistPrompt(Logic, this.uuid, this.metadata.version, (actor, role) => {
            actor.name = role === 'assistPrompt' ? 'tiaris-assist-prompt' : 'tiaris-assist-banner';
            return true;
        });
        this._prompt.enable();
    }

    disable() {
        this._prompt?.disable();
        this._prompt = null;
    }
}
