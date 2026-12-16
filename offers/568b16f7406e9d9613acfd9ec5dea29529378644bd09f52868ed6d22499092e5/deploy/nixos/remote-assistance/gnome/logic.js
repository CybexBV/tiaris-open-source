// SPDX-License-Identifier: GPL-2.0-or-later
// Wire format and display rules shared by the two GNOME Shell extensions.
export const SOCKET_PATH = '/run/tiaris-agent/assist-prompt.sock';
export const ENABLED_MARKER = '/etc/tiaris/remote-assistance/enabled';
export const EXTENSION = 'assist-prompt@tiaris.com';
export const POLL_INTERVAL_MS = 500;
export const FRAME_DEADLINE_MS = 2000;
export const FRAME_MAX_BYTES = 16_384;
export const ALLOW_AFTER_MS = 1500;
// The full prompt window. A teacher's prompt near the lesson end is shorter.
export const PROMPT_MAX_MS = 60_000;

const HEADER_BYTES = 4;
const LITTLE_ENDIAN = new Uint8Array(new Uint16Array([1]).buffer)[0] === 1;
const UUID = /^[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}$/i;
const isId = value => typeof value === 'string' && UUID.test(value);
const isObject = value => value !== null && typeof value === 'object' && !Array.isArray(value);

export function encodeFrame(message) {
    const body = new TextEncoder().encode(JSON.stringify(message));
    if (body.length === 0 || body.length > FRAME_MAX_BYTES)
        throw new Error('assist_frame_size');
    const bytes = new Uint8Array(HEADER_BYTES + body.length);
    new DataView(bytes.buffer).setUint32(0, body.length, LITTLE_ENDIAN);
    bytes.set(body, HEADER_BYTES);
    return bytes;
}

export function decodeFrame(bytes) {
    if (bytes.length < HEADER_BYTES)
        return {};
    const size = new DataView(bytes.buffer, bytes.byteOffset).getUint32(0, LITTLE_ENDIAN);
    if (size === 0 || size > FRAME_MAX_BYTES || bytes.length > HEADER_BYTES + size)
        return {error: 'assist_frame_size'};
    if (bytes.length < HEADER_BYTES + size)
        return {};
    try {
        const value = JSON.parse(new TextDecoder('utf-8', {fatal: true}).decode(bytes.subarray(HEADER_BYTES)));
        if (isObject(value))
            return {complete: true, value};
    } catch {}
    return {error: 'assist_frame_json'};
}

// `version` is the extension's metadata.json version, sent as the number it is.
export function pollMessage(extension, version, locale, view) {
    return {type: 'assist_poll', protocol: 1, extension, version, locale, showing: viewIdentity(view)};
}

export function viewIdentity(view) {
    if (view === null)
        return null;
    const {kind, prompt_id, session_id} = view;
    return {kind, id: kind === 'prompt' ? prompt_id : session_id};
}

export function parseView(reply) {
    if (reply?.type !== 'assist_view')
        return undefined;
    const {view} = reply;
    if (view === null)
        return null;
    if (!isObject(view) || view.mode !== 'look' ||
        !['it', 'teacher'].includes(view.requester_role) ||
        typeof view.requester_name !== 'string' || view.requester_name.trim().length === 0)
        return undefined;
    if (view.kind === 'banner' && isId(view.session_id) && view.stop_only === true)
        return view;
    if (view.kind === 'prompt' && isId(view.prompt_id) && view.allow_after_ms === ALLOW_AFTER_MS &&
        Number.isInteger(view.expires_in_ms) && view.expires_in_ms >= 1 && view.expires_in_ms <= PROMPT_MAX_MS)
        return view;
    return undefined;
}

export function promptCanAllow(now, allowAt, expiresAt) {
    return allowAt !== null && now >= allowAt && now < expiresAt;
}

export function answerClosesPrompt(reply) {
    return reply?.type === 'ok' || (reply?.type === 'error' &&
        ['expired', 'unknown_prompt'].includes(reply.code));
}

export function shellLocale(language) {
    return /^nl(?:[_.@-]|$)/i.test(language ?? '') ? 'nl' : 'en';
}

export function copy(view, locale) {
    const name = view.requester_name;
    const dutch = locale === 'nl';
    if (view.kind === 'banner') {
        return dutch
            ? {heading: `${name} kijkt mee op je scherm`, stop: 'Stoppen'}
            : {heading: `${name} is looking at your screen`, stop: 'Stop'};
    }
    const teacher = view.requester_role === 'teacher';
    if (dutch) {
        return {
            heading: teacher
                ? `${name} (docent) wil meekijken op je scherm.`
                : `${name} (IT) wil je scherm bekijken.`,
            detail: 'Diegene ziet alles op je scherm tot je op Stoppen drukt en kan je computer niet bedienen.',
            refuse: 'Niet toestaan',
            allow: 'Toestaan',
        };
    }
    return {
        heading: teacher
            ? `${name} (teacher) wants to look at your screen.`
            : `${name} (IT) wants to see your screen.`,
        detail: 'They see everything on your screen until you press Stop. They cannot use your computer.',
        refuse: "Don't allow",
        allow: 'Allow',
    };
}
