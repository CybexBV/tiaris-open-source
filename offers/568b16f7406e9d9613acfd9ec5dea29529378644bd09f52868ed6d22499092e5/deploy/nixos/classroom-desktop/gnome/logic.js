// SPDX-License-Identifier: GPL-2.0-or-later
// Pure rules of the Classroom Shell companion. No gi:// imports, so
// `node --test deploy/nixos/classroom-desktop/gnome/tests/` covers them.
// Authority stays with the root broker and native Mutter; nothing here grants
// anything, it only decides what the student session asks for and shows.

export const ALLOW_NAME = 'tiaris-classroom-allow';
export const DENY_NAME = 'tiaris-classroom-deny';
export const SOCKET_PATH = '/run/tiaris-classroom/session.sock';
export const APP_KEY = 'X-Tiaris-Classroom-App';
export const POLICY_MAX_BYTES = 64 * 1024;
export const FRAME_MAX_BYTES = 64 * 1024;
export const POLICY_INTERVAL_MS = 500;
export const OBSERVATION_INTERVAL_MS = 1000;
// Mirrors protocol::classroom_catalogue::CLASSROOM_GRID_APPS_MAX (agent
// `effective_app_ids` sets never reach it). A longer grid is trimmed, never
// refused: refusing would leave students no grid and no launches at all.
export const MAX_GRID_APPS = 256;
// The agent's PAUSED_APPS_MAX; a longer list is trimmed too.
export const MAX_PAUSED_APPS = 20;
export const STATUS_STATES = Object.freeze(['baseline', 'lesson', 'hold', 'blocked']);
// Policy `top_bar_controls`, in display order. Anything else in the top bar
// (Power, Settings, network, Bluetooth, notifications) never takes input.
export const TOP_BAR_CONTROLS = Object.freeze(['calendar', 'volume', 'brightness']);
// overviewControls.js ControlsState and Shell.AppState of GNOME Shell 50.
export const OverviewState = Object.freeze({HIDDEN: 0, WINDOW_PICKER: 1, APP_GRID: 2});
export const AppState = Object.freeze({STOPPED: 0, STARTING: 1, RUNNING: 2});

const DIGEST = /^[0-9a-f]{64}$/;
const LOCALE = /^[A-Za-z]{2,3}(?:[_-][A-Za-z0-9]{1,8})*$/;
const VERSION = /^[0-9.]{1,32}$/;
// The broker's reason codes (agent `diagnostics::rejection_reason`), e.g.
// remote_x11_forbidden.
const REASON = /^[a-z0-9_]{1,96}$/;

export function policyPath(uid) {
    return `/run/tiaris-classroom/desktop-${uid}.json`;
}

export function gridApplicationsDir(uid) {
    return `/run/tiaris-classroom/grid/${uid}/share/applications/`;
}

// Mirrors protocol::classroom_catalogue::valid_classroom_app_id.
export function validAppId(value) {
    return typeof value === 'string' && value.length > 0 && value.length <= 64 &&
        /^[a-z0-9][a-z0-9._-]*$/.test(value);
}

function isObject(value) {
    return value !== null && typeof value === 'object' && !Array.isArray(value);
}

function count(value) {
    return Number.isSafeInteger(value) && value >= 0;
}

// Display text only: no control characters, bounded by code points.
export function cleanText(value, max) {
    if (typeof value !== 'string')
        return null;
    // eslint-disable-next-line no-control-regex
    const text = [...value.replace(/[\u0000-\u001f\u007f-\u009f\u2028\u2029]/g, ' ').trim()];
    if (text.length === 0)
        return null;
    return text.slice(0, max).join('');
}

function parseStatus(value) {
    if (!isObject(value) || !STATUS_STATES.includes(value.state))
        return null;
    if (typeof value.locale !== 'string' || value.locale.length > 35 || !LOCALE.test(value.locale))
        return null;
    // Names are display text: one the companion cannot show is left out
    // (the item then reads "Lesson"), never a reason to drop the policy.
    const status = {
        state: value.state,
        locale: value.locale,
        lessonName: cleanText(value.lesson_name, 120),
        endsAtUnixMs: null,
        pausedApps: [],
    };
    if (value.ends_at_unix_ms !== undefined && value.ends_at_unix_ms !== null) {
        if (!Number.isSafeInteger(value.ends_at_unix_ms) || value.ends_at_unix_ms <= 0)
            return null;
        status.endsAtUnixMs = value.ends_at_unix_ms;
    }
    if (Array.isArray(value.paused_apps)) {
        for (const app of value.paused_apps) {
            const name = isObject(app) ? cleanText(app.name, 80) : null;
            if (status.pausedApps.length < MAX_PAUSED_APPS && name !== null && validAppId(app.app_id))
                status.pausedApps.push({appId: app.app_id, name});
        }
    }
    return status;
}

