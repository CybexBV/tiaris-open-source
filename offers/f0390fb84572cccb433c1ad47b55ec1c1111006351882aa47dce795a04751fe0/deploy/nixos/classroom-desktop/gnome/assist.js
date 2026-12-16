// SPDX-License-Identifier: GPL-2.0-or-later
import * as Logic from './assist-logic.js';
import {AssistPrompt} from './assist-prompt.js';

export function classroomAssist(extension, version, input) {
    return new AssistPrompt(Logic, extension, version, (actor, role) => input.nameAssistSurface(actor, role));
}