// Desktop policy file schema 2 (plan §3.5). Unknown members are ignored; the
// fields the companion relies on must be present and well formed, otherwise
// the companion behaves as if there were no policy (no launches, no grid).
// Length is never such a fault: a grid longer than MAX_GRID_APPS keeps its
// first MAX_GRID_APPS apps (the broker sorts them) and says how many it had
// (`gridTrimmedFrom`), and display text the companion cannot show is left
// out.
export function parseDesktopPolicy(input, uid) {
    let value = input;
    if (typeof input === 'string') {
        if (input.length > POLICY_MAX_BYTES)
            return {error: 'policy_too_large'};
        try {
            value = JSON.parse(input);
        } catch {
            return {error: 'policy_invalid_json'};
        }
    }
    if (!isObject(value))
        return {error: 'policy_not_object'};
    if (value.schema_version !== 2)
        return {error: 'policy_schema_unsupported'};
    if (!Number.isSafeInteger(uid) || value.uid !== uid)
        return {error: 'policy_uid_mismatch'};
    if (value.active !== true)
        return {error: 'policy_inactive'};
    if (!count(value.generation) || !count(value.policy_revision))
        return {error: 'policy_revision_invalid'};
    const grid = value.managed_grid;
    if (!isObject(grid) || !Array.isArray(grid.allowed_app_ids) ||
        !grid.allowed_app_ids.every(validAppId) ||
        new Set(grid.allowed_app_ids).size !== grid.allowed_app_ids.length ||
        typeof grid.grid_digest !== 'string' || !DIGEST.test(grid.grid_digest))
        return {error: 'policy_grid_invalid'};
    const status = parseStatus(value.status);
    if (!status)
        return {error: 'policy_status_invalid'};
    const policy = {
        uid,
        generation: value.generation,
        policyRevision: value.policy_revision,
        allowedAppIds: grid.allowed_app_ids.slice(0, MAX_GRID_APPS),
        gridDigest: grid.grid_digest,
        status,
        topBarControls: topBarControls(value.top_bar_controls),
    };
    if (grid.allowed_app_ids.length > MAX_GRID_APPS)
        policy.gridTrimmedFrom = grid.allowed_app_ids.length;
    return {policy};
}

// The top-bar controls the broker allows, in display order. Missing,
// malformed or unknown entries allow nothing (fail closed).
export function topBarControls(value) {
    return Array.isArray(value) ? TOP_BAR_CONTROLS.filter(control => value.includes(control)) : [];
}

export function samePolicy(a, b) {
    return JSON.stringify(a ?? null) === JSON.stringify(b ?? null);
}

export function sameAllowedSet(a, b) {
    const left = [...a?.allowedAppIds ?? []].sort();
    const right = [...b?.allowedAppIds ?? []].sort();
    return left.length === right.length && left.every((id, index) => id === right[index]);
}

// A grid entry is a root-written desktop file directly inside the student's
// grid directory that names its Classroom app.
export function gridEntryAppId({filename, appId, uid}) {
    const dir = gridApplicationsDir(uid);
    if (typeof filename !== 'string' || !filename.startsWith(dir))
        return null;
    const rest = filename.slice(dir.length);
    if (!rest.endsWith('.desktop') || rest.includes('/') || rest.startsWith('.'))
        return null;
    return validAppId(appId) ? appId : null;
}

export function gridEntryShown(entry, policy) {
    const appId = gridEntryAppId(entry);
    return appId !== null && !!policy && policy.allowedAppIds.includes(appId);
}

// Grid, search, dock and window activations (plan §2.1). `appId` is the app
// of the activated entry's grid desktop file, whatever the policy says (null
// when it has none). The current policy decides first: without a policy, or
// for a grid app it does not allow, nothing is focused or started, also while
// the app still runs (a narrowed policy can reach the companion before Mutter
// hides the app's windows; Mutter's admission stays the backstop). An allowed
// running app is focused by normal window activation, which starts nothing;
// a stopped one is a broker grid_launch, never a local exec. A running app
// GNOME Shell matched to no grid entry (a window-backed app) has no app ID
// here, so only Mutter's admission decides whether its window takes focus.
export function routeActivation({state, appId, policy}) {
    if (!policy)
        return {action: 'refuse', reason: 'classroom_policy_unavailable'};
    if (appId === null || appId === undefined) {
        if (state === AppState.RUNNING)
            return {action: 'focus'};
        return state === AppState.STARTING ? {action: 'ignore'} : {action: 'refuse', reason: 'not_a_grid_app'};
    }
    if (!validAppId(appId))
        return {action: 'refuse', reason: 'not_a_grid_app'};
    if (!policy.allowedAppIds.includes(appId))
        return {action: 'refuse', reason: 'app_not_allowed'};
    if (state === AppState.RUNNING)
        return {action: 'focus'};
    if (state === AppState.STARTING)
        return {action: 'ignore'};
    return {action: 'launch'};
}

export function gridLaunchRequest(policy, appId) {
    if (!policy || !validAppId(appId))
        return null;
    return {type: 'grid_launch', app_id: appId, generation: policy.generation, policy_revision: policy.policyRevision};
}

export function shellSessionActionRequest(action) {
    if (action !== 'lock' && action !== 'logout')
        return null;
    return {type: 'shell_session_action', action};
}

function cleanReason(value) {
    return typeof value === 'string' && REASON.test(value) ? value : 'classroom_broker_unavailable';
}

// `{accepted:true}`, `{accepted:false, reason}` or the broker's error reply
// `{authority:null, error}`.
export function parseAcceptedReply(value) {
    if (isObject(value) && value.accepted === true)
        return {accepted: true};
    if (isObject(value)) {
        const reply = {accepted: false, reason: cleanReason(value.reason ?? value.error)};
        // A busy broker says when to ask again (`retry_after_ms`).
        if (Number.isInteger(value.retry_after_ms) && value.retry_after_ms >= 0)
            reply.retryAfterMs = Math.min(value.retry_after_ms, 10000);
        return reply;
    }
    return {accepted: false, reason: 'classroom_broker_unavailable'};
}

// Readiness evidence only (plan §3.4); never authority.
export function gridObservation({policy, renderedAppIds, overviewVisible, extensionVersion}) {
    if (!policy || typeof extensionVersion !== 'string' || !VERSION.test(extensionVersion))
        return null;
    const ids = [...new Set((renderedAppIds ?? []).filter(validAppId))].sort().slice(0, MAX_GRID_APPS);
    return {
        type: 'grid_observation',
        schema: 1,
        extension_version: extensionVersion,
        generation: policy.generation,
        policy_revision: policy.policyRevision,
        grid_digest: policy.gridDigest,
        rendered_app_ids: ids,
        overview_visible: !!overviewVisible,
    };
}

export function observationDue(previous, next, elapsedMs) {
    if (!next)
        return false;
    return !previous || JSON.stringify(previous) !== JSON.stringify(next) ||
        elapsedMs >= OBSERVATION_INTERVAL_MS - 100;
}

// The overview is the app grid only. A visible overview headed anywhere
// else closes: the window picker (with its workspace previews), and an
// overview left open in the HIDDEN state. Dash to Dock's
// disable-overview-on-startup does that when it enables after GNOME Shell
// has already started its login overview: students saw an empty overview
// with only a search box instead of their desktop.
export function overviewAction({visibleTarget, finalState}) {
    return visibleTarget && finalState !== OverviewState.APP_GRID ? 'hide' : null;
}

// Broker answers that mean "not now" rather than "not allowed": a
// concurrent commit, a busy broker (its connection limit, or a request that
// ran out of its preparation time), enforcement still catching up with a
// policy change, a policy the companion had not read yet. The companion asks
// again by itself (rebuilt from the current policy) and shows a label only
// when the last answer still refuses. Students never see a busy broker.
const RETRY_REASONS = new Set([
    'classroom_authority_changed_retry',
    'classroom_broker_overloaded',
    'classroom_authentication_timeout',
    'authority_commit_in_progress',
    'classroom_application_enforcement_pending',
    'grid_policy_changed',
    'classroom_broker_unavailable',
]);
// The launch helper's rule (agent `app_launch/finalize.rs`): at most four
// retries, each after a short random pause that honours the broker's
// `retry_after_ms` up to 250 ms, none past a deadline. The companion's pauses
// grow a little (enforcement may need about a second to confirm a changed
// policy) and its deadline is 2 s after the click.
export const LAUNCH_RETRIES = 4;
export const LAUNCH_RETRY_WINDOW_MS = 2000;
export const LAUNCH_RETRY_BASE_MS = Object.freeze([150, 300, 450, 600]);
export const LAUNCH_RETRY_JITTER_MS = 100;

// Milliseconds before attempt `attempt + 1` of a grid launch that started
// `elapsedMs` ago, or null when the answer is final. `random` returns [0, 1).
export function launchRetryDelay(reply, attempt, elapsedMs = 0, random = Math.random) {
    if (!reply || reply.accepted || !RETRY_REASONS.has(reply.reason) || !(attempt < LAUNCH_RETRIES))
        return null;
    const jitter = Math.floor(Math.min(Math.max(random(), 0), 0.999) * LAUNCH_RETRY_JITTER_MS);
    const delay = Math.max(Math.min(reply.retryAfterMs ?? 0, 250), LAUNCH_RETRY_BASE_MS[attempt]) + jitter;
    return elapsedMs + delay <= LAUNCH_RETRY_WINDOW_MS ? delay : null;
}

// Shell actor names (plan §2.2). Mutter admits Shell input only below an
// allow-named actor with no deny-named actor in between.
export const ROLE_NAMES = Object.freeze({
    showAppsButton: ALLOW_NAME,
    dockAppIcons: ALLOW_NAME,
    appDisplay: ALLOW_NAME,
    folderDialog: ALLOW_NAME,
    folderRename: DENY_NAME,
    searchEntry: ALLOW_NAME,
    appSearchResults: ALLOW_NAME,
    statusItem: ALLOW_NAME,
    statusMenu: ALLOW_NAME,
    signOutDialog: ALLOW_NAME,
    assistPrompt: ALLOW_NAME,
    assistBanner: ALLOW_NAME,
    // The Shell's clock and system-icon buttons while their control is on,
    // and the companion's own menus that open in place of the Shell's.
    clockButton: ALLOW_NAME,
    clockMenu: ALLOW_NAME,
    systemButton: ALLOW_NAME,
    systemMenu: ALLOW_NAME,
});

export function nameForRole(role) {
    return Object.hasOwn(ROLE_NAMES, role) ? ROLE_NAMES[role] : null;
}

// Never take over a name the Shell or a theme already uses: that actor then
// stays blocked (fail closed) instead of losing its styling.
export function canName(currentName) {
    return currentName === null || currentName === undefined || currentName === '' ||
        currentName === ALLOW_NAME || currentName === DENY_NAME;
}

// The same rule as tiaris_shell_actor_admitted() in mutter-input-filter.h.
// `chain` lists the event target and its ancestors below the stage.
export function admittedByNames(chain) {
    let allowed = false;
    for (const actor of chain) {
        if (actor.name === DENY_NAME)
            return false;
        if (actor.name === ALLOW_NAME && !actor.containsWindowGroup)
            allowed = true;
    }
    return allowed;
}

const COPY = {
    en: {
        classroom: 'Classroom',
        lesson: 'Lesson',
        endsAt: time => `Lesson · ends ${time}`,
        lock: 'Lock',
        signOut: 'Sign out…',
        signOutTitle: 'Sign out?',
        signOutBody: 'You will be signed out of this computer.',
        signOutPausedTitle: 'These paused apps will close. Their unsaved work will be lost.',
        signOutConfirm: 'Sign out',
        cancel: 'Cancel',
        notAvailable: 'Not available right now',
        busy: 'The computer is busy. Try again in a moment.',
        tryAgain: 'Couldn’t open. Try again.',
        actionFailed: 'That didn’t work. Try again.',
        volume: 'Volume',
        brightness: 'Brightness',
    },
    nl: {
        classroom: 'Klaslokaal',
        lesson: 'Les',
        endsAt: time => `Les · eindigt om ${time}`,
        lock: 'Vergrendelen',
        signOut: 'Afmelden…',
        signOutTitle: 'Afmelden?',
        signOutBody: 'Je wordt afgemeld op deze computer.',
        signOutPausedTitle: 'Deze gepauzeerde apps worden gesloten. Niet-opgeslagen werk gaat verloren.',
        signOutConfirm: 'Afmelden',
        cancel: 'Annuleren',
        notAvailable: 'Nu niet beschikbaar',
        busy: 'De computer is even bezig. Probeer het zo opnieuw.',
        tryAgain: 'Openen lukt niet. Probeer het opnieuw.',
        actionFailed: 'Dat lukte niet. Probeer het opnieuw.',
        volume: 'Volume',
        brightness: 'Helderheid',
    },
};

export function localeOf(status, fallbackLanguages = []) {
    const language = status?.locale ?? fallbackLanguages.find(name => typeof name === 'string' && name !== 'C') ?? 'en';
    return language.toLowerCase().startsWith('nl') ? 'nl' : 'en';
}

export function copyFor(locale) {
    return COPY[locale] ?? COPY.en;
}

export function formatClock(unixMs) {
    const date = new Date(unixMs);
    if (Number.isNaN(date.getTime()))
        return null;
    return `${String(date.getHours()).padStart(2, '0')}:${String(date.getMinutes()).padStart(2, '0')}`;
}

// "Lesson · ends 14:30" for a lesson and for an offline hold alike (students
// never see internal state names), "Classroom" otherwise.
export function statusText(status, locale = localeOf(status), formatTime = formatClock) {
    const copy = copyFor(locale);
    if (status?.state === 'lesson' || status?.state === 'hold') {
        const time = status.endsAtUnixMs ? formatTime(status.endsAtUnixMs) : null;
        return time ? copy.endsAt(time) : copy.lesson;
    }
    return copy.classroom;
}

// The Sign out confirmation, laid out like GNOME's own log-out dialog: the
// question, what happens, and (only with paused apps) a warning heading over
// the list of paused apps that will close.
export function signOutCopy(status, locale = localeOf(status)) {
    const copy = copyFor(locale);
    const apps = (status?.pausedApps ?? []).map(app => app.name);
    return {
        title: copy.signOutTitle,
        body: copy.signOutBody,
        pausedTitle: apps.length > 0 ? copy.signOutPausedTitle : null,
        apps,
        confirm: copy.signOutConfirm,
        cancel: copy.cancel,
    };
}

// Short, friendly refusal text; reason codes are never shown.
export function refusalLabel(reason, locale) {
    const copy = copyFor(locale);
    if (typeof reason === 'string' && /(not_allowed|not_permitted|not_a_grid_app|not_installed|unsupported)/.test(reason))
        return copy.notAvailable;
    if (RETRY_REASONS.has(reason))
        return copy.busy;
    return copy.tryAgain;
}

// Broker frames: 4-byte native-endian length, then JSON (classroom/ipc.rs).
const LITTLE_ENDIAN = new Uint8Array(new Uint32Array([1]).buffer)[0] === 1;

export function encodeFrame(value) {
    const body = new TextEncoder().encode(JSON.stringify(value));
    if (body.length === 0 || body.length > FRAME_MAX_BYTES)
        throw new Error('classroom_frame_size');
    const frame = new Uint8Array(4 + body.length);
    new DataView(frame.buffer).setUint32(0, body.length, LITTLE_ENDIAN);
    frame.set(body, 4);
    return frame;
}

export function decodeFrame(bytes) {
    if (bytes.length < 4)
        return {complete: false};
    const size = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength).getUint32(0, LITTLE_ENDIAN);
    if (size === 0 || size > FRAME_MAX_BYTES)
        return {error: 'classroom_frame_size'};
    if (bytes.length < 4 + size)
        return {complete: false};
    if (bytes.length > 4 + size)
        return {error: 'classroom_frame_trailing'};
    try {
        return {complete: true, value: JSON.parse(new TextDecoder().decode(bytes.subarray(4)))};
    } catch {
        return {error: 'classroom_frame_json'};
    }
}
