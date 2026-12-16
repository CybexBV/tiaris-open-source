/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * tiaris-exam-dock: the student's only launcher in the GNOME Kiosk exam
 * session. It decides nothing. The root broker decides what is allowed and
 * the compositor recognises this program by its unit cgroup and executable,
 * then places it. The dock only renders broker `state`, sends `open`,
 * `a11y` and `handin` requests, shows the countdown and the hand-in receipt
 * and toggles the accessibility keys. Handing in never reads a file here:
 * the root broker copies the exam's Documents folder. It applies the seat's
 * accessibility preset when the broker offers one (`state.a11y.preset`, set
 * by the teacher in Manage) and reports it applied (`a11y_preset`), so the
 * broker offers it again only after a reboot or when the teacher changes it.
 * Before the start it shows the waiting card (the broker has no items then);
 * at the start, once, a welcome card that says how the exam works.
 * The ask-for-help request (`help`) is one fixed signal without text.
 * The website items (`group` "browser") share one Web Browser menu button;
 * an item may name an icon file in the read-only Nix store (`icon_file`),
 * the only file the dock reads besides its own.
 *
 * When something goes wrong the dock stays calm and stays put: the buttons
 * remain visible (greyed while the broker is out of reach) with the last
 * known countdown, and a persistent banner says in plain words what
 * happened, with a short code the student can read to the invigilator
 * (the Console explains every code).
 *
 * It never spawns processes, opens user files, URLs or dialogs, and has no
 * file chooser. Broker protocol: plan §2.5 (u32 little-endian length, then
 * UTF-8 JSON, at most 65,536 bytes).
 *
 * Build with -DTIARIS_DOCK_NO_UI to get only the pure model and protocol
 * code (dock-test/model_test.c includes this file that way).
 */
#include <glib.h>
#include <json-glib/json-glib.h>
#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#define DOCK_FRAME_MAX 65536u
#define DOCK_FINAL_MINUTES 5
#define DOCK_NOTICE_SECONDS 60
#define DOCK_ID_MAX 256
#define DOCK_DEFAULT_HEIGHT 56
/* Failed state polls (about a second apart) before the dock says it lost
 * the exam service: a broker restart, as at the start from the waiting
 * screen, is not a problem to report. */
#define DOCK_LOST_POLLS 3
#define DOCK_SOCKET_PATH "/run/tiaris-exam/broker.sock"

#define DOCK_SEEN_SHOWN_S 120 /* how long "gezien" stays next to the help button */

/* ------------------------------------------------------------------------
 * Strings. Every student-facing string lives here, one table per language.
 * The dock takes the language from the system locale (LANGUAGE, LC_ALL,
 * LC_MESSAGES, LANG: the session sets LANG to i18n.defaultLocale), the same
 * one the exam apps follow, and shows English for any other language and
 * for any entry a table lacks.
 *
 * A new string: add a member to DockStrings and an entry to every table.
 * dock-test/model_test.c fails while a table lacks it or when its printf
 * conversions differ from the English entry's. Keep each conversion (%d,
 * %s) in place; a translation that needs another order may number them
 * (%2$s, %1$d). Plurals have a separate `_one` string for exactly 1. A new
 * language: add a table and a row to dock_languages.
 * ---------------------------------------------------------------------- */
typedef struct {
  const char *window_title, *connecting, *countdown, *countdown_seconds, *countdown_ended, *countdown_unknown;
  const char *countdown_left, *countdown_seconds_left, *countdown_ends, *countdown_up, *countdown_ended_at;
  const char *duration_minutes, *duration_hours, *duration_hours_minutes, *more, *more_menu;
  const char *countdown_name, *warn_many, *warn_one, *extra_many, *extra_one, *end_changed, *ended_announce;
  const char *items_group, *kind_website, *kind_app, *kind_tool, *running, *focused;
  const char *browser_button, *browser_menu, *browser_heading, *start_page, *current_page;
  const char *opening, *err_not_allowed, *err_unavailable, *err_failed, *err_unauthorized;
  const char *err_connection, *err_generic, *a11y_button, *a11y_menu, *shortcut;
  const char *screen_reader, *magnifier, *high_contrast, *large_text, *larger_text;
  const char *screen_reader_failed, *settings_unavailable, *preset_applied;
  const char *end_window_title, *end_time_title, *end_invigilator_title, *end_body;
  const char *hand_in, *hand_in_description, *handing_in, *hand_in_packed, *hand_in_sending;
  const char *handed_in_one, *handed_in_many, *hand_in_not_accepted, *hand_in_failed, *err_too_large, *err_too_many_files;
  const char *waiting_name, *waiting_title, *waiting_left, *waiting_soon, *waiting_hint, *waiting_a11y;
  const char *waiting_countdown, *waiting_countdown_soon;
  const char *welcome_name, *welcome_heading, *welcome_end, *welcome_allowed, *welcome_switch;
  const char *welcome_save_files, *welcome_save_web, *welcome_websites, *welcome_a11y, *welcome_dismiss;
  const char *app_stopped, *server_lost, *code, *dismiss;
  const char *help_button, *help_button_short, *help_sent, *help_undelivered, *help_seen;
  const char *battery, *battery_charging, *battery_low;
} DockStrings;

/* Only `const char *` members: the tables are also read as arrays. */
#define DOCK_STRING_COUNT (sizeof(DockStrings) / sizeof(const char *))
_Static_assert(sizeof(DockStrings) == DOCK_STRING_COUNT * sizeof(const char *), "DockStrings holds only strings");

static const DockStrings dock_strings_en = {
  .window_title = "Exam dock",
  .connecting = "Connecting…",
  /* The accessible text. %s: local end time HH:MM; %s: time left
   * (a duration below, whole minutes rounded up). */
  .countdown = "Ends %s · %s left",
  /* The last minute. %s: end time; %d: seconds left, rounded up. */
  .countdown_seconds = "Ends %s · %d s left",
  .countdown_ended = "Ended %s · time is up",
  .countdown_unknown = "End time unknown",
  /* What the countdown shows: the time left large, the end time small. */
  .countdown_left = "%s left",
  /* The last minute; %d: seconds left. */
  .countdown_seconds_left = "%d s left",
  .countdown_ends = "Ends %s",
  .countdown_up = "Time is up",
  .countdown_ended_at = "Ended %s",
  .duration_minutes = "%d min",
  .duration_hours = "%d h",
  .duration_hours_minutes = "%d h %d min",
  .countdown_name = "Exam time",
  /* Warnings at 15, 5 and 1 minutes; %d: minutes left. */
  .warn_many = "%d minutes left. Save your work.",
  .warn_one = "1 minute left. Save your work.",
  /* An extension; %d: extra minutes, %s: the new end time HH:MM. */
  .extra_many = "You have been given %d extra minutes. New end time %s",
  .extra_one = "You have been given 1 extra minute. New end time %s",
  .end_changed = "The end time changed. New end time %s",
  .ended_announce = "Exam time is up.",
  .items_group = "Exam items",
  .more = "More",
  .more_menu = "More exam items",
  .kind_website = "Website",
  .kind_app = "App",
  .kind_tool = "Tool",
  .running = "running",
  .focused = "in front",
  /* The one dock button for every website, its menu, and its entries. */
  .browser_button = "Web Browser",
  .browser_menu = "Allowed websites",
  .browser_heading = "Websites",
  /* The start page when its website rule has no name. */
  .start_page = "Start page",
  /* A website entry's accessible state: the page the browser shows. */
  .current_page = "current page",
  .opening = "Opening %s…",
  .err_not_allowed = "This is not allowed in this exam.",
  .err_unavailable = "This is not available right now.",
  .err_failed = "This could not be opened. Try again.",
  .err_unauthorized = "The exam bar cannot connect. Your work stays open. Raise your hand.",
  .err_connection = "One moment, your work stays open.",
  .err_generic = "That did not work. Try again.",
  .a11y_button = "Accessibility",
  .a11y_menu = "Accessibility options",
  .shortcut = "Shortcut: %s",
  .screen_reader = "Screen reader",
  .magnifier = "Magnifier",
  .high_contrast = "High contrast",
  .large_text = "Large text",
  .larger_text = "Larger text",
  .screen_reader_failed = "The screen reader could not be turned on or off. Try again.",
  .settings_unavailable = "This setting is not available.",
  .preset_applied = "Accessibility is set for this exam.",
  /* The locked screen after the apps stopped. */
  .end_window_title = "Exam ended",
  .end_time_title = "Time is up",
  .end_invigilator_title = "The invigilator ended the exam",
  .end_body = "Your apps have stopped. Leave the computer as it is.",
  .hand_in = "Hand in",
  .hand_in_description = "Hands in the files in your Documents folder. You can hand in again; "
                         "the last hand-in counts. Your work is also handed in when the exam ends.",
  .handing_in = "Handing in your work…",
  .hand_in_packed = "Your work is being handed in.",
  .hand_in_sending = "Sending your work…",
  /* %s: local time HH:MM. */
  .handed_in_one = "Handed in %s · 1 file",
  .handed_in_many = "Handed in %s · %u files",
  .hand_in_not_accepted = "Your work was not accepted. Tell the invigilator.",
  .hand_in_failed = "Your work could not be handed in. Try again, or tell the invigilator.",
  .err_too_large = "Too large to hand in (at most 20 MB in total). Remove files you do not need.",
  .err_too_many_files = "Too many files to hand in (at most 50). Remove files you do not need.",
  .waiting_name = "Waiting for the exam",
  /* %1$s: exam name; %2$s: local start HH:MM; %3$s: this computer's name. */
  .waiting_title = "%1$s starts at %2$s on %3$s",
  .waiting_left = "%d min to go.",
  .waiting_soon = "Starting any moment now.",
  .waiting_hint = "You don't need to do anything yet. The exam opens here by itself.",
  .waiting_a11y = "Accessibility settings already work: use the Accessibility button "
                  "in the bar at the bottom, or Super+Alt+S, 8, H or T.",
  .waiting_countdown = "Starts %s · in %d min",
  .waiting_countdown_soon = "Starts %s · any moment",
  .welcome_name = "Welcome to the exam",
  .welcome_heading = "%s has started",
  .welcome_end = "It ends at %s.",
  .welcome_allowed = "You can use: %s.",
  .welcome_switch = "Switch with the buttons in the bar at the bottom, or with Alt+Tab.",
  .welcome_save_files = "Save your files in Documents. Nothing stays on this computer after the exam.",
  .welcome_save_web = "Exam websites save your work themselves.",
  .welcome_websites = "Websites: the Web Browser button in the bar at the bottom.",
  .welcome_a11y = "Accessibility: the Accessibility button in the bar at the bottom.",
  .welcome_dismiss = "Got it",
  /* Problem banners and help. %1$s: the item's label, twice. */
  .app_stopped = "%1$s has stopped. Your saved work is still there. Click %1$s to open it again.",
  .server_lost = "No connection to the school server. You can keep working; your exam ends on time.",
  /* %s: a short code the invigilator can look up in the Console. */
  .code = "Code %s",
  .dismiss = "Close message",
  /* The help button: its accessible name and, short, its visible text. */
  .help_button = "Ask for help",
  .help_button_short = "Help",
  .help_sent = "Sent",
  .help_undelivered = "Not delivered, raise your hand",
  .help_seen = "Seen",
  /* The laptop's battery, beside the time left. %d: per cent. */
  .battery = "Battery %d%%",
  .battery_charging = "Battery %d%%, charging",
  .battery_low = "The battery is almost empty. Plug in the charger, or tell the invigilator.",
};

static const DockStrings dock_strings_nl = {
  .window_title = "Examenbalk",
  .connecting = "Verbinden…",
  .countdown = "Eindtijd %s · nog %s",
  .countdown_seconds = "Eindtijd %s · nog %d s",
  .countdown_ended = "Afgelopen %s · de tijd is om",
  .countdown_unknown = "Eindtijd onbekend",
  .countdown_left = "nog %s",
  .countdown_seconds_left = "nog %d s",
  .countdown_ends = "Eindtijd %s",
  .countdown_up = "De tijd is om",
  .countdown_ended_at = "Afgelopen %s",
  .duration_minutes = "%d min",
  .duration_hours = "%d uur",
  .duration_hours_minutes = "%d uur %d min",
  .more = "Meer",
  .more_menu = "Meer examenonderdelen",
  .countdown_name = "Examentijd",
  .warn_many = "Nog %d minuten. Sla je werk op.",
  .warn_one = "Nog 1 minuut. Sla je werk op.",
  .extra_many = "Je hebt %d minuten extra gekregen. Nieuwe eindtijd %s",
  .extra_one = "Je hebt 1 minuut extra gekregen. Nieuwe eindtijd %s",
  .end_changed = "De eindtijd is gewijzigd. Nieuwe eindtijd %s",
  .ended_announce = "De examentijd is om.",
  .items_group = "Examenonderdelen",
  .kind_website = "Website",
  .kind_app = "App",
  .kind_tool = "Hulpmiddel",
  .running = "geopend",
  .focused = "op de voorgrond",
  .browser_button = "Webbrowser",
  .browser_menu = "Toegestane websites",
  .browser_heading = "Websites",
  .start_page = "Startpagina",
  .current_page = "huidige pagina",
  .opening = "%s wordt geopend…",
  .err_not_allowed = "Dit is niet toegestaan in dit examen.",
  .err_unavailable = "Dit is nu niet beschikbaar.",
  .err_failed = "Dit kon niet worden geopend. Probeer het opnieuw.",
  .err_unauthorized = "De examenbalk kan niet verbinden. Je werk blijft open. Steek je hand op.",
  .err_connection = "Even geduld, je werk blijft open.",
  .err_generic = "Dit lukte niet. Probeer het opnieuw.",
  .a11y_button = "Toegankelijkheid",
  .a11y_menu = "Toegankelijkheidsopties",
  .shortcut = "Sneltoets: %s",
  .screen_reader = "Schermlezer",
  .magnifier = "Vergrootglas",
  .high_contrast = "Hoog contrast",
  .large_text = "Grote tekst",
  .larger_text = "Grotere tekst",
  .screen_reader_failed = "De schermlezer kon niet worden aan- of uitgezet. Probeer het opnieuw.",
  .settings_unavailable = "Deze instelling is niet beschikbaar.",
  .preset_applied = "De toegankelijkheid is ingesteld voor dit examen.",
  .end_window_title = "Examen afgelopen",
  .end_time_title = "De tijd is om",
  .end_invigilator_title = "De surveillant heeft het examen beëindigd",
  .end_body = "Je apps zijn gestopt. Laat de computer staan.",
  .hand_in = "Inleveren",
  .hand_in_description = "Levert de bestanden in je map Documents in. Je kunt opnieuw inleveren; "
                         "de laatste inlevering telt. Je werk wordt ook ingeleverd als het examen afloopt.",
  .handing_in = "Je werk wordt ingeleverd…",
  .hand_in_packed = "Je werk wordt ingeleverd.",
  .hand_in_sending = "Je werk wordt verstuurd…",
  .handed_in_one = "Ingeleverd %s · 1 bestand",
  .handed_in_many = "Ingeleverd %s · %u bestanden",
  .hand_in_not_accepted = "Je werk is niet geaccepteerd. Meld het aan de surveillant.",
  .hand_in_failed = "Je werk kon niet worden ingeleverd. Probeer het opnieuw of meld het aan de surveillant.",
  .err_too_large = "Te groot om in te leveren (samen hoogstens 20 MB). Verwijder bestanden die je niet nodig hebt.",
  .err_too_many_files = "Te veel bestanden om in te leveren (hoogstens 50). Verwijder bestanden die je niet nodig hebt.",
  .waiting_name = "Wachten op het examen",
  .waiting_title = "%1$s begint om %2$s op %3$s",
  .waiting_left = "Nog %d min.",
  .waiting_soon = "Het begint zo.",
  .waiting_hint = "Je hoeft nog niets te doen. Het examen opent hier vanzelf.",
  .waiting_a11y = "Toegankelijkheid werkt al: gebruik de knop Toegankelijkheid "
                  "in de balk onderaan, of Super+Alt+S, 8, H of T.",
  .waiting_countdown = "Begint %s · over %d min",
  .waiting_countdown_soon = "Begint %s · zo meteen",
  .welcome_name = "Welkom bij het examen",
  .welcome_heading = "%s is begonnen",
  .welcome_end = "Het eindigt om %s.",
  .welcome_allowed = "Je mag gebruiken: %s.",
  .welcome_switch = "Wissel met de knoppen in de balk onderaan, of met Alt+Tab.",
  .welcome_save_files = "Sla je bestanden op in Documents. Na het examen blijft er niets op deze computer staan.",
  .welcome_save_web = "Examenwebsites bewaren je werk zelf.",
  .welcome_websites = "Websites: de knop Webbrowser in de balk onderaan.",
  .welcome_a11y = "Toegankelijkheid: de knop Toegankelijkheid in de balk onderaan.",
  .welcome_dismiss = "Begrepen",
  .app_stopped = "%1$s is gestopt. Je opgeslagen werk is er nog. Klik %1$s om het te heropenen.",
  .server_lost = "Geen verbinding met de schoolserver. Je kunt gewoon doorwerken; je examen eindigt op tijd.",
  .code = "Code %s",
  .dismiss = "Melding sluiten",
  .help_button = "Hulp vragen",
  .help_button_short = "Hulp",
  .help_sent = "Verstuurd",
  .help_undelivered = "Niet afgeleverd, steek je hand op",
  .help_seen = "Gezien",
  .battery = "Accu %d%%",
  .battery_charging = "Accu %d%%, laadt op",
  .battery_low = "De accu is bijna leeg. Sluit de oplader aan, of meld het aan de surveillant.",
};

/* English first: the fallback. */
static const struct {
  const char *code; /* ISO 639-1, as in a locale name before "_" */
  const DockStrings *strings;
} dock_languages[] = {
  { "en", &dock_strings_en },
  { "nl", &dock_strings_nl },
};

static const char *dock_string_entry(const DockStrings *table, gsize index) {
  return ((const char *const *)(const void *)table)[index];
}

/* The language for locale names in preference order (g_get_language_names():
 * e.g. "nl_NL.UTF-8", "nl_NL", "nl", "C"): the first one the dock has a
 * table for, else English. */
static gsize dock_language_for(const char *const *names) {
  for (; names && *names; names++) {
    gsize length = strcspn(*names, "_.@");
    for (gsize i = 0; i < G_N_ELEMENTS(dock_languages); i++)
      if (strlen(dock_languages[i].code) == length && strncmp(*names, dock_languages[i].code, length) == 0) return i;
  }
  return 0;
}

/* The strings in use: the chosen table, English for any entry it lacks. */
static DockStrings dock_strings_active;
static const DockStrings *dock_strings = &dock_strings_en;
#define S (*dock_strings)

static void dock_strings_fill(DockStrings *out, const DockStrings *chosen) {
  const char **entries = (const char **)(void *)out;
  for (gsize i = 0; i < DOCK_STRING_COUNT; i++) {
    const char *entry = dock_string_entry(chosen, i);
    entries[i] = entry && *entry ? entry : dock_string_entry(&dock_strings_en, i);
  }
}

/* Selects the strings for `names`; returns the language code. */
static const char *dock_strings_use(const char *const *names) {
  gsize language = dock_language_for(names);
  dock_strings_fill(&dock_strings_active, dock_languages[language].strings);
  dock_strings = &dock_strings_active;
  return dock_languages[language].code;
}

/* ------------------------------------------------------------------------
 * Model
 * ---------------------------------------------------------------------- */
typedef enum { DOCK_KIND_WEBSITE, DOCK_KIND_APP, DOCK_KIND_TOOL } DockKind;

typedef struct {
  gchar *id, *label;
  gchar *icon; /* broker's icon name, NULL when absent or invalid */
  gchar *icon_file; /* a /nix/store PNG or SVG, NULL when absent or refused */
  DockKind kind;
  gboolean running, focused;
  gboolean browser; /* group "browser": an entry of the Web Browser menu */
} DockItem;

/* The student's help request as the broker reports it. "sending" and
 * "sent" read the same to the student: verstuurd. */
typedef enum { DOCK_HELP_NONE, DOCK_HELP_SENT, DOCK_HELP_UNDELIVERED, DOCK_HELP_SEEN } DockHelp;
/* Whether the computer reaches the school server (the agent's view). */
typedef enum { DOCK_SERVER_UNKNOWN, DOCK_SERVER_CONNECTED, DOCK_SERVER_LOST } DockServer;

/* The broker's `handin` member: present only when the exam has hand-in. */
typedef struct {
  gboolean enabled, pending;
  gint64 received_at_ms; /* 0: nothing received yet */
  guint files;
  gchar *error; /* Manage did not accept the last hand-in */
} DockHandin;

/* GNOME's text-scaling-factor for each text size. */
typedef enum { DOCK_TEXT_NORMAL, DOCK_TEXT_LARGE, DOCK_TEXT_LARGER } DockTextSize;
#define LARGE_TEXT_FACTOR 1.25
#define LARGER_TEXT_FACTOR 1.5

/* The seat's preset (`state.a11y.preset`), present until applied. */
typedef struct {
  gboolean present;
  gchar *id;
  gboolean screen_reader, magnifier, high_contrast;
  DockTextSize text_size;
} DockPreset;

/* Waiting: before the start, no items (the broker has no policy yet). */
typedef enum { DOCK_PHASE_STARTED, DOCK_PHASE_WAITING } DockPhase;

typedef struct {
  DockPhase phase;
  gchar *sitting_name, *computer_name; /* computer_name: waiting only */
  gint64 ends_at_ms, starts_at_ms;     /* ends: started; starts: waiting */
  gint64 set_ends_ms;                  /* Manage's end for the seat; 0: not told */
  GPtrArray *items; /* DockItem* */
  gboolean screen_reader, welcome;
  DockHandin handin;
  DockPreset preset;
  DockHelp help;
  DockServer server;
  int battery_percent; /* -1: no battery (or an older broker) */
  gboolean battery_charging;
} DockState;

/* A battery that is nearly empty and not charging: at or below these. The
 * banner returns once at the second, when the first was closed. */
#define DOCK_BATTERY_LOW 20
#define DOCK_BATTERY_CRITICAL 10

/* 0: not low; else the threshold reached (20, then 10). */
static int dock_battery_stage(int percent, gboolean charging) {
  if (percent < 0 || charging || percent > DOCK_BATTERY_LOW) return 0;
  return percent <= DOCK_BATTERY_CRITICAL ? DOCK_BATTERY_CRITICAL : DOCK_BATTERY_LOW;
}

/* The battery label; NULL without a battery. */
static gchar *dock_battery_text(int percent, gboolean charging) {
  if (percent < 0) return NULL;
  return g_strdup_printf(charging ? S.battery_charging : S.battery, percent);
}

static double dock_text_factor(DockTextSize size) {
  return size == DOCK_TEXT_LARGER ? LARGER_TEXT_FACTOR : size == DOCK_TEXT_LARGE ? LARGE_TEXT_FACTOR : 1.0;
}

/* The size a text-scaling-factor shows as; Kiosk's Super+Alt+T cycles them. */
static DockTextSize dock_text_size_of(double factor) {
  if (factor >= (LARGE_TEXT_FACTOR + LARGER_TEXT_FACTOR) / 2) return DOCK_TEXT_LARGER;
  return factor > 1.0 ? DOCK_TEXT_LARGE : DOCK_TEXT_NORMAL;
}

static void dock_item_free(gpointer data) {
  DockItem *item = data;
  g_free(item->id);
  g_free(item->label);
  g_free(item->icon);
  g_free(item->icon_file);
  g_free(item);
}

static void dock_state_free(DockState *state) {
  if (!state) return;
  g_free(state->sitting_name);
  g_free(state->preset.id);
  g_free(state->computer_name);
  g_ptr_array_unref(state->items);
  g_free(state->handin.error);
  g_free(state);
}
G_DEFINE_AUTOPTR_CLEANUP_FUNC(DockState, dock_state_free)

static const char *dock_kind_name(DockKind kind) {
  switch (kind) {
  case DOCK_KIND_WEBSITE: return S.kind_website;
  case DOCK_KIND_APP: return S.kind_app;
  default: return S.kind_tool;
  }
}

static const char *dock_kind_css(DockKind kind) {
  switch (kind) {
  case DOCK_KIND_WEBSITE: return "website";
  case DOCK_KIND_APP: return "app";
  default: return "tool";
  }
}

/* Accessible description of one item, e.g. "Website, running, in front". */
static gchar *dock_item_description(const DockItem *item) {
  GString *text = g_string_new(dock_kind_name(item->kind));
  if (item->running) g_string_append_printf(text, ", %s", S.running);
  if (item->focused) g_string_append_printf(text, ", %s", S.focused);
  return g_string_free(text, FALSE);
}

/* The first item that ran in `before` and no longer runs in `after`: an
 * app or the browser stopped (crashed, or the student closed it). */
static const DockItem *dock_item_stopped(GPtrArray *before, GPtrArray *after) {
  if (!before || !after) return NULL;
  for (guint i = 0; i < after->len; i++) {
    const DockItem *now = after->pdata[i];
    if (now->running) continue;
    for (guint j = 0; j < before->len; j++) {
      const DockItem *was = before->pdata[j];
      if (was->running && g_strcmp0(was->id, now->id) == 0) return now;
    }
  }
  return NULL;
}

static const DockItem *dock_item_find(GPtrArray *items, const char *id) {
  for (guint i = 0; items && id && i < items->len; i++)
    if (g_strcmp0(((DockItem *)items->pdata[i])->id, id) == 0) return items->pdata[i];
  return NULL;
}

/* ---------- the Web Browser menu ----------
 * Every item of the "browser" group is a page of the one browser: the dock
 * shows them as entries of one menu button, at the place of the first. */
static guint dock_browser_count(GPtrArray *items) {
  guint count = 0;
  for (guint i = 0; items && i < items->len; i++) count += ((DockItem *)items->pdata[i])->browser;
  return count;
}

/* The menu button runs while the browser shows any page, and is in front
 * while any of them is. */
static void dock_browser_state(GPtrArray *items, gboolean *running, gboolean *focused) {
  *running = *focused = FALSE;
  for (guint i = 0; items && i < items->len; i++) {
    const DockItem *item = items->pdata[i];
    if (!item->browser) continue;
    *running |= item->running;
    *focused |= item->focused;
  }
}

/* The page the browser shows: the one in front, else (the browser is behind
 * another window, or the dock has the keyboard while its menu is open) the
 * last one in front while it is still open; NULL when none is known. */
static const DockItem *dock_browser_current(GPtrArray *items, const char *previous) {
  const DockItem *known = NULL;
  for (guint i = 0; items && i < items->len; i++) {
    const DockItem *item = items->pdata[i];
    if (!item->browser) continue;
    if (item->focused) return item;
    if (item->running && g_strcmp0(item->id, previous) == 0) known = item;
  }
  return known;
}

/* What the dock calls an item in its problem banner: the menu button's name
 * for a website, which the student clicks to reopen it. */
static const char *dock_item_button_name(const DockItem *item) {
  return item->browser ? S.browser_button : item->label;
}

/* An item named as stopped runs again; any open page counts for a website. */
static gboolean dock_item_runs_again(GPtrArray *items, const DockItem *stopped) {
  if (!stopped->browser) return stopped->running;
  gboolean running, focused;
  dock_browser_state(items, &running, &focused);
  return running;
}

/* `icon_file`: an absolute PNG or SVG path in the read-only Nix store, with
 * no "..", no control characters and nothing else. */
static gboolean dock_icon_file_valid(const char *path) {
  static const char prefix[] = "/nix/store/";
  gsize length = path ? strlen(path) : 0;
  if (length <= sizeof prefix + 4 || length > 1024 || strncmp(path, prefix, sizeof prefix - 1) != 0) return FALSE;
  if (strstr(path, "..") || strstr(path, "//") || !g_utf8_validate(path, -1, NULL)) return FALSE;
  for (const char *c = path; *c; c++)
    if ((guchar)*c < 0x20 || *c == 0x7f || *c == '\\') return FALSE;
  return g_str_has_suffix(path, ".png") || g_str_has_suffix(path, ".svg");
}

/* Accessible description of a Web Browser menu entry: "Website, running,
 * current page". */
static gchar *dock_browser_entry_description(const DockItem *item, gboolean current) {
  GString *text = g_string_new(dock_kind_name(item->kind));
  if (item->running) g_string_append_printf(text, ", %s", S.running);
  if (current) g_string_append_printf(text, ", %s", S.current_page);
  return g_string_free(text, FALSE);
}

/* The menu button's: "running, in front", or empty. */
static gchar *dock_browser_description(GPtrArray *items) {
  gboolean running, focused;
  dock_browser_state(items, &running, &focused);
  GString *text = g_string_new(running ? S.running : "");
  if (focused) g_string_append_printf(text, "%s%s", text->len ? ", " : "", S.focused);
  return g_string_free(text, FALSE);
}

/* TRUE when both lists have the same ids, kinds and labels in the same
 * order; only running/focused may differ. The UI rebuilds its buttons only
 * when the layout changes, so keyboard focus survives state polls. */
static gboolean dock_items_same_layout(GPtrArray *a, GPtrArray *b) {
  if (!a || !b || a->len != b->len) return FALSE;
  for (guint i = 0; i < a->len; i++) {
    const DockItem *x = a->pdata[i], *y = b->pdata[i];
    if (x->kind != y->kind || g_strcmp0(x->id, y->id) != 0 || g_strcmp0(x->label, y->label) != 0 ||
        g_strcmp0(x->icon, y->icon) != 0 || g_strcmp0(x->icon_file, y->icon_file) != 0 || x->browser != y->browser)
      return FALSE;
  }
  return TRUE;
}

/* The item icons: SVG path data on a 16-unit grid, filled even-odd in the
 * text colour (so they follow high contrast and scale with large text).
 * The session has no icon theme, so the dock draws them itself. The broker
 * names one per item; anything else, or none, falls back to the icon of
 * the item's kind. */
static const struct { const char *name, *path; } dock_icons[] = {
  { "exam", "M 5 1 H 11 V 3 H 13 V 15 H 3 V 3 H 5 Z M 4.5 4.5 V 13.5 H 11.5 V 4.5 H 11 V 5 H 5 V 4.5 Z "
            "M 6.9 11.9 L 4.6 9.6 L 5.6 8.6 L 6.9 9.9 L 10.4 6.4 L 11.4 7.4 Z" },
  { "website", "M 8 1 A 7 7 0 1 1 7.99 1 Z M 8 2.5 A 5.5 5.5 0 1 0 8.01 2.5 Z "
               "M 7.25 2.7 H 8.75 V 13.3 H 7.25 Z M 2.7 7.25 H 7.25 V 8.75 H 2.7 Z M 8.75 7.25 H 13.3 V 8.75 H 8.75 Z "
               "M 4.2 4.25 H 7.25 V 5.25 H 4.2 Z M 8.75 4.25 H 11.8 V 5.25 H 8.75 Z "
               "M 4.2 10.75 H 7.25 V 11.75 H 4.2 Z M 8.75 10.75 H 11.8 V 11.75 H 8.75 Z" },
  { "calculator", "M 2 1 H 14 V 15 H 2 Z M 3.5 2.5 V 13.5 H 12.5 V 2.5 Z M 5 4 H 11 V 6.5 H 5 Z "
                  "M 5 8 H 6.5 V 9.5 H 5 Z M 7.25 8 H 8.75 V 9.5 H 7.25 Z M 9.5 8 H 11 V 9.5 H 9.5 Z "
                  "M 5 10.5 H 6.5 V 12 H 5 Z M 7.25 10.5 H 8.75 V 12 H 7.25 Z M 9.5 10.5 H 11 V 12 H 9.5 Z" },
  { "document", "M 2 1 H 10 L 14 5 V 15 H 2 Z M 3.5 2.5 V 13.5 H 12.5 V 5.5 H 9.5 V 2.5 Z "
                "M 5 7 H 11 V 8.25 H 5 Z M 5 9.5 H 11 V 10.75 H 5 Z M 5 12 H 9 V 13.25 H 5 Z" },
  { "spreadsheet", "M 2 2 H 14 V 14 H 2 Z M 3.5 3.5 V 5.5 H 6.5 V 3.5 Z M 8 3.5 V 5.5 H 12.5 V 3.5 Z "
                   "M 3.5 7 V 9 H 6.5 V 7 Z M 8 7 V 9 H 12.5 V 7 Z M 3.5 10.5 V 12.5 H 6.5 V 10.5 Z "
                   "M 8 10.5 V 12.5 H 12.5 V 10.5 Z" },
  { "text", "M 2 2.5 H 14 V 4 H 2 Z M 2 5.5 H 14 V 7 H 2 Z M 2 8.5 H 14 V 10 H 2 Z M 2 11.5 H 10 V 13 H 2 Z" },
  { "app", "M 2 2 H 7 V 7 H 2 Z M 9 2 H 14 V 7 H 9 Z M 2 9 H 7 V 14 H 2 Z M 9 9 H 14 V 14 H 9 Z" },
  /* A generic application window: for installed apps, and where an app's
   * own icon file cannot be shown. */
  { "application", "M 1 2 H 15 V 14 H 1 Z M 2.5 5.5 V 12.5 H 13.5 V 5.5 Z M 3 3 H 4.5 V 4.5 H 3 Z "
                   "M 5.5 3 H 7 V 4.5 H 5.5 Z" },
};

static const char *dock_item_icon(const DockItem *item) {
  for (gsize i = 0; item->icon && i < G_N_ELEMENTS(dock_icons); i++)
    if (g_strcmp0(item->icon, dock_icons[i].name) == 0) return dock_icons[i].name;
  switch (item->kind) {
  case DOCK_KIND_WEBSITE: return "website";
  case DOCK_KIND_TOOL: return "calculator";
  default: return "app";
  }
}

/* ------------------------------------------------------------------------
 * JSON helpers: type-checked member access (no criticals on wrong types).
 * ---------------------------------------------------------------------- */
static JsonNode *dock_member(JsonObject *object, const char *name, GType type) {
  JsonNode *node = object ? json_object_get_member(object, name) : NULL;
  if (!node || !JSON_NODE_HOLDS_VALUE(node) || json_node_get_value_type(node) != type) return NULL;
  return node;
}

static const char *dock_string(JsonObject *object, const char *name) {
  JsonNode *node = dock_member(object, name, G_TYPE_STRING);
  return node ? json_node_get_string(node) : NULL;
}

/* Returns -1 when missing or of the wrong type, 0/1 otherwise. */
static int dock_boolean(JsonObject *object, const char *name) {
  JsonNode *node = dock_member(object, name, G_TYPE_BOOLEAN);
  return node ? json_node_get_boolean(node) : -1;
}

static JsonObject *dock_object(JsonObject *object, const char *name) {
  JsonNode *node = object ? json_object_get_member(object, name) : NULL;
  return node && JSON_NODE_HOLDS_OBJECT(node) ? json_node_get_object(node) : NULL;
}

/* ------------------------------------------------------------------------
 * Framing: u32 little-endian length, then UTF-8 JSON, 1..65,536 bytes.
 * ---------------------------------------------------------------------- */
static gboolean dock_frame_length_valid(guint64 length) {
  return length > 0 && length <= DOCK_FRAME_MAX;
}

static void dock_frame_header_encode(guint32 length, guint8 header[4]) {
  header[0] = length & 0xff;
  header[1] = (length >> 8) & 0xff;
  header[2] = (length >> 16) & 0xff;
  header[3] = (length >> 24) & 0xff;
}

static guint32 dock_frame_header_decode(const guint8 header[4]) {
  return (guint32)header[0] | (guint32)header[1] << 8 | (guint32)header[2] << 16 |
         (guint32)header[3] << 24;
}

typedef enum {
  DOCK_IO_OK,
  DOCK_IO_CLOSED,  /* orderly EOF before the first byte of a frame */
  DOCK_IO_FAILED,  /* error, timeout, short frame or invalid length */
} DockIo;

/* Transfers exactly `length` bytes; *done counts what moved. */
static DockIo dock_transfer(int fd, void *buffer, gsize length, gboolean writing, gsize *done) {
  guint8 *cursor = buffer;
  *done = 0;
  while (*done < length) {
    ssize_t count = writing ? send(fd, cursor + *done, length - *done, MSG_NOSIGNAL)
                            : recv(fd, cursor + *done, length - *done, 0);
    if (count < 0 && errno == EINTR) continue;
    if (count == 0 && !writing) return *done == 0 ? DOCK_IO_CLOSED : DOCK_IO_FAILED;
    if (count <= 0) return DOCK_IO_FAILED;
    *done += (gsize)count;
  }
  return DOCK_IO_OK;
}

static DockIo dock_frame_write(int fd, const char *json) {
  gsize length = strlen(json), done;
  guint8 header[4];
  if (!dock_frame_length_valid(length) || !g_utf8_validate(json, (gssize)length, NULL))
    return DOCK_IO_FAILED;
  dock_frame_header_encode((guint32)length, header);
  if (dock_transfer(fd, header, 4, TRUE, &done) != DOCK_IO_OK) return DOCK_IO_FAILED;
  return dock_transfer(fd, (void *)json, length, TRUE, &done) == DOCK_IO_OK ? DOCK_IO_OK : DOCK_IO_FAILED;
}

/* On success *json is a NUL-terminated, UTF-8 validated frame body. */
static DockIo dock_frame_read(int fd, gchar **json) {
  guint8 header[4];
  gsize done;
  *json = NULL;
  DockIo io = dock_transfer(fd, header, 4, FALSE, &done);
  if (io != DOCK_IO_OK) return io;
  guint32 length = dock_frame_header_decode(header);
  if (!dock_frame_length_valid(length)) return DOCK_IO_FAILED;
  g_autofree gchar *body = g_malloc(length + 1);
  if (dock_transfer(fd, body, length, FALSE, &done) != DOCK_IO_OK) return DOCK_IO_FAILED;
  body[length] = '\0';
  if (memchr(body, '\0', length) || !g_utf8_validate(body, length, NULL)) return DOCK_IO_FAILED;
  *json = g_steal_pointer(&body);
  return DOCK_IO_OK;
}

/* ------------------------------------------------------------------------
 * Requests and replies (plan §2.5).
 * ---------------------------------------------------------------------- */
static const char dock_request_state[] = "{\"op\":\"state\"}";
static const char dock_request_handin[] = "{\"op\":\"handin\"}";
static const char dock_request_welcome_done[] = "{\"op\":\"welcome_done\"}";

static gchar *dock_request_open(const char *id) {
  g_autoptr(JsonBuilder) builder = json_builder_new();
  json_builder_begin_object(builder);
  json_builder_set_member_name(builder, "op");
  json_builder_add_string_value(builder, "open");
  json_builder_set_member_name(builder, "id");
  json_builder_add_string_value(builder, id);
  json_builder_end_object(builder);
  g_autoptr(JsonNode) root = json_builder_get_root(builder);
  return json_to_string(root, FALSE);
}

/* The help signal: exactly this, never any text. */
static const char dock_request_help[] = "{\"op\":\"help\"}";

static gchar *dock_request_a11y(gboolean screen_reader) {
  return g_strdup(screen_reader ? "{\"op\":\"a11y\",\"screen_reader\":true}"
                                : "{\"op\":\"a11y\",\"screen_reader\":false}");
}

static gchar *dock_request_a11y_preset(const char *id) {
  g_autoptr(JsonBuilder) builder = json_builder_new();
  json_builder_begin_object(builder);
  json_builder_set_member_name(builder, "op");
  json_builder_add_string_value(builder, "a11y_preset");
  json_builder_set_member_name(builder, "id");
  json_builder_add_string_value(builder, id);
  json_builder_end_object(builder);
  g_autoptr(JsonNode) root = json_builder_get_root(builder);
  return json_to_string(root, FALSE);
}

/* What a state's preset asks of the dock: apply a preset id it has not
 * applied, once; send again the record of an applied preset the broker has
 * not recorded (its earlier record failed), never applying it again over
 * what the student changed since. */
typedef enum { DOCK_PRESET_NOTHING, DOCK_PRESET_APPLY, DOCK_PRESET_RECORD } DockPresetStep;

static DockPresetStep dock_preset_step(const DockPreset *offered, const char *applied, const char *recorded,
                                       gboolean recording) {
  if (!offered->present || !offered->id) return DOCK_PRESET_NOTHING;
  if (g_strcmp0(applied, offered->id) != 0) return DOCK_PRESET_APPLY;
  if (recording || g_strcmp0(recorded, offered->id) == 0) return DOCK_PRESET_NOTHING;
  return DOCK_PRESET_RECORD;
}

typedef enum { DOCK_REPLY_OK, DOCK_REPLY_ERROR, DOCK_REPLY_INVALID } DockReply;

/* Parses a broker reply. On OK, *root holds the reply object. On ERROR,
 * *error holds the broker's error code ("invalid" when it sent none). */
static DockReply dock_reply_parse(const char *json, JsonNode **root, gchar **error) {
  g_autoptr(JsonParser) parser = json_parser_new();
  *root = NULL;
  *error = NULL;
  if (!json || !json_parser_load_from_data(parser, json, -1, NULL)) return DOCK_REPLY_INVALID;
  JsonNode *node = json_parser_get_root(parser);
  if (!node || !JSON_NODE_HOLDS_OBJECT(node)) return DOCK_REPLY_INVALID;
  JsonObject *object = json_node_get_object(node);
  int ok = dock_boolean(object, "ok");
  if (ok < 0) return DOCK_REPLY_INVALID;
  if (!ok) {
    const char *code = dock_string(object, "error");
    *error = g_strdup(code && *code ? code : "invalid");
    return DOCK_REPLY_ERROR;
  }
  *root = json_node_copy(node);
  return DOCK_REPLY_OK;
}

static gboolean dock_kind_parse(const char *text, DockKind *kind) {
  if (g_strcmp0(text, "website") == 0) *kind = DOCK_KIND_WEBSITE;
  else if (g_strcmp0(text, "app") == 0) *kind = DOCK_KIND_APP;
  else if (g_strcmp0(text, "tool") == 0) *kind = DOCK_KIND_TOOL;
  else return FALSE;
  return TRUE;
}

/* Item ids and icon names: catalog ids, `web-<n>`, and installed apps as
 * `desktop:<desktop file id>` (at most 8 + 200 characters). */
static gboolean dock_id_valid(const char *id) {
  if (!id || !*id || strlen(id) > DOCK_ID_MAX) return FALSE;
  for (const char *c = id; *c; c++)
    if (!g_ascii_isalnum(*c) && *c != '-' && *c != '_' && *c != '.' && *c != ':') return FALSE;
  return TRUE;
}

/* `state.a11y.preset`: an id of 1..64 hex digits, three switches and a
 * text size. FALSE for anything else. */
static gboolean dock_preset_parse(JsonObject *object, DockPreset *preset) {
  const char *id = dock_string(object, "id"), *size = dock_string(object, "text_size");
  int reader = dock_boolean(object, "screen_reader"), magnifier = dock_boolean(object, "magnifier");
  int contrast = dock_boolean(object, "high_contrast");
  if (!id || !*id || strlen(id) > 64 || reader < 0 || magnifier < 0 || contrast < 0 || !size) return FALSE;
  for (const char *c = id; *c; c++)
    if (!g_ascii_isxdigit(*c)) return FALSE;
  if (g_strcmp0(size, "normal") == 0) preset->text_size = DOCK_TEXT_NORMAL;
  else if (g_strcmp0(size, "large") == 0) preset->text_size = DOCK_TEXT_LARGE;
  else if (g_strcmp0(size, "larger") == 0) preset->text_size = DOCK_TEXT_LARGER;
  else return FALSE;
  preset->present = TRUE;
  preset->id = g_strdup(id);
  preset->screen_reader = reader;
  preset->magnifier = magnifier;
  preset->high_contrast = contrast;
  return TRUE;
}

/* A `help` object ({"state":…}); anything else, or an unknown state, is none. */
static DockHelp dock_help_parse(JsonNode *node) {
  JsonObject *help = node && JSON_NODE_HOLDS_OBJECT(node) ? json_node_get_object(node) : NULL;
  const char *state = dock_string(help, "state");
  if (g_strcmp0(state, "sending") == 0 || g_strcmp0(state, "sent") == 0) return DOCK_HELP_SENT;
  if (g_strcmp0(state, "undelivered") == 0) return DOCK_HELP_UNDELIVERED;
  if (g_strcmp0(state, "seen") == 0) return DOCK_HELP_SEEN;
  return DOCK_HELP_NONE;
}

static DockServer dock_server_parse(const char *text) {
  if (g_strcmp0(text, "connected") == 0) return DOCK_SERVER_CONNECTED;
  if (g_strcmp0(text, "lost") == 0) return DOCK_SERVER_LOST;
  return DOCK_SERVER_UNKNOWN;
}

/* `help` reply: the request's state (`{"ok":true,"help":{…}}`). */
static DockHelp dock_help_reply_parse(JsonNode *reply) {
  JsonObject *object = reply && JSON_NODE_HOLDS_OBJECT(reply) ? json_node_get_object(reply) : NULL;
  return dock_help_parse(object ? json_object_get_member(object, "help") : NULL);
}

/* Parses the `state` member of an ok reply. Items with an unknown kind are
 * skipped (forward compatible); any other malformed field rejects the reply
 * so the dock never renders half-understood state. */
static DockState *dock_state_parse(JsonNode *reply, gchar **why) {
  JsonObject *object = reply && JSON_NODE_HOLDS_OBJECT(reply) ? json_node_get_object(reply) : NULL;
  JsonObject *state = dock_object(object, "state");
  *why = NULL;
  if (!state) { *why = g_strdup("missing state"); return NULL; }
  const char *name = dock_string(state, "sitting_name"), *phase = dock_string(state, "phase");
  JsonNode *ends = dock_member(state, "ends_at_unix_ms", G_TYPE_INT64);
  JsonNode *starts = dock_member(state, "starts_at_unix_ms", G_TYPE_INT64);
  JsonNode *set_ends = dock_member(state, "set_ends_at_unix_ms", G_TYPE_INT64);
  JsonNode *items_node = json_object_get_member(state, "items");
  gboolean waiting = g_strcmp0(phase, "waiting") == 0;
  const char *computer = dock_string(state, "computer_name");
  int welcome = dock_boolean(state, "welcome");
  if (phase && !waiting && g_strcmp0(phase, "started") != 0) { *why = g_strdup("phase"); return NULL; }
  if (!name) { *why = g_strdup("sitting_name"); return NULL; }
  if (!waiting && (!ends || json_node_get_int(ends) <= 0)) { *why = g_strdup("ends_at_unix_ms"); return NULL; }
  if (waiting && (!starts || json_node_get_int(starts) <= 0)) { *why = g_strdup("starts_at_unix_ms"); return NULL; }
  if (json_object_has_member(state, "set_ends_at_unix_ms") && (!set_ends || json_node_get_int(set_ends) <= 0)) {
    *why = g_strdup("set_ends_at_unix_ms");
    return NULL;
  }
  if (waiting && (!computer || !*computer)) { *why = g_strdup("computer_name"); return NULL; }
  if (welcome < 0 && json_object_has_member(state, "welcome")) { *why = g_strdup("welcome"); return NULL; }
  if (!items_node || !JSON_NODE_HOLDS_ARRAY(items_node)) { *why = g_strdup("items"); return NULL; }
  /* Nothing opens before the start: a waiting state with items is refused. */
  if (waiting && json_array_get_length(json_node_get_array(items_node)) > 0) {
    *why = g_strdup("items while waiting");
    return NULL;
  }
  g_autoptr(DockState) result = g_new0(DockState, 1);
  result->phase = waiting ? DOCK_PHASE_WAITING : DOCK_PHASE_STARTED;
  result->sitting_name = g_strdup(name);
  result->computer_name = g_strdup(waiting ? computer : NULL);
  result->ends_at_ms = waiting ? 0 : json_node_get_int(ends);
  result->starts_at_ms = waiting ? json_node_get_int(starts) : 0;
  result->set_ends_ms = waiting || !set_ends ? 0 : json_node_get_int(set_ends);
  result->welcome = !waiting && welcome > 0;
  result->items = g_ptr_array_new_with_free_func(dock_item_free);
  JsonArray *items = json_node_get_array(items_node);
  for (guint i = 0; i < json_array_get_length(items); i++) {
    JsonNode *entry = json_array_get_element(items, i);
    JsonObject *item = JSON_NODE_HOLDS_OBJECT(entry) ? json_node_get_object(entry) : NULL;
    const char *id = dock_string(item, "id"), *label = dock_string(item, "label");
    const char *kind_text = dock_string(item, "kind");
    int running = dock_boolean(item, "running"), focused = dock_boolean(item, "focused");
    DockKind kind;
    if (!item || !dock_id_valid(id) || !label || !*label || !kind_text || running < 0 || focused < 0) {
      *why = g_strdup_printf("items[%u]", i);
      return NULL;
    }
    if (!dock_kind_parse(kind_text, &kind)) continue;
    for (guint j = 0; j < result->items->len; j++)
      if (g_strcmp0(((DockItem *)result->items->pdata[j])->id, id) == 0) {
        *why = g_strdup_printf("items[%u] duplicate id", i);
        return NULL;
      }
    /* Optional and presentational: a missing or odd icon is no reason to
     * refuse the state. */
    const char *icon = dock_string(item, "icon"), *icon_file = dock_string(item, "icon_file");
    /* Only websites form the browser group; an unknown group is none. */
    gboolean browser = kind == DOCK_KIND_WEBSITE && g_strcmp0(dock_string(item, "group"), "browser") == 0;
    /* An unnamed start page: the dock says "Start page" in its language. */
    gboolean start_page = g_strcmp0(dock_string(item, "label_key"), "start_page") == 0;
    DockItem *parsed = g_new0(DockItem, 1);
    parsed->id = g_strdup(id);
    parsed->label = g_strdup(start_page ? S.start_page : label);
    parsed->icon = dock_id_valid(icon) ? g_strdup(icon) : NULL;
    parsed->icon_file = dock_icon_file_valid(icon_file) ? g_strdup(icon_file) : NULL;
    parsed->browser = browser;
    parsed->kind = kind;
    parsed->running = running;
    parsed->focused = focused;
    g_ptr_array_add(result->items, parsed);
  }
  JsonObject *a11y = dock_object(state, "a11y");
  int screen_reader = a11y ? dock_boolean(a11y, "screen_reader") : 0;
  if (screen_reader < 0) { *why = g_strdup("a11y.screen_reader"); return NULL; }
  result->screen_reader = screen_reader;
  JsonNode *handin_node = json_object_get_member(state, "handin");
  if (handin_node && !JSON_NODE_HOLDS_NULL(handin_node)) {
    JsonObject *handin = JSON_NODE_HOLDS_OBJECT(handin_node) ? json_node_get_object(handin_node) : NULL;
    int pending = dock_boolean(handin, "pending");
    JsonNode *receipt_node = handin ? json_object_get_member(handin, "receipt") : NULL;
    JsonNode *error_node = handin ? json_object_get_member(handin, "error") : NULL;
    if (pending < 0) { *why = g_strdup("handin.pending"); return NULL; }
    result->handin.enabled = TRUE;
    result->handin.pending = pending;
    if (receipt_node && !JSON_NODE_HOLDS_NULL(receipt_node)) {
      JsonObject *receipt = JSON_NODE_HOLDS_OBJECT(receipt_node) ? json_node_get_object(receipt_node) : NULL;
      JsonNode *at = dock_member(receipt, "received_at_unix_ms", G_TYPE_INT64);
      JsonNode *files = dock_member(receipt, "files", G_TYPE_INT64);
      if (!at || json_node_get_int(at) <= 0 || !files || json_node_get_int(files) < 0 ||
          json_node_get_int(files) > G_MAXUINT) {
        *why = g_strdup("handin.receipt");
        return NULL;
      }
      result->handin.received_at_ms = json_node_get_int(at);
      result->handin.files = (guint)json_node_get_int(files);
    }
    if (error_node && !JSON_NODE_HOLDS_NULL(error_node)) {
      const char *code = dock_string(handin, "error");
      if (!code) { *why = g_strdup("handin.error"); return NULL; }
      result->handin.error = g_strdup(code);
    }
  }
  /* A preset this dock does not understand (a newer broker) is skipped, so
   * the dock keeps working; the student can still set everything. */
  JsonObject *preset = dock_object(a11y, "preset");
  if (preset && !dock_preset_parse(preset, &result->preset)) {
    g_clear_pointer(&result->preset.id, g_free);
    result->preset.present = FALSE;
  }
  /* Older brokers send neither: no request, server unknown. */
  result->help = dock_help_parse(json_object_get_member(state, "help"));
  result->server = dock_server_parse(dock_string(state, "server"));
  /* A computer without a battery sends none; one the dock cannot read is
   * not shown rather than refused. */
  JsonObject *battery = dock_object(state, "battery");
  JsonNode *percent = dock_member(battery, "percent", G_TYPE_INT64);
  int charging = dock_boolean(battery, "charging");
  result->battery_percent = -1;
  if (percent && charging >= 0 && json_node_get_int(percent) >= 0 && json_node_get_int(percent) <= 100) {
    result->battery_percent = (int)json_node_get_int(percent);
    result->battery_charging = charging > 0;
  }
  return g_steal_pointer(&result);
}

/* The hand-in line: sending, the receipt in local time, or why Manage did
 * not accept it; NULL when there is nothing to say. */
static gchar *dock_handin_text(const DockHandin *handin) {
  if (!handin->enabled) return NULL;
  if (handin->pending) return g_strdup(S.hand_in_sending);
  if (handin->error) return g_strdup(S.hand_in_not_accepted);
  if (handin->received_at_ms <= 0) return NULL;
  g_autoptr(GDateTime) at = g_date_time_new_from_unix_local(handin->received_at_ms / 1000);
  if (!at) return NULL;
  g_autofree gchar *clock = g_date_time_format(at, "%H:%M");
  return handin->files == 1 ? g_strdup_printf(S.handed_in_one, clock)
                            : g_strdup_printf(S.handed_in_many, clock, handin->files);
}

/* `open` reply: TRUE when ok; *started reports the broker's flag. */
static gboolean dock_open_parse(JsonNode *reply, gboolean *started) {
  JsonObject *object = reply && JSON_NODE_HOLDS_OBJECT(reply) ? json_node_get_object(reply) : NULL;
  int value = dock_boolean(object, "started");
  *started = value > 0;
  return object != NULL;
}

/* Student-facing text for a broker error code or transport failure. */
static const char *dock_error_message(const char *code) {
  if (g_strcmp0(code, "not_allowed") == 0) return S.err_not_allowed;
  if (g_strcmp0(code, "unavailable") == 0) return S.err_unavailable;
  if (g_strcmp0(code, "failed") == 0) return S.err_failed;
  if (g_strcmp0(code, "unauthorized") == 0) return S.err_unauthorized;
  if (g_strcmp0(code, "connection") == 0) return S.err_connection;
  if (g_strcmp0(code, "too_large") == 0) return S.err_too_large;
  if (g_strcmp0(code, "too_many_files") == 0) return S.err_too_many_files;
  if (g_strcmp0(code, "screen_reader") == 0) return S.screen_reader_failed;
  return S.err_generic;
}

/* The short code the student reads to the invigilator. L: this computer,
 * S: the school server, A: an app, O: opening an item, T: tools.
 * The Console lists them (web/src/simple/exams/examSittingModel.ts). */
static const char *dock_error_code(const char *code) {
  if (g_strcmp0(code, "not_allowed") == 0) return "O3";
  if (g_strcmp0(code, "unavailable") == 0) return "O2";
  if (g_strcmp0(code, "unauthorized") == 0) return "L2";
  if (g_strcmp0(code, "connection") == 0) return "L1";
  if (g_strcmp0(code, "screen_reader") == 0) return "T1";
  return "O1";
}

/* ------------------------------------------------------------------------
 * Problem banner: one at a time, the most serious first. It stays until
 * its cause is gone or, for something that happened once, the student
 * closes it.
 * ---------------------------------------------------------------------- */
typedef struct {
  gboolean refused;     /* the broker refused the dock */
  gboolean lost;        /* the dock lost the broker after having had it */
  const char *stopped;  /* label of an item that stopped */
  const char *action;   /* error code of the last failed request */
  gboolean battery_low; /* nearly empty, not charging, not closed yet */
  DockServer server;
} DockProblems;

typedef struct {
  gchar *text;
  const char *code;
  gboolean dismissable;
  gboolean local;       /* trouble on this computer, not the server */
} DockBanner;

static void dock_banner_clear(DockBanner *banner) {
  g_clear_pointer(&banner->text, g_free);
  banner->code = NULL;
  banner->dismissable = banner->local = FALSE;
}

/* FALSE (and an empty banner) when there is nothing to say. */
static gboolean dock_banner_choose(const DockProblems *problems, DockBanner *banner) {
  dock_banner_clear(banner);
  if (problems->refused || problems->lost) {
    const char *code = problems->refused ? "unauthorized" : "connection";
    banner->text = g_strdup(dock_error_message(code));
    banner->code = dock_error_code(code);
    banner->local = TRUE;
  } else if (problems->stopped) {
    banner->text = g_strdup_printf(S.app_stopped, problems->stopped);
    banner->code = "A1";
    banner->dismissable = banner->local = TRUE;
  } else if (problems->action) {
    banner->text = g_strdup(dock_error_message(problems->action));
    banner->code = dock_error_code(problems->action);
    banner->dismissable = banner->local = TRUE;
  } else if (problems->battery_low) {
    /* Before the server: that one stays for as long as the network is gone. */
    banner->text = g_strdup(S.battery_low);
    banner->code = "B1";
    banner->dismissable = banner->local = TRUE;
  } else if (problems->server == DOCK_SERVER_LOST) {
    banner->text = g_strdup(S.server_lost);
    banner->code = "S1";
  }
  return banner->text != NULL;
}

/* ------------------------------------------------------------------------
 * Help button: what it says next to itself.
 * ---------------------------------------------------------------------- */
typedef struct {
  const char *status; /* NULL: nothing */
  const char *css;    /* "sent", "undelivered" or "seen" */
} DockHelpView;

/* `asking`: a press is on its way to the broker; `refused`: the broker
 * did not take the last press; `seen_for_s`: how long "gezien" has shown. */
static DockHelpView dock_help_view(gboolean connected, gboolean asking, gboolean refused, DockHelp help,
                                   gint64 seen_for_s) {
  const DockHelpView sent = { S.help_sent, "sent" }, undelivered = { S.help_undelivered, "undelivered" };
  if (asking) return sent;
  /* Without the broker the dock cannot know the request arrives. */
  if (!connected) return help == DOCK_HELP_SENT || refused ? undelivered : (DockHelpView){ NULL, NULL };
  switch (help) {
  case DOCK_HELP_SENT: return sent;
  case DOCK_HELP_UNDELIVERED: return undelivered;
  case DOCK_HELP_SEEN:
    if (seen_for_s < DOCK_SEEN_SHOWN_S) return (DockHelpView){ S.help_seen, "seen" };
    break;
  default:
    if (refused) return undelivered;
    break;
  }
  return (DockHelpView){ NULL, NULL };
}

/* ------------------------------------------------------------------------
 * Countdown
 * ---------------------------------------------------------------------- */
typedef enum { DOCK_TIME_NORMAL, DOCK_TIME_FINAL, DOCK_TIME_ENDED } DockTimePhase;

/* A start or end as "14:05". The times arrive on this computer's clock,
 * worked out from the time left, and the agent counts that from Manage's
 * answer less the whole round trip: an end Manage set at 14:05:00 arrives
 * a few milliseconds before it. Rounded to the second first, so it still
 * reads 14:05 (and 14:04:31 still reads 14:04). */
static gchar *dock_clock(gint64 ms) {
  g_autoptr(GDateTime) time = g_date_time_new_from_unix_local((ms + 500) / 1000);
  return time ? g_date_time_format(time, "%H:%M") : g_strdup("--:--");
}

/* "52 min", "2 h" or "1 h 52 min": short enough to read at a glance. */
static gchar *dock_duration_text(int minutes) {
  if (minutes < 60) return g_strdup_printf(S.duration_minutes, minutes);
  if (minutes % 60 == 0) return g_strdup_printf(S.duration_hours, minutes / 60);
  return g_strdup_printf(S.duration_hours_minutes, minutes / 60, minutes % 60);
}

/* The countdown in local time: *left is the time left ("1 h 52 min left",
 * rounded up to whole minutes so it never claims less time than remains)
 * and *ends the end ("Ends 14:05"); NULL *ends when the end is unknown.
 * In the last minute *left counts seconds, rounded up to `second_step` (1
 * on screen; the accessible label uses 10 so a screen reader is not
 * interrupted every second). Returns the accessible text, "Ends 14:05 ·
 * 1 h 52 min left". FINAL in the last five minutes. */
static gchar *dock_countdown_parts(gint64 now_ms, gint64 ends_ms, int second_step, DockTimePhase *phase,
                                   int *minutes, gchar **left, gchar **ends) {
  *minutes = 0;
  *phase = DOCK_TIME_NORMAL;
  *ends = NULL;
  if (ends_ms <= 0) {
    *left = g_strdup(S.countdown_unknown);
    return g_strdup(S.countdown_unknown);
  }
  g_autofree gchar *clock = dock_clock(ends_ms);
  if (now_ms >= ends_ms) {
    *phase = DOCK_TIME_ENDED;
    *left = g_strdup(S.countdown_up);
    *ends = g_strdup_printf(S.countdown_ended_at, clock);
    return g_strdup_printf(S.countdown_ended, clock);
  }
  gint64 rounded = (ends_ms - now_ms + 59999) / 60000;
  *minutes = rounded > G_MAXINT ? G_MAXINT : (int)rounded;
  if (*minutes <= DOCK_FINAL_MINUTES) *phase = DOCK_TIME_FINAL;
  *ends = g_strdup_printf(S.countdown_ends, clock);
  gint64 step = MAX(second_step, 1) * 1000;
  gint64 seconds = (ends_ms - now_ms + step - 1) / step * (step / 1000);
  if (seconds < 60) {
    *left = g_strdup_printf(S.countdown_seconds_left, (int)seconds);
    return g_strdup_printf(S.countdown_seconds, clock, (int)seconds);
  }
  g_autofree gchar *duration = dock_duration_text(*minutes);
  *left = g_strdup_printf(S.countdown_left, duration);
  return g_strdup_printf(S.countdown, clock, duration);
}

/* Only the accessible text (the UI uses the parts; the model tests this). */
G_GNUC_UNUSED static gchar *dock_countdown_text(gint64 now_ms, gint64 ends_ms, int second_step,
                                                DockTimePhase *phase, int *minutes) {
  g_autofree gchar *left = NULL, *ends = NULL;
  return dock_countdown_parts(now_ms, ends_ms, second_step, phase, minutes, &left, &ends);
}

/* ------------------------------------------------------------------------
 * Warnings and notices: "save your work" at 15, 5 and 1 minutes, and a
 * notice when the end time changes. The dock learns the end time from the
 * broker, which reads the sitting stored on this computer, so a notice only
 * appears once this computer has the new deadline.
 *
 * Two end times arrive: the end on this computer's clock (`ends_at_unix_ms`,
 * worked out from the time left at every read, so it moves by milliseconds
 * between reads and by seconds when Manage's answer corrects the count) and
 * the seat's end as Manage stored it (`set_ends_at_unix_ms`, to the second).
 * Countdown and warnings follow the first; only a change of the second is
 * a change of the end time, because only a teacher makes one.
 * ---------------------------------------------------------------------- */
static const int dock_warning_minutes[] = { 15, 5, 1 };

typedef struct {
  gint64 ends_ms; /* the end time the warnings are armed for; 0 before the first */
  gint64 set_ms;  /* Manage's end for the seat they were armed with; 0: not told */
  guint given;    /* bit i: dock_warning_minutes[i] was given (or had passed) */
} DockWarnings;

typedef enum { DOCK_NOTICE_NONE, DOCK_NOTICE_WARNING, DOCK_NOTICE_EXTENDED, DOCK_NOTICE_CHANGED } DockNotice;

/* Bit i set when dock_warning_minutes[i] has been reached at now_ms. */
static guint dock_warnings_reached(gint64 now_ms, gint64 ends_ms) {
  guint reached = 0;
  for (guint i = 0; i < G_N_ELEMENTS(dock_warning_minutes); i++)
    if (ends_ms - now_ms <= (gint64)dock_warning_minutes[i] * 60000) reached |= 1u << i;
  return reached;
}

/* One step per tick with the end times the dock knows (`set_ms`: Manage's,
 * 0 when not told). Returns what to show, with its text in *text. The first
 * end time arms the warnings silently (thresholds already reached are not
 * given late). A new end from Manage re-arms every threshold that is ahead
 * again; an extension shows its own notice, never a warning in the same
 * step. The end on this computer's clock alone moving is no notice. */
static DockNotice dock_warnings_step(DockWarnings *warnings, gint64 now_ms, gint64 ends_ms, gint64 set_ms,
                                     gchar **text) {
  *text = NULL;
  if (ends_ms <= 0) return DOCK_NOTICE_NONE;
  guint reached = dock_warnings_reached(now_ms, ends_ms);
  if (warnings->ends_ms <= 0) {
    warnings->ends_ms = ends_ms;
    warnings->set_ms = set_ms;
    warnings->given = reached;
    return DOCK_NOTICE_NONE;
  }
  warnings->ends_ms = ends_ms;
  gint64 delta = 0;
  if (set_ms > 0) {
    if (warnings->set_ms > 0) delta = set_ms - warnings->set_ms;
    warnings->set_ms = set_ms;
  }
  if (delta != 0) {
    g_autofree gchar *clock = dock_clock(ends_ms);
    if (delta > 0) {
      gint64 extra = MAX((delta + 30000) / 60000, 1);
      warnings->given = reached;
      *text = extra == 1 ? g_strdup_printf(S.extra_one, clock)
                         : g_strdup_printf(S.extra_many, (int)MIN(extra, G_MAXINT), clock);
      return DOCK_NOTICE_EXTENDED;
    }
    warnings->given &= reached;
    if (!(reached & ~warnings->given)) {
      *text = g_strdup_printf(S.end_changed, clock);
      return DOCK_NOTICE_CHANGED;
    }
  }
  guint due = reached & ~warnings->given;
  if (!due || now_ms >= ends_ms) {
    warnings->given |= reached;
    return DOCK_NOTICE_NONE;
  }
  warnings->given |= reached;
  gint64 left = (ends_ms - now_ms + 59999) / 60000;
  *text = left <= 1 ? g_strdup(S.warn_one) : g_strdup_printf(S.warn_many, (int)MIN(left, G_MAXINT));
  return DOCK_NOTICE_WARNING;
}

/* ------------------------------------------------------------------------
 * End screen: what the locked screen after a sitting says.
 * ---------------------------------------------------------------------- */
typedef enum { DOCK_END_TIME, DOCK_END_INVIGILATOR } DockEnd;

/* `--end-screen time|invigilator`, as tiaris-exam-end@.service passes it. */
static gboolean dock_end_parse(const char *text, DockEnd *end) {
  if (g_strcmp0(text, "time") == 0) *end = DOCK_END_TIME;
  else if (g_strcmp0(text, "invigilator") == 0) *end = DOCK_END_INVIGILATOR;
  else return FALSE;
  return TRUE;
}

static const char *dock_end_title(DockEnd end) {
  return end == DOCK_END_TIME ? S.end_time_title : S.end_invigilator_title;
}

/* ------------------------------------------------------------------------
 * Waiting and welcome cards
 * ---------------------------------------------------------------------- */
/* "Biology 5A starts at 10:00 on PC-07". */
static gchar *dock_waiting_title(const DockState *state) {
  g_autofree gchar *clock = dock_clock(state->starts_at_ms);
  return g_strdup_printf(S.waiting_title, state->sitting_name, clock, state->computer_name);
}

/* "4 min to go." (rounded up, like the countdown), then "Starting any moment
 * now." once the start has passed; *bar gets the bar's short form. */
static gchar *dock_waiting_left(gint64 now_ms, gint64 starts_ms, gchar **bar) {
  g_autofree gchar *clock = dock_clock(starts_ms);
  if (now_ms >= starts_ms) {
    *bar = g_strdup_printf(S.waiting_countdown_soon, clock);
    return g_strdup(S.waiting_soon);
  }
  gint64 left = (starts_ms - now_ms + 59999) / 60000;
  int minutes = left > G_MAXINT ? G_MAXINT : (int)left;
  *bar = g_strdup_printf(S.waiting_countdown, clock, minutes);
  return g_strdup_printf(S.waiting_left, minutes);
}

/* The welcome card's body: the end, what is allowed, switching, saving and
 * accessibility, one sentence per line. */
static gchar *dock_welcome_text(const DockState *state) {
  g_autofree gchar *clock = dock_clock(state->ends_at_ms);
  g_autoptr(GString) allowed = g_string_new(NULL);
  gboolean files = FALSE, websites = FALSE;
  for (guint i = 0; i < state->items->len; i++) {
    const DockItem *item = state->items->pdata[i];
    if (allowed->len) g_string_append(allowed, ", ");
    g_string_append(allowed, item->label);
    files |= item->kind == DOCK_KIND_APP;
    websites |= item->kind == DOCK_KIND_WEBSITE;
  }
  GString *text = g_string_new(NULL);
  g_string_append_printf(text, S.welcome_end, clock);
  if (allowed->len) {
    g_string_append_c(text, '\n');
    g_string_append_printf(text, S.welcome_allowed, allowed->str);
  }
  g_string_append_printf(text, "\n%s", S.welcome_switch);
  if (dock_browser_count(state->items)) g_string_append_printf(text, "\n%s", S.welcome_websites);
  if (files) g_string_append_printf(text, "\n%s", S.welcome_save_files);
  if (websites) g_string_append_printf(text, "\n%s", S.welcome_save_web);
  g_string_append_printf(text, "\n%s", S.welcome_a11y);
  return g_string_free(text, FALSE);
}

/* ------------------------------------------------------------------------
 * Broker connection (used only from the worker thread in the UI build).
 * ---------------------------------------------------------------------- */
static const char *dock_socket_path = DOCK_SOCKET_PATH;
/* The real broker runs as root. Test builds also accept their own uid. */
#ifdef TIARIS_DOCK_TEST_BROKER
static gboolean dock_peer_trusted(uid_t uid) { return uid == 0 || uid == geteuid(); }
#else
static gboolean dock_peer_trusted(uid_t uid) { return uid == 0; }
#endif

typedef struct {
  int fd;
  gboolean used; /* a request already succeeded on this connection */
} DockConnection;

static void dock_connection_close(DockConnection *connection) {
  if (connection->fd >= 0) close(connection->fd);
  connection->fd = -1;
  connection->used = FALSE;
}

static gboolean dock_connection_open(DockConnection *connection) {
  struct sockaddr_un address = { .sun_family = AF_UNIX };
  struct ucred credentials;
  socklen_t size = sizeof credentials;
  if (connection->fd >= 0) return TRUE;
  if (strlen(dock_socket_path) >= sizeof address.sun_path) return FALSE;
  g_strlcpy(address.sun_path, dock_socket_path, sizeof address.sun_path);
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return FALSE;
  if (connect(fd, (struct sockaddr *)&address, sizeof address) != 0 ||
      getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &size) != 0 ||
      !dock_peer_trusted(credentials.uid)) {
    close(fd);
    return FALSE;
  }
  connection->fd = fd;
  connection->used = FALSE;
  return TRUE;
}

static void dock_set_timeout(int fd, guint seconds) {
  struct timeval timeout = { .tv_sec = seconds };
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
}

/* One request, one reply. A connection the broker closed while idle is
 * reopened once, but only when the request provably was not delivered
 * (send failed) or the broker closed it without replying at all. On any
 * other failure the connection is closed and NULL returned. */
static gchar *dock_exchange(DockConnection *connection, const char *request, guint timeout_s) {
  for (int attempt = 0; attempt < 2; attempt++) {
    if (!dock_connection_open(connection)) return NULL;
    gboolean reused = connection->used;
    gchar *reply = NULL;
    dock_set_timeout(connection->fd, timeout_s);
    DockIo sent = dock_frame_write(connection->fd, request);
    DockIo io = sent == DOCK_IO_OK ? dock_frame_read(connection->fd, &reply) : sent;
    if (io == DOCK_IO_OK) {
      connection->used = TRUE;
      return reply;
    }
    /* Never after a timeout or a partial reply: the broker may have acted. */
    gboolean retry = reused && (sent != DOCK_IO_OK || io == DOCK_IO_CLOSED);
    dock_connection_close(connection);
    if (!retry) return NULL;
  }
  return NULL;
}

#ifndef TIARIS_DOCK_NO_UI
/* ========================================================================
 * User interface (GTK4)
 * ====================================================================== */
#include <gtk/gtk.h>
#include <sys/prctl.h>

typedef enum { JOB_STATE, JOB_OPEN, JOB_A11Y, JOB_HANDIN, JOB_A11Y_PRESET, JOB_WELCOME, JOB_HELP } JobKind;

typedef struct {
  JobKind kind;
  gchar *request, *item_id;
  gboolean a11y_value;
  /* results */
  gboolean transport_ok;
  DockReply reply;
  gchar *error;
  DockState *state;
  gboolean started;
  DockHelp help;
} Job;

static void job_free(Job *job) {
  g_free(job->request);
  g_free(job->item_id);
  g_free(job->error);
  dock_state_free(job->state);
  g_free(job);
}

enum { TOGGLE_SCREEN_READER, TOGGLE_MAGNIFIER, TOGGLE_HIGH_CONTRAST, TOGGLE_LARGE_TEXT, TOGGLE_LARGER_TEXT,
       TOGGLE_COUNT };

/* Handled by the compositor, shown as a hint. */
static const char *const toggle_shortcut[TOGGLE_COUNT] = {
  [TOGGLE_SCREEN_READER] = "Super+Alt+S",
  [TOGGLE_MAGNIFIER] = "Super+Alt+8",
  [TOGGLE_HIGH_CONTRAST] = "Super+Alt+H",
  [TOGGLE_LARGE_TEXT] = "Super+Alt+T",
  /* Super+Alt+T cycles normal, large, larger. */
  [TOGGLE_LARGER_TEXT] = "Super+Alt+T",
};

static const char *toggle_label(int which) {
  switch (which) {
  case TOGGLE_SCREEN_READER: return S.screen_reader;
  case TOGGLE_MAGNIFIER: return S.magnifier;
  case TOGGLE_HIGH_CONTRAST: return S.high_contrast;
  case TOGGLE_LARGER_TEXT: return S.larger_text;
  default: return S.large_text;
  }
}

static struct {
  GtkWidget *window, *bar, *sitting, *items_box, *status, *notice, *countdown;
  GtkWidget *menu_button, *toggles[TOGGLE_COUNT], *handin_button, *handin_label;
  GtkWidget *more_box; /* the More menu's item buttons */
  /* The Web Browser menu button (NULL without websites), its popover's
   * entries, and in More the websites under their heading, then a separator. */
  GtkWidget *browser_button, *browser_box, *more_websites, *more_separator;
  GHashTable *browser_entries; /* item id -> GtkButton in the Web Browser menu */
  gchar *browser_current;      /* the page the browser last showed in front */
  GHashTable *icon_files;      /* icon_file path -> GdkPaintable, or NULL: not loadable */
  /* The waiting card (before the start) and the welcome card (once). */
  GtkWidget *cards, *waiting_card, *waiting_title, *waiting_left, *welcome_card, *welcome_heading, *welcome_body;
  GtkWidget *welcome_dismiss;
  gboolean waiting, welcome_done;
  gint64 starts_at_ms;
  GtkWidget *banner, *banner_text, *banner_close, *help_button, *help_status, *battery;
  int battery_closed; /* the low-battery stage whose banner the student closed; 0: none */
  GHashTable *buttons; /* item id -> GtkButton in the bar */
  GHashTable *menu_buttons; /* item id -> GtkButton in the More menu */
  GSettings *applications, *a11y_interface, *interface;
  DockState *state;
  gboolean connected, state_pending, open_pending, handin_pending, syncing, items_focused_once;
  gint64 ends_at_ms, set_ends_ms;
  DockTimePhase phase;
  DockWarnings warnings;
  guint status_timeout, notice_timeout;
  GAsyncQueue *jobs;
  /* screen reader reconciliation with the broker */
  gboolean a11y_pending, a11y_failure_shown;
  gint64 a11y_last_attempt_us;
  /* the last preset this dock applied (the broker may not have recorded it),
   * the last one the broker recorded, and a record on its way */
  gchar *preset_applied, *preset_recorded;
  gboolean preset_recording;
  /* problems and help (see dock_banner_choose and dock_help_view) */
  gboolean ever_connected, refused, help_asking, help_refused;
  /* state polls that failed in a row; the waiting screen seen; welcome_done unsent */
  guint lost_polls;
  gboolean saw_waiting, welcome_unsent;
  gchar *stopped_id, *action_error, *banner_shown;
  const char *banner_code_shown;
  GtkWidget *lost_focus; /* weak: the focus greying took, given back on reconnect */
  DockHelp help;
  gint64 seen_since_us;
} D;

/* ---------- countdown widget ----------
 * A focusable leaf with the "timer" role, so Tab reaches it and the screen
 * reader reads it. (A focusable GtkBox never takes focus itself.) */
#define DOCK_TYPE_TIMER (dock_timer_get_type())
G_DECLARE_FINAL_TYPE(DockTimer, dock_timer, DOCK, TIMER, GtkWidget)
struct _DockTimer {
  GtkWidget parent_instance;
  GtkWidget *box, *left, *ends; /* "1 h 52 min left" large, "Ends 14:05" small */
  gchar *text; /* the accessible text last set */
};
G_DEFINE_FINAL_TYPE(DockTimer, dock_timer, GTK_TYPE_WIDGET)

static void dock_timer_dispose(GObject *object) {
  g_clear_pointer(&DOCK_TIMER(object)->box, gtk_widget_unparent);
  g_clear_pointer(&DOCK_TIMER(object)->text, g_free);
  G_OBJECT_CLASS(dock_timer_parent_class)->dispose(object);
}

static void dock_timer_class_init(DockTimerClass *klass) {
  G_OBJECT_CLASS(klass)->dispose = dock_timer_dispose;
  gtk_widget_class_set_layout_manager_type(GTK_WIDGET_CLASS(klass), GTK_TYPE_BIN_LAYOUT);
  gtk_widget_class_set_accessible_role(GTK_WIDGET_CLASS(klass), GTK_ACCESSIBLE_ROLE_TIMER);
}

static void dock_timer_init(DockTimer *timer) {
  timer->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  timer->left = gtk_label_new(NULL);
  timer->ends = gtk_label_new(NULL);
  gtk_widget_add_css_class(timer->left, "countdown-left");
  gtk_widget_add_css_class(timer->ends, "countdown-ends");
  gtk_widget_set_valign(timer->ends, GTK_ALIGN_BASELINE_CENTER);
  gtk_widget_set_valign(timer->left, GTK_ALIGN_BASELINE_CENTER);
  gtk_box_append(GTK_BOX(timer->box), timer->left);
  gtk_box_append(GTK_BOX(timer->box), timer->ends);
  gtk_widget_set_parent(timer->box, GTK_WIDGET(timer));
  gtk_widget_set_focusable(GTK_WIDGET(timer), TRUE);
}

/* Shows the parts; the accessible label (`text`, the full spoken text)
 * changes only when it does, so the screen reader is not interrupted every
 * second. */
static void dock_timer_set(DockTimer *timer, const char *text, const char *left, const char *ends) {
  if (g_strcmp0(gtk_label_get_text(GTK_LABEL(timer->left)), left) != 0)
    gtk_label_set_text(GTK_LABEL(timer->left), left);
  if (g_strcmp0(gtk_label_get_text(GTK_LABEL(timer->ends)), ends ? ends : "") != 0)
    gtk_label_set_text(GTK_LABEL(timer->ends), ends ? ends : "");
  gtk_widget_set_visible(timer->ends, ends != NULL);
  if (g_strcmp0(timer->text, text) == 0) return;
  g_free(timer->text);
  timer->text = g_strdup(text);
  gtk_accessible_update_property(GTK_ACCESSIBLE(timer), GTK_ACCESSIBLE_PROPERTY_LABEL, text, -1);
}

/* ---------- item icons ----------
 * A presentational leaf that fills its icon's path in the widget's colour.
 * CSS sizes it (min-width/min-height in em), so it grows with large text. */
#define DOCK_TYPE_ICON (dock_icon_get_type())
G_DECLARE_FINAL_TYPE(DockIcon, dock_icon, DOCK, ICON, GtkWidget)
struct _DockIcon {
  GtkWidget parent_instance;
  GskPath *path;
};
G_DEFINE_FINAL_TYPE(DockIcon, dock_icon, GTK_TYPE_WIDGET)

static void dock_icon_snapshot(GtkWidget *widget, GtkSnapshot *snapshot) {
  DockIcon *self = DOCK_ICON(widget);
  float width = gtk_widget_get_width(widget), height = gtk_widget_get_height(widget);
  float size = MIN(width, height);
  GdkRGBA color;
  if (!self->path || size <= 0) return;
  gtk_widget_get_color(widget, &color);
  gtk_snapshot_save(snapshot);
  gtk_snapshot_translate(snapshot, &GRAPHENE_POINT_INIT((width - size) / 2, (height - size) / 2));
  gtk_snapshot_scale(snapshot, size / 16, size / 16);
  gtk_snapshot_append_fill(snapshot, self->path, GSK_FILL_RULE_EVEN_ODD, &color);
  gtk_snapshot_restore(snapshot);
}

static void dock_icon_finalize(GObject *object) {
  g_clear_pointer(&DOCK_ICON(object)->path, gsk_path_unref);
  G_OBJECT_CLASS(dock_icon_parent_class)->finalize(object);
}

static void dock_icon_class_init(DockIconClass *klass) {
  G_OBJECT_CLASS(klass)->finalize = dock_icon_finalize;
  GTK_WIDGET_CLASS(klass)->snapshot = dock_icon_snapshot;
  gtk_widget_class_set_css_name(GTK_WIDGET_CLASS(klass), "dockicon");
  gtk_widget_class_set_accessible_role(GTK_WIDGET_CLASS(klass), GTK_ACCESSIBLE_ROLE_PRESENTATION);
}

static void dock_icon_init(DockIcon *self) {
  (void)self;
}

static GtkWidget *dock_icon_new(const char *name) {
  DockIcon *self = g_object_new(DOCK_TYPE_ICON, NULL);
  for (gsize i = 0; i < G_N_ELEMENTS(dock_icons); i++)
    if (g_strcmp0(name, dock_icons[i].name) == 0) self->path = gsk_path_parse(dock_icons[i].path);
  if (!self->path) g_warning("tiaris-exam-dock: icon %s has no path", name);
  return GTK_WIDGET(self);
}

/* ---------- the item row ----------
 * Lays its item buttons out left to right at their natural width. Buttons
 * that do not fit are hidden (child-visible FALSE) and the "More" menu
 * button after the last shown one lists them, so at large text or with
 * many websites every item stays reachable and no label shrinks to dots.
 * The row can shrink to the More button alone. */
#define DOCK_TYPE_ITEMS (dock_items_get_type())
G_DECLARE_FINAL_TYPE(DockItems, dock_items, DOCK, ITEMS, GtkWidget)
struct _DockItems {
  GtkWidget parent_instance;
  GtkWidget *more; /* GtkMenuButton, always the last child */
  int hidden;      /* items hidden by the last allocation, -1 before one */
  guint sync;      /* idle source that updates focus and the More menu */
  gboolean refocus; /* a hidden button had the focus: More takes it */
};
G_DEFINE_FINAL_TYPE(DockItems, dock_items, GTK_TYPE_WIDGET)
#define DOCK_ITEMS_SPACING 4

static void items_overflow_sync(void);

static gboolean dock_items_sync(gpointer data) {
  DOCK_ITEMS(data)->sync = 0;
  items_overflow_sync();
  return G_SOURCE_REMOVE;
}

static void dock_items_measure(GtkWidget *widget, GtkOrientation orientation, int for_size, int *minimum,
                               int *natural, int *minimum_baseline, int *natural_baseline) {
  DockItems *self = DOCK_ITEMS(widget);
  int count = 0, more_min, more_nat;
  (void)for_size;
  *minimum = *natural = 0;
  *minimum_baseline = *natural_baseline = -1;
  gtk_widget_measure(self->more, orientation, -1, &more_min, &more_nat, NULL, NULL);
  for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child)) {
    int child_min, child_nat;
    if (child == self->more || !gtk_widget_get_visible(child)) continue;
    gtk_widget_measure(child, orientation, -1, &child_min, &child_nat, NULL, NULL);
    if (orientation == GTK_ORIENTATION_HORIZONTAL) {
      *natural += child_nat + (count ? DOCK_ITEMS_SPACING : 0);
    } else {
      *minimum = MAX(*minimum, child_min);
      *natural = MAX(*natural, child_nat);
    }
    count++;
  }
  if (orientation == GTK_ORIENTATION_HORIZONTAL) {
    *minimum = count ? more_nat : 0;
  } else {
    *minimum = MAX(*minimum, more_min);
    *natural = MAX(*natural, more_nat);
  }
}

static void dock_items_place(GtkWidget *child, int x, int width, int height) {
  int min, nat;
  gtk_widget_measure(child, GTK_ORIENTATION_VERTICAL, width, &min, &nat, NULL, NULL);
  int h = MIN(MAX(min, nat), height);
  gtk_widget_size_allocate(child, &(GtkAllocation){ x, (height - h) / 2, width, h }, -1);
}

static void dock_items_size_allocate(GtkWidget *widget, int width, int height, int baseline) {
  DockItems *self = DOCK_ITEMS(widget);
  int total = 0, count = 0, more_min, more_nat, x = 0, hidden = 0;
  gboolean full = FALSE;
  GtkRoot *root = gtk_widget_get_root(widget);
  GtkWidget *focus = root ? gtk_root_get_focus(root) : NULL;
  (void)baseline;
  gtk_widget_measure(self->more, GTK_ORIENTATION_HORIZONTAL, -1, &more_min, &more_nat, NULL, NULL);
  for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child)) {
    int child_min, child_nat;
    if (child == self->more || !gtk_widget_get_visible(child)) continue;
    gtk_widget_measure(child, GTK_ORIENTATION_HORIZONTAL, -1, &child_min, &child_nat, NULL, NULL);
    total += child_nat + (count++ ? DOCK_ITEMS_SPACING : 0);
  }
  /* Room for the More button only when something must move into it. */
  int room = total <= width ? width : width - more_nat - DOCK_ITEMS_SPACING;
  for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child)) {
    int child_min, child_nat;
    if (child == self->more || !gtk_widget_get_visible(child)) continue;
    gtk_widget_measure(child, GTK_ORIENTATION_HORIZONTAL, -1, &child_min, &child_nat, NULL, NULL);
    /* Items keep their order: once one does not fit, the rest go too. The
     * first that does not fit is still shown, shortened, when at least half
     * of it fits, so no wide gap is left before More. */
    int fits = full ? 0 : x + child_nat <= room ? child_nat
               : room - x >= MAX(child_min, child_nat / 2) ? room - x : 0;
    full = full || fits < child_nat;
    if (fits) {
      gtk_widget_set_child_visible(child, TRUE);
      dock_items_place(child, x, fits, height);
      x += fits + DOCK_ITEMS_SPACING;
    } else {
      /* Hiding drops the focus; remember it for More (a menu button's
       * focus is on its inner button). */
      if (focus && gtk_widget_get_child_visible(child) && (focus == child || gtk_widget_is_ancestor(focus, child)))
        self->refocus = TRUE;
      gtk_widget_set_child_visible(child, FALSE);
      hidden++;
    }
  }
  gtk_widget_set_child_visible(self->more, hidden > 0);
  if (hidden) dock_items_place(self->more, x, more_nat, height);
  if ((hidden != self->hidden || self->refocus) && !self->sync) self->sync = g_idle_add(dock_items_sync, self);
  self->hidden = hidden;
}

static void dock_items_dispose(GObject *object) {
  DockItems *self = DOCK_ITEMS(object);
  GtkWidget *child;
  g_clear_handle_id(&self->sync, g_source_remove);
  while ((child = gtk_widget_get_first_child(GTK_WIDGET(self)))) gtk_widget_unparent(child);
  self->more = NULL;
  G_OBJECT_CLASS(dock_items_parent_class)->dispose(object);
}

static void dock_items_class_init(DockItemsClass *klass) {
  G_OBJECT_CLASS(klass)->dispose = dock_items_dispose;
  GTK_WIDGET_CLASS(klass)->measure = dock_items_measure;
  GTK_WIDGET_CLASS(klass)->size_allocate = dock_items_size_allocate;
  gtk_widget_class_set_accessible_role(GTK_WIDGET_CLASS(klass), GTK_ACCESSIBLE_ROLE_GROUP);
}

static void dock_items_init(DockItems *self) {
  self->hidden = -1;
  self->more = gtk_menu_button_new();
  gtk_widget_set_parent(self->more, GTK_WIDGET(self));
  gtk_widget_set_child_visible(self->more, FALSE);
}

/* Item buttons, in order, before the More button. */
static void dock_items_append(DockItems *self, GtkWidget *button) {
  gtk_widget_insert_before(button, GTK_WIDGET(self), self->more);
}

static void dock_items_clear(DockItems *self) {
  GtkWidget *child = gtk_widget_get_first_child(GTK_WIDGET(self));
  while (child && child != self->more) {
    GtkWidget *next = gtk_widget_get_next_sibling(child);
    gtk_widget_unparent(child);
    child = next;
  }
  self->hidden = -1;
  gtk_widget_queue_resize(GTK_WIDGET(self));
}

/* ---------- worker thread ---------- */
static gboolean job_done(gpointer data);

static gpointer worker(gpointer unused) {
  (void)unused;
  DockConnection connection = { .fd = -1 };
  for (;;) {
    Job *job = g_async_queue_pop(D.jobs);
    g_autofree gchar *text = dock_exchange(&connection, job->request, job->kind == JOB_STATE ? 2 : 20);
    job->transport_ok = text != NULL;
    if (text) {
      g_autoptr(JsonNode) root = NULL;
      job->reply = dock_reply_parse(text, &root, &job->error);
      if (job->reply == DOCK_REPLY_OK && job->kind == JOB_STATE) {
        g_autofree gchar *why = NULL;
        job->state = dock_state_parse(root, &why);
        if (!job->state) {
          g_warning("tiaris-exam-dock: invalid state reply (%s)", why);
          job->reply = DOCK_REPLY_INVALID;
        }
      } else if (job->reply == DOCK_REPLY_OK && job->kind == JOB_OPEN) {
        dock_open_parse(root, &job->started);
      } else if (job->reply == DOCK_REPLY_OK && job->kind == JOB_HELP) {
        job->help = dock_help_reply_parse(root);
      }
      /* An unparseable reply means the stream can no longer be trusted. */
      if (job->reply == DOCK_REPLY_INVALID) dock_connection_close(&connection);
    }
    g_idle_add(job_done, job);
  }
  return NULL;
}

static void enqueue(JobKind kind, gchar *request, const char *item_id, gboolean a11y_value) {
  Job *job = g_new0(Job, 1);
  job->kind = kind;
  job->request = request;
  job->item_id = g_strdup(item_id);
  job->a11y_value = a11y_value;
  g_async_queue_push(D.jobs, job);
}

/* ---------- status line ----------
 * The items keep priority over the status: the label asks for at most 20
 * characters of its own (ellipsized) and shows the rest of its text in
 * whatever room the items leave, so a message never pushes items into More. */
static void status_set_text(const char *text) {
  glong length = text ? g_utf8_strlen(text, -1) : 0;
  gtk_label_set_text(GTK_LABEL(D.status), text ? text : "");
  gtk_label_set_width_chars(GTK_LABEL(D.status), (int)MIN(length, 20));
}

static gboolean status_clear(gpointer unused) {
  (void)unused;
  D.status_timeout = 0;
  status_set_text(D.connected || D.ever_connected ? "" : S.connecting);
  gtk_widget_remove_css_class(D.status, "error");
  return G_SOURCE_REMOVE;
}

static void status_show(const char *text, gboolean error, gboolean announce) {
  if (D.status_timeout) g_source_remove(D.status_timeout);
  D.status_timeout = g_timeout_add_seconds(6, status_clear, NULL);
  status_set_text(text);
  if (error) gtk_widget_add_css_class(D.status, "error");
  else gtk_widget_remove_css_class(D.status, "error");
  if (announce)
    gtk_accessible_announce(GTK_ACCESSIBLE(D.window), text,
                            error ? GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_HIGH
                                  : GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_MEDIUM);
}

/* ---------- notices ----------
 * Warnings and end time changes: shown in the dock for a minute and
 * announced, never taking focus from the student's app. */
static gboolean notice_clear(gpointer unused) {
  (void)unused;
  D.notice_timeout = 0;
  gtk_widget_set_visible(D.notice, FALSE);
  return G_SOURCE_REMOVE;
}

static void notice_show(const char *text) {
  if (D.notice_timeout) g_source_remove(D.notice_timeout);
  D.notice_timeout = g_timeout_add_seconds(DOCK_NOTICE_SECONDS, notice_clear, NULL);
  gtk_label_set_text(GTK_LABEL(D.notice), text);
  gtk_accessible_update_property(GTK_ACCESSIBLE(D.notice), GTK_ACCESSIBLE_PROPERTY_LABEL, text, -1);
  gtk_widget_set_visible(D.notice, TRUE);
  gtk_accessible_announce(GTK_ACCESSIBLE(D.window), text, GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_HIGH);
}

/* ---------- problem banner ---------- */
/* The battery beside the time left: hidden without one, amber when low. */
static int battery_update(void) {
  int percent = D.state ? D.state->battery_percent : -1;
  gboolean charging = D.state && D.state->battery_charging;
  int stage = dock_battery_stage(percent, charging);
  g_autofree gchar *text = dock_battery_text(percent, charging);
  gtk_widget_set_visible(D.battery, text != NULL);
  if (text && g_strcmp0(gtk_label_get_text(GTK_LABEL(D.battery)), text) != 0) gtk_label_set_text(GTK_LABEL(D.battery), text);
  if (stage) gtk_widget_add_css_class(D.battery, "low");
  else gtk_widget_remove_css_class(D.battery, "low"), D.battery_closed = 0;
  return stage;
}

static void banner_update(void) {
  const DockItem *stopped = D.state ? dock_item_find(D.state->items, D.stopped_id) : NULL;
  int battery = battery_update();
  DockProblems problems = {
    .refused = D.refused,
    .lost = !D.connected && D.ever_connected && D.lost_polls >= DOCK_LOST_POLLS,
    .stopped = stopped ? dock_item_button_name(stopped) : NULL,
    .action = D.action_error,
    .battery_low = battery && (!D.battery_closed || battery < D.battery_closed),
    .server = D.connected && D.state ? D.state->server : DOCK_SERVER_UNKNOWN,
  };
  DockBanner banner = { 0 };
  gboolean shown = dock_banner_choose(&problems, &banner);
  g_autofree gchar *code = shown ? g_strdup_printf(S.code, banner.code) : NULL;
  g_autofree gchar *full = shown ? g_strdup_printf("%s %s.", banner.text, code) : NULL;
  gtk_widget_set_visible(D.banner, shown);
  gtk_widget_remove_css_class(D.bar, "offline");
  if (problems.lost || problems.refused) gtk_widget_add_css_class(D.bar, "offline");
  if (shown) {
    /* The code inline and bold: the bar has little width to spare. */
    g_autofree gchar *markup = g_markup_printf_escaped("%s <b>%s</b>", banner.text, code);
    gtk_label_set_markup(GTK_LABEL(D.banner_text), markup);
    gtk_widget_set_tooltip_text(D.banner, full);
    gtk_widget_set_visible(D.banner_close, banner.dismissable);
    gtk_widget_remove_css_class(D.banner, banner.local ? "server" : "local");
    gtk_widget_add_css_class(D.banner, banner.local ? "local" : "server");
    gtk_accessible_update_property(GTK_ACCESSIBLE(D.banner), GTK_ACCESSIBLE_PROPERTY_LABEL, full, -1);
    /* Read once when it appears or changes, not on every state poll. */
    if (g_strcmp0(full, D.banner_shown) != 0)
      gtk_accessible_announce(GTK_ACCESSIBLE(D.window), full, GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_HIGH);
  }
  g_free(D.banner_shown);
  D.banner_shown = g_steal_pointer(&full);
  D.banner_code_shown = banner.code;
  dock_banner_clear(&banner);
}

static void banner_dismissed(GtkButton *button, gpointer unused) {
  (void)button; (void)unused;
  if (g_strcmp0(D.banner_code_shown, "A1") == 0) g_clear_pointer(&D.stopped_id, g_free);
  else if (g_strcmp0(D.banner_code_shown, "B1") == 0)
    D.battery_closed = D.state ? dock_battery_stage(D.state->battery_percent, D.state->battery_charging) : 0;
  else g_clear_pointer(&D.action_error, g_free);
  GtkWidget *first = gtk_widget_get_first_child(D.items_box);
  gtk_widget_grab_focus(first ? first : D.help_button);
  banner_update();
}

/* ---------- help ---------- */
static void help_update(void) {
  gint64 seen_for = D.help == DOCK_HELP_SEEN ? (g_get_monotonic_time() - D.seen_since_us) / G_USEC_PER_SEC : 0;
  DockHelpView view = dock_help_view(D.connected, D.help_asking, D.help_refused, D.help, seen_for);
  const char *text = view.status ? view.status : "";
  /* Before the start there is no sitting to ask in: the invigilator is there. */
  gtk_widget_set_sensitive(D.help_button, D.connected && !D.help_asking && !D.waiting);
  if (g_strcmp0(gtk_label_get_text(GTK_LABEL(D.help_status)), text) == 0) return;
  gtk_label_set_text(GTK_LABEL(D.help_status), text);
  gtk_widget_set_visible(D.help_status, view.status != NULL);
  for (const char *const *css = (const char *const[]){ "sent", "undelivered", "seen", NULL }; *css; css++)
    gtk_widget_remove_css_class(D.help_status, *css);
  if (view.css) gtk_widget_add_css_class(D.help_status, view.css);
  gtk_accessible_update_property(GTK_ACCESSIBLE(D.help_button), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, text, -1);
  if (view.status)
    gtk_accessible_announce(GTK_ACCESSIBLE(D.help_button), view.status,
                            g_strcmp0(view.css, "undelivered") == 0 ? GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_HIGH
                                                                    : GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_MEDIUM);
}

static void help_clicked(GtkButton *button, gpointer unused) {
  (void)button; (void)unused;
  if (!D.connected || D.help_asking || D.waiting) return;
  D.help_asking = TRUE;
  help_update();
  enqueue(JOB_HELP, g_strdup(dock_request_help), NULL, FALSE);
}

static void help_set(DockHelp help) {
  if (help == DOCK_HELP_SEEN && D.help != DOCK_HELP_SEEN) D.seen_since_us = g_get_monotonic_time();
  D.help = help;
}

/* ---------- countdown ---------- */
static void countdown_update(void) {
  if (D.waiting) {
    g_autofree gchar *bar = NULL;
    g_autofree gchar *left = dock_waiting_left(g_get_real_time() / 1000, D.starts_at_ms, &bar);
    /* The short form alone ("Starts 10:00 · in 4 min"); its accessible
     * label changes only when the text does. */
    dock_timer_set(DOCK_TIMER(D.countdown), bar, bar, NULL);
    gtk_label_set_text(GTK_LABEL(D.waiting_left), left);
    return;
  }
  if (D.ends_at_ms <= 0) {
    dock_timer_set(DOCK_TIMER(D.countdown), S.countdown_unknown, S.countdown_unknown, NULL);
    return;
  }
  DockTimePhase phase;
  int minutes;
  gint64 now = g_get_real_time() / 1000;
  g_autofree gchar *left = NULL, *ends = NULL, *spoken_left = NULL, *spoken_ends = NULL;
  g_free(dock_countdown_parts(now, D.ends_at_ms, 1, &phase, &minutes, &left, &ends));
  /* In the last minute the spoken label moves in ten-second steps. */
  g_autofree gchar *spoken =
    dock_countdown_parts(now, D.ends_at_ms, 10, &phase, &minutes, &spoken_left, &spoken_ends);
  dock_timer_set(DOCK_TIMER(D.countdown), spoken, left, ends);
  if (phase != D.phase) {
    gtk_widget_remove_css_class(D.countdown, "final");
    gtk_widget_remove_css_class(D.countdown, "ended");
    if (phase == DOCK_TIME_FINAL) gtk_widget_add_css_class(D.countdown, "final");
    if (phase == DOCK_TIME_ENDED) gtk_widget_add_css_class(D.countdown, "ended");
    if (phase == DOCK_TIME_ENDED)
      gtk_accessible_announce(GTK_ACCESSIBLE(D.countdown), S.ended_announce,
                              GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_HIGH);
    D.phase = phase;
  }
  g_autofree gchar *notice = NULL;
  if (dock_warnings_step(&D.warnings, now, D.ends_at_ms, D.set_ends_ms, &notice) != DOCK_NOTICE_NONE)
    notice_show(notice);
}

/* ---------- hand-in ---------- */
static void handin_clicked(GtkButton *button, gpointer unused) {
  (void)button; (void)unused;
  if (D.handin_pending || !D.connected) return;
  D.handin_pending = TRUE;
  gtk_widget_set_sensitive(D.handin_button, FALSE);
  status_show(S.handing_in, FALSE, TRUE);
  enqueue(JOB_HANDIN, g_strdup(dock_request_handin), NULL, FALSE);
}

/* Shows the button only when the exam has hand-in, and announces a new
 * receipt or refusal once. */
static void handin_render(const DockState *old, const DockState *state) {
  gboolean enabled = state && state->handin.enabled;
  gtk_widget_set_visible(D.handin_button, enabled);
  gtk_widget_set_visible(D.handin_label, enabled);
  gtk_widget_set_sensitive(D.handin_button, enabled && D.connected && !D.handin_pending);
  if (!enabled) return;
  g_autofree gchar *text = dock_handin_text(&state->handin);
  gtk_label_set_text(GTK_LABEL(D.handin_label), text ? text : "");
  gboolean changed = !old || old->handin.received_at_ms != state->handin.received_at_ms ||
                     g_strcmp0(old->handin.error, state->handin.error) != 0;
  if (old && changed && text && !state->handin.pending)
    gtk_accessible_announce(GTK_ACCESSIBLE(D.handin_label), text, GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_MEDIUM);
}

/* ---------- waiting and welcome cards ----------
 * Drawn in the dock's own window, above its bar: while a card shows, the
 * broker has Kiosk make the dock taller (card.rs), so no popup is involved
 * and the exam's windows keep the keyboard. The card area scrolls instead of
 * growing, so a dock that is not tall yet never draws outside its place. */
static GtkWidget *card_box(const char *css, const char *name) {
  GtkWidget *box = g_object_new(GTK_TYPE_BOX, "orientation", GTK_ORIENTATION_VERTICAL, "spacing", 8,
                                "accessible-role", GTK_ACCESSIBLE_ROLE_GROUP, NULL);
  gtk_widget_add_css_class(box, "card");
  gtk_widget_add_css_class(box, css);
  gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
  gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
  gtk_widget_set_visible(box, FALSE);
  gtk_accessible_update_property(GTK_ACCESSIBLE(box), GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
  return box;
}

static GtkWidget *card_label(const char *css) {
  GtkWidget *label = gtk_label_new(NULL);
  gtk_label_set_wrap(GTK_LABEL(label), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(label), 56);
  gtk_label_set_xalign(GTK_LABEL(label), 0);
  gtk_widget_add_css_class(label, css);
  return label;
}

static void cards_visible(void) {
  gboolean shown = gtk_widget_get_visible(D.waiting_card) || gtk_widget_get_visible(D.welcome_card);
  gtk_widget_set_visible(D.cards, shown);
  /* Without a card the bar takes any extra height and stays at the bottom
   * (the window can be taller while the compositor applies a new height). */
  gtk_widget_set_vexpand(D.bar, !shown);
}

/* Closed by the student: the broker gives the dock its usual height. */
static void welcome_dismissed(GtkButton *button, gpointer unused) {
  (void)button; (void)unused;
  D.welcome_done = TRUE;
  GtkWidget *first = gtk_widget_get_first_child(D.items_box);
  if (first) gtk_widget_grab_focus(first);
  gtk_widget_set_visible(D.welcome_card, FALSE);
  cards_visible();
  D.welcome_unsent = TRUE;
  if (D.connected) {
    D.welcome_unsent = FALSE;
    enqueue(JOB_WELCOME, g_strdup(dock_request_welcome_done), NULL, FALSE);
  }
}

static GtkWidget *cards_build(void) {
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  D.waiting_card = card_box("waiting-card", S.waiting_name);
  D.waiting_title = card_label("card-heading");
  D.waiting_left = card_label("card-countdown");
  GtkWidget *hint = card_label("card-text"), *a11y = card_label("card-text");
  gtk_label_set_text(GTK_LABEL(hint), S.waiting_hint);
  gtk_label_set_text(GTK_LABEL(a11y), S.waiting_a11y);
  gtk_box_append(GTK_BOX(D.waiting_card), D.waiting_title);
  gtk_box_append(GTK_BOX(D.waiting_card), D.waiting_left);
  gtk_box_append(GTK_BOX(D.waiting_card), hint);
  gtk_box_append(GTK_BOX(D.waiting_card), a11y);

  D.welcome_card = card_box("welcome-card", S.welcome_name);
  D.welcome_heading = card_label("card-heading");
  D.welcome_body = card_label("card-text");
  D.welcome_dismiss = gtk_button_new_with_label(S.welcome_dismiss);
  gtk_widget_set_halign(D.welcome_dismiss, GTK_ALIGN_END);
  gtk_widget_add_css_class(D.welcome_dismiss, "card-dismiss");
  g_signal_connect(D.welcome_dismiss, "clicked", G_CALLBACK(welcome_dismissed), NULL);
  gtk_box_append(GTK_BOX(D.welcome_card), D.welcome_heading);
  gtk_box_append(GTK_BOX(D.welcome_card), D.welcome_body);
  gtk_box_append(GTK_BOX(D.welcome_card), D.welcome_dismiss);

  gtk_box_append(GTK_BOX(box), D.waiting_card);
  gtk_box_append(GTK_BOX(box), D.welcome_card);
  gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
  D.cards = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(D.cards), GTK_POLICY_NEVER, GTK_POLICY_EXTERNAL);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(D.cards), box);
  gtk_widget_set_focusable(D.cards, FALSE);
  gtk_widget_set_focusable(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(D.cards)), FALSE);
  gtk_widget_set_vexpand(D.cards, TRUE);
  gtk_widget_add_css_class(D.cards, "cards");
  gtk_widget_set_visible(D.cards, FALSE);
  return D.cards;
}

/* The broker's phase: the waiting card while waiting; at the start the
 * welcome card while the broker asks for it, until the student closes it. */
static void cards_update(const DockState *state) {
  gboolean waiting = state->phase == DOCK_PHASE_WAITING;
  if (waiting) {
    g_autofree gchar *title = dock_waiting_title(state);
    gtk_label_set_text(GTK_LABEL(D.waiting_title), title);
    D.starts_at_ms = state->starts_at_ms;
    if (!D.waiting) {
      g_autofree gchar *message = g_strdup_printf("%s. %s", title, S.waiting_hint);
      gtk_accessible_announce(GTK_ACCESSIBLE(D.window), message, GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_MEDIUM);
    }
  }
  /* From the waiting screen to the sitting: a refused help press there
   * (the broker has no sitting yet) is not carried into the exam. */
  if (D.waiting && !waiting) D.help_refused = FALSE;
  D.waiting = waiting;
  D.saw_waiting = D.saw_waiting || waiting;
  gtk_widget_set_visible(D.waiting_card, waiting);
  /* Closed here but still asked for (not received, or a broker restart). */
  if (!waiting && state->welcome && D.welcome_done && D.welcome_unsent) {
    D.welcome_unsent = FALSE;
    enqueue(JOB_WELCOME, g_strdup(dock_request_welcome_done), NULL, FALSE);
  }
  gboolean welcome = !waiting && state->welcome && !D.welcome_done;
  if (welcome && !gtk_widget_get_visible(D.welcome_card)) {
    g_autofree gchar *heading = g_strdup_printf(S.welcome_heading, state->sitting_name);
    g_autofree gchar *body = dock_welcome_text(state);
    gtk_label_set_text(GTK_LABEL(D.welcome_heading), heading);
    gtk_label_set_text(GTK_LABEL(D.welcome_body), body);
    g_autofree gchar *message = g_strdup_printf("%s. %s", heading, body);
    gtk_accessible_announce(GTK_ACCESSIBLE(D.window), message, GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_MEDIUM);
  }
  gboolean appeared = welcome && !gtk_widget_get_visible(D.welcome_card);
  gtk_widget_set_visible(D.welcome_card, welcome);
  cards_visible();
  /* The dock's focus (not the screen's): Ctrl+Alt+Tab, then Return closes it. */
  if (appeared) gtk_widget_grab_focus(D.welcome_dismiss);
}

/* ---------- icon files ----------
 * An app's own icon (`icon_file`, validated by dock_icon_file_valid): a PNG
 * through GDK's built-in loader, an SVG through GtkSvg without external or
 * system resources, both in this process. Never through gdk-pixbuf, whose
 * loaders could start other programs. */
#define DOCK_ICON_FILE_MAX (1024 * 1024)

static void icon_svg_error(GtkSvg *svg, const GError *error, gboolean *broken) {
  (void)svg;
  if (g_error_matches(error, GTK_SVG_ERROR, GTK_SVG_ERROR_INVALID_SYNTAX) ||
      g_error_matches(error, GTK_SVG_ERROR, GTK_SVG_ERROR_LIMITS_EXCEEDED))
    *broken = TRUE;
}

static GdkPaintable *icon_file_load(const char *path) {
  static const guint8 png[] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
  g_autoptr(GMappedFile) file = g_mapped_file_new(path, FALSE, NULL);
  gsize size = file ? g_mapped_file_get_length(file) : 0;
  if (!size || size > DOCK_ICON_FILE_MAX) return NULL;
  g_autoptr(GBytes) bytes = g_mapped_file_get_bytes(file);
  if (g_str_has_suffix(path, ".png")) {
    if (size < sizeof png || memcmp(g_bytes_get_data(bytes, NULL), png, sizeof png) != 0) return NULL;
    return GDK_PAINTABLE(gdk_texture_new_from_bytes(bytes, NULL));
  }
  gboolean broken = FALSE;
  GtkSvg *svg = gtk_svg_new();
  gtk_svg_set_features(svg, 0);
  gulong handler = g_signal_connect(svg, "error", G_CALLBACK(icon_svg_error), &broken);
  gtk_svg_load_from_bytes(svg, bytes);
  g_signal_handler_disconnect(svg, handler);
  if (broken) g_clear_object(&svg);
  return svg ? GDK_PAINTABLE(svg) : NULL;
}

/* The icon of an item: its icon file, else the named icon. An icon file
 * that cannot be shown falls back to the generic application window. */
static GtkWidget *item_icon(const DockItem *item) {
  if (!item->icon_file) return dock_icon_new(dock_item_icon(item));
  GdkPaintable *paintable = NULL;
  if (!g_hash_table_lookup_extended(D.icon_files, item->icon_file, NULL, (gpointer *)&paintable)) {
    paintable = icon_file_load(item->icon_file);
    if (!paintable) g_message("tiaris-exam-dock: icon %s cannot be shown", item->icon_file);
    g_hash_table_insert(D.icon_files, g_strdup(item->icon_file), paintable);
  }
  if (!paintable) {
    gboolean named = item->icon && g_strcmp0(dock_item_icon(item), item->icon) == 0;
    return dock_icon_new(named ? item->icon : "application");
  }
  GtkWidget *image = g_object_new(GTK_TYPE_IMAGE, "paintable", paintable, "accessible-role",
                                  GTK_ACCESSIBLE_ROLE_PRESENTATION, NULL);
  gtk_widget_add_css_class(image, "item-image");
  gtk_widget_set_valign(image, GTK_ALIGN_CENTER);
  return image;
}

/* ---------- items ---------- */
static void item_clicked(GtkButton *button, gpointer unused) {
  (void)unused;
  const char *id = g_object_get_data(G_OBJECT(button), "item-id");
  const char *label = g_object_get_data(G_OBJECT(button), "item-label");
  if (!id || D.open_pending || !D.connected) return;
  GtkWidget *more = DOCK_ITEMS(D.items_box)->more;
  if (gtk_widget_is_ancestor(GTK_WIDGET(button), D.more_box)) gtk_menu_button_popdown(GTK_MENU_BUTTON(more));
  if (D.browser_button && gtk_widget_is_ancestor(GTK_WIDGET(button), D.browser_box))
    gtk_menu_button_popdown(GTK_MENU_BUTTON(D.browser_button));
  D.open_pending = TRUE;
  g_autofree gchar *message = g_strdup_printf(S.opening, label);
  status_show(message, FALSE, FALSE);
  enqueue(JOB_OPEN, dock_request_open(id), id, FALSE);
}

static void item_apply_state(GtkWidget *button, const DockItem *item) {
  GtkWidget *dot = g_object_get_data(G_OBJECT(button), "item-dot");
  g_autofree gchar *description = dock_item_description(item);
  if (item->running) gtk_widget_add_css_class(button, "running");
  else gtk_widget_remove_css_class(button, "running");
  if (item->focused) gtk_widget_add_css_class(button, "focused");
  else gtk_widget_remove_css_class(button, "focused");
  gtk_widget_set_visible(dot, item->running);
  gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, description, -1);
}

static GtkWidget *item_button(const DockItem *item) {
  GtkWidget *button = gtk_button_new();
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
  /* The dot repeats "running" visually without relying on colour; the
   * accessible description already says it, so the dot is presentational,
   * as is the icon beside the label. */
  GtkWidget *dot = g_object_new(GTK_TYPE_LABEL, "label", "●", "accessible-role",
                                GTK_ACCESSIBLE_ROLE_PRESENTATION, NULL);
  GtkWidget *icon = item_icon(item);
  GtkWidget *label = gtk_label_new(item->label);
  gtk_widget_add_css_class(dot, "item-dot");
  gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);
  /* Short labels come from the broker; a long website name still ends in
   * an ellipsis rather than pushing every other item into More. The
   * tooltip and the accessible name keep the whole label. */
  gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(label), 24);
  gtk_box_append(GTK_BOX(box), dot);
  gtk_box_append(GTK_BOX(box), icon);
  gtk_box_append(GTK_BOX(box), label);
  gtk_button_set_child(GTK_BUTTON(button), box);
  gtk_widget_add_css_class(button, "item");
  gtk_widget_add_css_class(button, dock_kind_css(item->kind));
  gtk_widget_set_tooltip_text(button, item->label);
  gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_LABEL, item->label, -1);
  g_object_set_data_full(G_OBJECT(button), "item-id", g_strdup(item->id), g_free);
  g_object_set_data_full(G_OBJECT(button), "item-label", g_strdup(item->label), g_free);
  g_object_set_data(G_OBJECT(button), "item-dot", dot);
  g_signal_connect(button, "clicked", G_CALLBACK(item_clicked), NULL);
  item_apply_state(button, item);
  return button;
}

/* ---------- the Web Browser menu ----------
 * One menu button for every website item, built like the Accessibility
 * menu: Return or Space opens it, the arrow keys move, Escape closes it and
 * gives the button the focus back. Choosing an entry is clicking that
 * website's item. */
static gboolean popover_key(GtkEventControllerKey *controller, guint keyval, guint keycode,
                            GdkModifierType state, gpointer box);
static void anchor_menu(GtkMenuButton *button, gpointer unused);
static GtkWidget *menu_popover_new(void);
static GtkWidget *menu_scroller_new(GtkWidget *popover, GtkWidget *list);

static GtkWidget *browser_entry(const DockItem *item) {
  GtkWidget *button = gtk_button_new();
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  /* The current page: a check mark and bold text, not colour alone; the
   * accessible description says it. */
  GtkWidget *mark = g_object_new(GTK_TYPE_LABEL, "label", "✓", "accessible-role",
                                 GTK_ACCESSIBLE_ROLE_PRESENTATION, NULL);
  GtkWidget *label = gtk_label_new(item->label);
  gtk_widget_add_css_class(mark, "current-mark");
  gtk_label_set_xalign(GTK_LABEL(label), 0);
  gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(label), 40);
  gtk_widget_set_hexpand(label, TRUE);
  gtk_box_append(GTK_BOX(box), mark);
  gtk_box_append(GTK_BOX(box), item_icon(item));
  gtk_box_append(GTK_BOX(box), label);
  gtk_button_set_child(GTK_BUTTON(button), box);
  gtk_widget_add_css_class(button, "browser-entry");
  gtk_widget_set_tooltip_text(button, item->label);
  gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_LABEL, item->label, -1);
  g_object_set_data_full(G_OBJECT(button), "item-id", g_strdup(item->id), g_free);
  g_object_set_data_full(G_OBJECT(button), "item-label", g_strdup(item->label), g_free);
  g_object_set_data(G_OBJECT(button), "item-mark", mark);
  g_signal_connect(button, "clicked", G_CALLBACK(item_clicked), NULL);
  return button;
}

static GtkWidget *browser_button_new(void) {
  GtkWidget *button = gtk_menu_button_new();
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
  GtkWidget *dot = g_object_new(GTK_TYPE_LABEL, "label", "●", "accessible-role",
                                GTK_ACCESSIBLE_ROLE_PRESENTATION, NULL);
  GtkWidget *icon = dock_icon_new("website");
  GtkWidget *label = g_object_new(GTK_TYPE_LABEL, "label", S.browser_button, "accessible-role",
                                  GTK_ACCESSIBLE_ROLE_PRESENTATION, NULL);
  gtk_widget_add_css_class(dot, "item-dot");
  gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);
  gtk_box_append(GTK_BOX(box), dot);
  gtk_box_append(GTK_BOX(box), icon);
  gtk_box_append(GTK_BOX(box), label);
  gtk_menu_button_set_child(GTK_MENU_BUTTON(button), box);
  gtk_menu_button_set_always_show_arrow(GTK_MENU_BUTTON(button), TRUE);
  gtk_menu_button_set_direction(GTK_MENU_BUTTON(button), GTK_ARROW_UP);

  GtkWidget *popover = menu_popover_new();
  GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  GtkWidget *heading = gtk_label_new(S.browser_heading);
  gtk_widget_add_css_class(heading, "menu-heading");
  gtk_label_set_xalign(GTK_LABEL(heading), 0);
  gtk_box_append(GTK_BOX(content), heading);
  D.browser_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  gtk_box_append(GTK_BOX(content), menu_scroller_new(popover, D.browser_box));
  GtkEventController *keys = gtk_event_controller_key_new();
  g_signal_connect(keys, "key-pressed", G_CALLBACK(popover_key), D.browser_box);
  gtk_widget_add_controller(content, keys);
  gtk_widget_add_css_class(popover, "a11y-menu");
  gtk_widget_add_css_class(popover, "browser-menu");
  gtk_popover_set_position(GTK_POPOVER(popover), GTK_POS_TOP);
  gtk_popover_set_child(GTK_POPOVER(popover), content);
  gtk_accessible_update_property(GTK_ACCESSIBLE(popover), GTK_ACCESSIBLE_PROPERTY_LABEL, S.browser_menu, -1);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(button), popover);
  gtk_menu_button_set_create_popup_func(GTK_MENU_BUTTON(button), anchor_menu, NULL, NULL);

  gtk_widget_add_css_class(button, "a11y-button");
  gtk_widget_add_css_class(button, "browser-button");
  gtk_widget_set_tooltip_text(button, S.browser_button);
  gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_LABEL, S.browser_button, -1);
  g_object_set_data(G_OBJECT(button), "item-dot", dot);
  return button;
}

/* The button runs and is in front with the browser; the entry of the page
 * the browser shows is marked. */
static void browser_apply_state(GPtrArray *items) {
  gboolean running, focused;
  if (!D.browser_button) return;
  dock_browser_state(items, &running, &focused);
  const DockItem *current = dock_browser_current(items, D.browser_current);
  g_free(D.browser_current);
  D.browser_current = current ? g_strdup(current->id) : NULL;
  if (running) gtk_widget_add_css_class(D.browser_button, "running");
  else gtk_widget_remove_css_class(D.browser_button, "running");
  if (focused) gtk_widget_add_css_class(D.browser_button, "focused");
  else gtk_widget_remove_css_class(D.browser_button, "focused");
  gtk_widget_set_visible(g_object_get_data(G_OBJECT(D.browser_button), "item-dot"), running);
  g_autofree gchar *description = dock_browser_description(items);
  gtk_accessible_update_property(GTK_ACCESSIBLE(D.browser_button), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION,
                                 description, -1);
  for (guint i = 0; i < items->len; i++) {
    const DockItem *item = items->pdata[i];
    GtkWidget *entry = item->browser ? g_hash_table_lookup(D.browser_entries, item->id) : NULL;
    if (!entry) continue;
    gboolean is_current = item == current;
    g_autofree gchar *entry_description = dock_browser_entry_description(item, is_current);
    if (is_current) gtk_widget_add_css_class(entry, "current");
    else gtk_widget_remove_css_class(entry, "current");
    gtk_widget_set_opacity(g_object_get_data(G_OBJECT(entry), "item-mark"), is_current ? 1 : 0);
    gtk_accessible_update_property(GTK_ACCESSIBLE(entry), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, entry_description,
                                   -1);
  }
}

/* The first entry More shows, in order (websites first, inside their box). */
static GtkWidget *more_first_entry(GtkWidget *box) {
  for (GtkWidget *child = gtk_widget_get_first_child(box); child; child = gtk_widget_get_next_sibling(child)) {
    if (!gtk_widget_get_visible(child)) continue;
    if (GTK_IS_BUTTON(child)) return child;
    if (GTK_IS_BOX(child)) {
      GtkWidget *inner = more_first_entry(child);
      if (inner) return inner;
    }
  }
  return NULL;
}

/* More opens on its first entry, whatever GTK's own guess. */
static void more_mapped(GtkWidget *popover, gpointer unused) {
  (void)popover; (void)unused;
  GtkWidget *first = more_first_entry(D.more_box);
  if (first) gtk_widget_grab_focus(first);
}

static void items_clear(void) {
  GtkWidget *child;
  dock_items_clear(DOCK_ITEMS(D.items_box));
  while ((child = gtk_widget_get_first_child(D.more_box))) gtk_box_remove(GTK_BOX(D.more_box), child);
  g_hash_table_remove_all(D.buttons);
  g_hash_table_remove_all(D.menu_buttons);
  g_hash_table_remove_all(D.browser_entries);
  D.browser_button = D.browser_box = D.more_websites = D.more_separator = NULL;
}

/* After the row moved items into or out of More: hidden bar buttons leave
 * the Tab order, the menu lists exactly the hidden items, and focus on a
 * button that just moved goes to More. */
static void items_overflow_sync(void) {
  GtkWidget *more = DOCK_ITEMS(D.items_box)->more;
  GHashTableIter iter;
  gpointer id, button;
  g_hash_table_iter_init(&iter, D.buttons);
  while (g_hash_table_iter_next(&iter, &id, &button)) {
    gboolean shown = gtk_widget_get_child_visible(button);
    GtkWidget *entry = g_hash_table_lookup(D.menu_buttons, id);
    if (!shown && gtk_widget_has_focus(button)) gtk_widget_grab_focus(more);
    gtk_widget_set_can_focus(button, shown);
    if (entry) gtk_widget_set_visible(entry, !shown);
  }
  /* The websites of a Web Browser button that did not fit, under a heading. */
  gboolean browser_hidden = D.browser_button && !gtk_widget_get_child_visible(D.browser_button);
  if (D.more_websites) gtk_widget_set_visible(D.more_websites, browser_hidden);
  if (D.more_separator) gtk_widget_set_visible(D.more_separator, browser_hidden);
  gtk_widget_set_can_focus(more, gtk_widget_get_child_visible(more));
  if (DOCK_ITEMS(D.items_box)->refocus) {
    DOCK_ITEMS(D.items_box)->refocus = FALSE;
    gtk_widget_grab_focus(more);
  }
}

/* Each button as well as the group, so a screen reader reads them disabled. */
static void items_set_sensitive(gboolean sensitive) {
  gtk_widget_set_sensitive(D.items_box, sensitive);
  gtk_widget_set_sensitive(D.more_box, sensitive);
  for (GtkWidget *child = gtk_widget_get_first_child(D.items_box); child; child = gtk_widget_get_next_sibling(child))
    gtk_widget_set_sensitive(child, sensitive);
}

static void items_render(DockState *state) {
  if (!D.state || !dock_items_same_layout(D.state->items, state->items)) {
    gboolean had_focus = gtk_widget_get_focus_child(D.items_box) != NULL;
    items_clear();
    gboolean after_browser = FALSE;
    for (guint i = 0; i < state->items->len; i++) {
      DockItem *item = state->items->pdata[i];
      GtkWidget *button, *entry = item_button(item);
      if (item->browser) {
        /* The first website places the menu button; every website is an
         * entry of it, and of More (under "Websites") when it does not fit. */
        if (!D.browser_button) {
          D.browser_button = browser_button_new();
          dock_items_append(DOCK_ITEMS(D.items_box), D.browser_button);
          GtkWidget *heading = gtk_label_new(S.browser_heading);
          gtk_widget_add_css_class(heading, "menu-heading");
          gtk_label_set_xalign(GTK_LABEL(heading), 0);
          D.more_websites = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
          gtk_box_append(GTK_BOX(D.more_websites), heading);
          gtk_widget_set_visible(D.more_websites, FALSE);
          gtk_box_append(GTK_BOX(D.more_box), D.more_websites);
        }
        GtkWidget *menu_entry = browser_entry(item);
        gtk_box_append(GTK_BOX(D.browser_box), menu_entry);
        g_hash_table_insert(D.browser_entries, g_strdup(item->id), menu_entry);
        button = D.browser_button;
        after_browser = TRUE;
      } else {
        if (after_browser && !D.more_separator) {
          D.more_separator = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
          gtk_widget_set_visible(D.more_separator, FALSE);
          gtk_box_append(GTK_BOX(D.more_box), D.more_separator);
        }
        button = item_button(item);
        dock_items_append(DOCK_ITEMS(D.items_box), button);
      }
      g_hash_table_insert(D.buttons, g_strdup(item->id), button);
      gtk_widget_set_visible(entry, FALSE);
      gtk_box_append(GTK_BOX(item->browser ? D.more_websites : D.more_box), entry);
      g_hash_table_insert(D.menu_buttons, g_strdup(item->id), entry);
    }
    browser_apply_state(state->items);
    /* Keep keyboard focus in the items across rebuilds; on the first render
     * start there, so Return opens the first item. */
    GtkWidget *first = gtk_widget_get_first_child(D.items_box);
    if (first == DOCK_ITEMS(D.items_box)->more) first = NULL;
    if ((had_focus || !D.items_focused_once) && first) {
      gtk_widget_grab_focus(first);
      D.items_focused_once = TRUE;
    }
    return;
  }
  for (guint i = 0; i < state->items->len; i++) {
    DockItem *item = state->items->pdata[i];
    GtkWidget *button = g_hash_table_lookup(D.buttons, item->id);
    GtkWidget *entry = g_hash_table_lookup(D.menu_buttons, item->id);
    if (button && !item->browser) item_apply_state(button, item);
    if (entry) item_apply_state(entry, item);
  }
  browser_apply_state(state->items);
}

/* Losing the broker keeps everything in place: the buttons stay visible
 * but greyed, the countdown keeps counting to the last known end, and the
 * banner says the work stays open. That includes the keyboard focus: GTK 4.24
 * drops the focus of a widget that turns insensitive, so the dock remembers
 * it and gives it back when the broker returns, unless the student moved on. */
static void set_connected(gboolean connected) {
  if (connected != D.connected) {
    D.connected = connected;
    D.ever_connected = D.ever_connected || connected;
    GtkWidget *focus = D.window ? gtk_root_get_focus(GTK_ROOT(D.window)) : NULL;
    if (!connected) g_set_weak_pointer(&D.lost_focus, focus);
    items_set_sensitive(connected);
    gtk_widget_set_sensitive(D.handin_button, connected);
    if (connected && D.lost_focus && !focus && gtk_widget_is_sensitive(D.lost_focus) &&
        gtk_widget_is_visible(D.lost_focus))
      gtk_widget_grab_focus(D.lost_focus);
    if (connected) g_clear_weak_pointer(&D.lost_focus);
    if (!connected) {
      if (D.status_timeout) g_source_remove(D.status_timeout);
      D.status_timeout = 0;
      status_set_text(D.ever_connected ? "" : S.connecting);
    } else if (!D.status_timeout) {
      status_set_text("");
    }
  }
  help_update();
  banner_update();
  countdown_update();
}

/* ---------- accessibility settings ---------- */
static GSettings *settings_for(const char *schema_id, const char *key) {
  GSettingsSchemaSource *source = g_settings_schema_source_get_default();
  g_autoptr(GSettingsSchema) schema = source ? g_settings_schema_source_lookup(source, schema_id, TRUE) : NULL;
  if (!schema || !g_settings_schema_has_key(schema, key)) {
    g_warning("tiaris-exam-dock: GSettings schema %s (key %s) is not available", schema_id, key);
    return NULL;
  }
  return g_settings_new_full(schema, NULL, NULL);
}

static gboolean toggle_value(int which) {
  switch (which) {
  case TOGGLE_SCREEN_READER:
    return D.applications ? g_settings_get_boolean(D.applications, "screen-reader-enabled")
                          : (D.state && D.state->screen_reader);
  case TOGGLE_MAGNIFIER:
    return D.applications && g_settings_get_boolean(D.applications, "screen-magnifier-enabled");
  case TOGGLE_HIGH_CONTRAST:
    return D.a11y_interface && g_settings_get_boolean(D.a11y_interface, "high-contrast");
  case TOGGLE_LARGE_TEXT:
    return D.interface && dock_text_size_of(g_settings_get_double(D.interface, "text-scaling-factor")) ==
                            DOCK_TEXT_LARGE;
  default:
    return D.interface && dock_text_size_of(g_settings_get_double(D.interface, "text-scaling-factor")) ==
                            DOCK_TEXT_LARGER;
  }
}

static void high_contrast_set(gboolean on) {
  if (D.a11y_interface) g_settings_set_boolean(D.a11y_interface, "high-contrast", on);
  /* GTK3 applications (LibreOffice) follow the theme name, not the key. */
  if (D.interface && on) g_settings_set_string(D.interface, "gtk-theme", "HighContrast");
  else if (D.interface) g_settings_reset(D.interface, "gtk-theme");
}

static void text_size_set(DockTextSize size) {
  if (!D.interface) return;
  if (size == DOCK_TEXT_NORMAL) g_settings_reset(D.interface, "text-scaling-factor");
  else g_settings_set_double(D.interface, "text-scaling-factor", dock_text_factor(size));
}

static void toggles_sync(void) {
  D.syncing = TRUE;
  for (int i = 0; i < TOGGLE_COUNT; i++)
    gtk_check_button_set_active(GTK_CHECK_BUTTON(D.toggles[i]), toggle_value(i));
  D.syncing = FALSE;
}

/* Apply high contrast and text scaling to the dock itself, independent of
 * whether GTK found the schemas through XDG_DATA_DIRS. */
static void appearance_apply(void) {
  GtkSettings *settings = gtk_settings_get_default();
  gboolean contrast = toggle_value(TOGGLE_HIGH_CONTRAST);
  double factor = D.interface ? g_settings_get_double(D.interface, "text-scaling-factor") : 1.0;
  if (factor < 0.5 || factor > 3.0) factor = 1.0;
  g_object_set(settings, "gtk-interface-contrast",
               contrast ? GTK_INTERFACE_CONTRAST_MORE : GTK_INTERFACE_CONTRAST_NO_PREFERENCE,
               "gtk-xft-dpi", (int)(96.0 * 1024.0 * factor), NULL);
  if (contrast) gtk_widget_add_css_class(D.window, "high-contrast");
  else gtk_widget_remove_css_class(D.window, "high-contrast");
}

/* The broker starts or stops Orca; the dock only asks. Retries at most
 * every five seconds while the broker's view differs from the setting. */
static void screen_reader_reconcile(gboolean force) {
  if (!D.connected || !D.state || D.a11y_pending) return;
  gboolean wanted = toggle_value(TOGGLE_SCREEN_READER);
  if (wanted == D.state->screen_reader) { D.a11y_failure_shown = FALSE; return; }
  gint64 now = g_get_monotonic_time();
  if (!force && now - D.a11y_last_attempt_us < 5 * G_USEC_PER_SEC) return;
  D.a11y_pending = TRUE;
  D.a11y_last_attempt_us = now;
  enqueue(JOB_A11Y, dock_request_a11y(wanted), NULL, wanted);
}

static void settings_changed(GSettings *settings, const char *key, gpointer unused) {
  (void)settings; (void)unused;
  toggles_sync();
  appearance_apply();
  if (g_strcmp0(key, "screen-reader-enabled") == 0) screen_reader_reconcile(TRUE);
}

static void toggle_toggled(GtkCheckButton *check, gpointer data) {
  int which = GPOINTER_TO_INT(data);
  gboolean active = gtk_check_button_get_active(check);
  if (D.syncing) return;
  switch (which) {
  case TOGGLE_SCREEN_READER:
    if (D.applications) g_settings_set_boolean(D.applications, "screen-reader-enabled", active);
    else if (D.connected && !D.a11y_pending) {
      D.a11y_pending = TRUE;
      D.a11y_last_attempt_us = g_get_monotonic_time();
      enqueue(JOB_A11Y, dock_request_a11y(active), NULL, active);
    }
    break;
  case TOGGLE_MAGNIFIER:
    if (D.applications) g_settings_set_boolean(D.applications, "screen-magnifier-enabled", active);
    break;
  case TOGGLE_HIGH_CONTRAST:
    high_contrast_set(active);
    break;
  case TOGGLE_LARGE_TEXT:
    text_size_set(active ? DOCK_TEXT_LARGE : DOCK_TEXT_NORMAL);
    break;
  default:
    text_size_set(active ? DOCK_TEXT_LARGER : DOCK_TEXT_NORMAL);
    break;
  }
  toggles_sync();
  appearance_apply();
}

/* The broker records the applied preset, so a dock restart does not apply
 * it again over the student's own changes. */
static void preset_record(const char *id) {
  D.preset_recording = TRUE;
  enqueue(JOB_A11Y_PRESET, dock_request_a11y_preset(id), id, FALSE);
}

/* The teacher's preset for this seat: every switch as set, once per
 * preset id; the broker records it so a dock restart keeps the student's
 * own changes. */
static void preset_apply(const DockPreset *given) {
  DockPreset merged = *given;
  const DockPreset *preset = &merged;
  /* The first preset after a waiting screen only switches on: what the
   * student set there (invited by the waiting card) stays. */
  if (D.saw_waiting && !D.preset_applied) {
    if (D.applications) {
      merged.screen_reader |= g_settings_get_boolean(D.applications, "screen-reader-enabled");
      merged.magnifier |= g_settings_get_boolean(D.applications, "screen-magnifier-enabled");
    }
    merged.high_contrast |= D.a11y_interface && g_settings_get_boolean(D.a11y_interface, "high-contrast");
    DockTextSize now = D.interface ? dock_text_size_of(g_settings_get_double(D.interface, "text-scaling-factor"))
                                   : DOCK_TEXT_NORMAL;
    if (now > merged.text_size) merged.text_size = now;
  }
  if (D.applications) {
    g_settings_set_boolean(D.applications, "screen-reader-enabled", preset->screen_reader);
    g_settings_set_boolean(D.applications, "screen-magnifier-enabled", preset->magnifier);
  }
  high_contrast_set(preset->high_contrast);
  text_size_set(preset->text_size);
  g_free(D.preset_applied);
  D.preset_applied = g_strdup(preset->id);
  toggles_sync();
  appearance_apply();
  if (preset->screen_reader || preset->magnifier || preset->high_contrast || preset->text_size != DOCK_TEXT_NORMAL)
    status_show(S.preset_applied, FALSE, TRUE);
  preset_record(preset->id);
}

/* ---------- job results ---------- */
static gboolean job_done(gpointer data) {
  Job *job = data;
  if (!job->transport_ok) {
    if (job->kind == JOB_STATE) D.state_pending = FALSE, D.lost_polls++;
    if (job->kind == JOB_WELCOME) D.welcome_unsent = TRUE;
    if (job->kind == JOB_OPEN) D.open_pending = FALSE;
    if (job->kind == JOB_A11Y) D.a11y_pending = FALSE;
    if (job->kind == JOB_A11Y_PRESET) D.preset_recording = FALSE;
    if (job->kind == JOB_HANDIN) D.handin_pending = FALSE;
    if (job->kind == JOB_HELP) D.help_asking = FALSE, D.help_refused = TRUE;
    if (job->kind == JOB_OPEN) status_clear(NULL);
    set_connected(FALSE);
    job_free(job);
    return G_SOURCE_REMOVE;
  }
  switch (job->kind) {
  case JOB_STATE:
    D.state_pending = FALSE;
    if (job->reply != DOCK_REPLY_OK) {
      if (job->reply == DOCK_REPLY_ERROR) g_warning("tiaris-exam-dock: state refused: %s", job->error);
      D.refused = g_strcmp0(job->error, "unauthorized") == 0;
      set_connected(FALSE);
      break;
    }
    D.refused = FALSE;
    D.lost_polls = 0;
    {
      /* An app that stopped is named until it runs again. */
      const DockItem *stopped = dock_item_stopped(D.state ? D.state->items : NULL, job->state->items);
      const DockItem *named = dock_item_find(job->state->items, D.stopped_id);
      if (stopped) g_free(D.stopped_id), D.stopped_id = g_strdup(stopped->id);
      else if (!named || dock_item_runs_again(job->state->items, named)) g_clear_pointer(&D.stopped_id, g_free);
    }
    help_set(job->state->help);
    D.ends_at_ms = job->state->ends_at_ms;
    D.set_ends_ms = job->state->set_ends_ms;
    /* Sensitive first: only a sensitive button takes the initial focus. */
    set_connected(TRUE);
    items_render(job->state);
    gtk_label_set_text(GTK_LABEL(D.sitting), job->state->sitting_name);
    handin_render(D.state, job->state);
    cards_update(job->state);
    dock_state_free(D.state);
    D.state = g_steal_pointer(&job->state);
    switch (dock_preset_step(&D.state->preset, D.preset_applied, D.preset_recorded, D.preset_recording)) {
    case DOCK_PRESET_APPLY: preset_apply(&D.state->preset); break;
    case DOCK_PRESET_RECORD: preset_record(D.state->preset.id); break;
    case DOCK_PRESET_NOTHING: break;
    }
    if (!D.applications) toggles_sync();
    banner_update();
    screen_reader_reconcile(FALSE);
    break;
  case JOB_OPEN:
    D.open_pending = FALSE;
    status_clear(NULL);
    g_clear_pointer(&D.action_error, g_free);
    {
      /* Reopened: that item, or any page of a browser that stopped. */
      const DockItem *opened = D.state ? dock_item_find(D.state->items, job->item_id) : NULL;
      const DockItem *named = D.state ? dock_item_find(D.state->items, D.stopped_id) : NULL;
      gboolean browser = opened && named && opened->browser && named->browser;
      if (job->reply == DOCK_REPLY_OK && (browser || g_strcmp0(job->item_id, D.stopped_id) == 0))
        g_clear_pointer(&D.stopped_id, g_free);
    }
    if (job->reply != DOCK_REPLY_OK) D.action_error = g_strdup(job->error ? job->error : "invalid");
    banner_update();
    if (job->reply == DOCK_REPLY_OK && !D.state_pending) {
      D.state_pending = TRUE;
      enqueue(JOB_STATE, g_strdup(dock_request_state), NULL, FALSE);
    }
    break;
  case JOB_HANDIN:
    D.handin_pending = FALSE;
    /* The receipt line shows progress; the screen reader hears it now. */
    if (job->reply == DOCK_REPLY_OK) {
      status_clear(NULL);
      gtk_accessible_announce(GTK_ACCESSIBLE(D.handin_label), S.hand_in_packed,
                              GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_MEDIUM);
    } else {
      /* Hand-in has its own failure text; its limits keep theirs. */
      const char *code = job->error;
      gboolean own = g_strcmp0(code, "too_large") == 0 || g_strcmp0(code, "too_many_files") == 0;
      status_show(own ? dock_error_message(code) : S.hand_in_failed, TRUE, TRUE);
    }
    handin_render(NULL, D.state);
    if (!D.state_pending) {
      D.state_pending = TRUE;
      enqueue(JOB_STATE, g_strdup(dock_request_state), NULL, FALSE);
    }
    break;
  case JOB_A11Y:
    D.a11y_pending = FALSE;
    if (job->reply == DOCK_REPLY_OK) {
      D.a11y_failure_shown = FALSE;
      if (D.state) D.state->screen_reader = job->a11y_value;
    } else if (!D.a11y_failure_shown) {
      D.a11y_failure_shown = TRUE;
      g_free(D.action_error);
      D.action_error = g_strdup("screen_reader");
      banner_update();
    }
    break;
  case JOB_A11Y_PRESET:
    /* A refusal is sent again with the next state that still offers this
     * preset (a stale one, the teacher changed it meanwhile, is not). */
    D.preset_recording = FALSE;
    if (job->reply == DOCK_REPLY_OK) g_free(D.preset_recorded), D.preset_recorded = g_strdup(job->item_id);
    else g_message("tiaris-exam-dock: preset not recorded: %s", job->error);
    break;
  case JOB_WELCOME:
    /* The broker restores the dock's height; a refusal is retried with the next state. */
    if (job->reply != DOCK_REPLY_OK) D.welcome_unsent = TRUE;
    break;
  case JOB_HELP:
    D.help_asking = FALSE;
    D.help_refused = job->reply != DOCK_REPLY_OK;
    if (job->reply == DOCK_REPLY_OK) help_set(job->help);
    else g_warning("tiaris-exam-dock: help refused: %s", job->error ? job->error : "invalid");
    help_update();
    break;
  }
  job_free(job);
  return G_SOURCE_REMOVE;
}

static gboolean tick(gpointer unused) {
  (void)unused;
  countdown_update();
  help_update();
  if (!D.state_pending) {
    D.state_pending = TRUE;
    enqueue(JOB_STATE, g_strdup(dock_request_state), NULL, FALSE);
  }
  return G_SOURCE_CONTINUE;
}

/* ---------- construction ---------- */
static gboolean popover_key(GtkEventControllerKey *controller, guint keyval, guint keycode,
                            GdkModifierType state, gpointer box) {
  (void)controller; (void)keycode; (void)state;
  /* GtkPopover has no arrow-key focus bindings of its own. */
  if (keyval == GDK_KEY_Up || keyval == GDK_KEY_KP_Up) gtk_widget_child_focus(box, GTK_DIR_UP);
  else if (keyval == GDK_KEY_Down || keyval == GDK_KEY_KP_Down) gtk_widget_child_focus(box, GTK_DIR_DOWN);
  else return FALSE;
  /* Arrow keys moved the focus, as Tab would have: show the focus ring
   * (GTK does so only for keys it handles itself). */
  gtk_window_set_focus_visible(GTK_WINDOW(D.window), TRUE);
  return TRUE;
}

/* A menu's popover: a named group (GtkPopover's own role is generic, which
 * may not carry a name), so a screen reader says which menu opened. */
static GtkWidget *menu_popover_new(void) {
  return g_object_new(GTK_TYPE_POPOVER, "accessible-role", GTK_ACCESSIBLE_ROLE_GROUP, NULL);
}

/* The popover's frame around its contents (padding, border, arrow), and the
 * least of a list a menu shows. */
#define MENU_FRAME 40
#define MENU_LIST_MIN 96
/* Room kept around the focused entry, so its focus ring shows too. */
#define MENU_FOCUS_MARGIN 6

/* A menu's list of entries (the websites, More's items), scrolling: as tall
 * as its entries up to the room above the dock (menu_fit), so every entry
 * stays reachable however many there are and however large the text. */
static GtkWidget *menu_scroller_new(GtkWidget *popover, GtkWidget *list) {
  GtkWidget *scroller = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroller), TRUE);
  gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroller), TRUE);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), list);
  gtk_widget_set_focusable(scroller, FALSE);
  gtk_widget_set_focusable(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroller)), FALSE);
  gtk_widget_add_css_class(scroller, "menu-list");
  g_object_set_data(G_OBJECT(popover), "menu-scroller", scroller);
  return scroller;
}

/* Before a menu opens: its list may be as tall as the room above the dock
 * (Kiosk keeps popups in the work area above the dock's strut, and GTK
 * closes a popover given less room than it needs) less the menu's heading
 * and frame. */
static void menu_fit(GtkMenuButton *button, GtkWidget *edge) {
  GtkWidget *popover = GTK_WIDGET(gtk_menu_button_get_popover(button));
  GtkWidget *scroller = popover ? g_object_get_data(G_OBJECT(popover), "menu-scroller") : NULL;
  GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(D.window));
  GdkMonitor *monitor = surface ? gdk_display_get_monitor_at_surface(gtk_widget_get_display(D.window), surface) : NULL;
  graphene_point_t top;
  if (!scroller || !monitor || !gtk_widget_compute_point(edge, D.window, &GRAPHENE_POINT_INIT(0, 0), &top)) return;
  GdkRectangle area;
  gdk_monitor_get_geometry(monitor, &area);
  int below = gtk_widget_get_height(D.window) - (int)top.y, list, content;
  gtk_widget_measure(scroller, GTK_ORIENTATION_VERTICAL, -1, NULL, &list, NULL, NULL);
  gtk_widget_measure(gtk_popover_get_child(GTK_POPOVER(popover)), GTK_ORIENTATION_VERTICAL, -1, NULL, &content,
                     NULL, NULL);
  int room = area.height - below - (content - list) - MENU_FRAME;
  gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroller), MAX(room, MENU_LIST_MIN));
}

/* The focused entry of a menu list stays in view with its focus ring, as
 * the arrow keys or Tab move through it. */
static void menu_focus_changed(GObject *window, GParamSpec *pspec, gpointer unused) {
  (void)pspec; (void)unused;
  GtkWidget *focus = gtk_root_get_focus(GTK_ROOT(window));
  GtkWidget *scroller = focus ? gtk_widget_get_ancestor(focus, GTK_TYPE_SCROLLED_WINDOW) : NULL;
  if (!scroller || !gtk_widget_has_css_class(scroller, "menu-list")) return;
  GtkWidget *content = gtk_viewport_get_child(GTK_VIEWPORT(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroller))));
  graphene_rect_t bounds;
  if (!content || !gtk_widget_compute_bounds(focus, content, &bounds)) return;
  GtkAdjustment *adjustment = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroller));
  gtk_adjustment_clamp_page(adjustment, bounds.origin.y - MENU_FOCUS_MARGIN,
                            bounds.origin.y + bounds.size.height + MENU_FOCUS_MARGIN);
}

static GtkWidget *a11y_menu(void) {
  GtkWidget *popover = menu_popover_new();
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  GtkWidget *heading = gtk_label_new(S.a11y_menu);
  gtk_widget_add_css_class(heading, "menu-heading");
  gtk_label_set_xalign(GTK_LABEL(heading), 0);
  gtk_box_append(GTK_BOX(box), heading);
  for (int i = 0; i < TOGGLE_COUNT; i++) {
    GtkWidget *check = gtk_check_button_new();
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24);
    GtkWidget *name = gtk_label_new(toggle_label(i));
    GtkWidget *hint = gtk_label_new(toggle_shortcut[i]);
    g_autofree gchar *description = g_strdup_printf(S.shortcut, toggle_shortcut[i]);
    gtk_widget_set_hexpand(name, TRUE);
    gtk_label_set_xalign(GTK_LABEL(name), 0);
    gtk_widget_add_css_class(hint, "shortcut");
    gtk_box_append(GTK_BOX(row), name);
    gtk_box_append(GTK_BOX(row), hint);
    gtk_check_button_set_child(GTK_CHECK_BUTTON(check), row);
    gtk_accessible_update_property(GTK_ACCESSIBLE(check), GTK_ACCESSIBLE_PROPERTY_LABEL, toggle_label(i),
                                   GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, description,
                                   GTK_ACCESSIBLE_PROPERTY_KEY_SHORTCUTS, toggle_shortcut[i], -1);
    gboolean available = i == TOGGLE_SCREEN_READER || (i == TOGGLE_MAGNIFIER ? D.applications != NULL
                         : i == TOGGLE_HIGH_CONTRAST ? D.a11y_interface != NULL : D.interface != NULL);
    gtk_widget_set_sensitive(check, available);
    if (!available) gtk_widget_set_tooltip_text(check, S.settings_unavailable);
    g_signal_connect(check, "toggled", G_CALLBACK(toggle_toggled), GINT_TO_POINTER(i));
    gtk_box_append(GTK_BOX(box), check);
    D.toggles[i] = check;
  }
  GtkEventController *keys = gtk_event_controller_key_new();
  g_signal_connect(keys, "key-pressed", G_CALLBACK(popover_key), box);
  gtk_widget_add_controller(box, keys);
  gtk_widget_add_css_class(popover, "a11y-menu");
  gtk_popover_set_position(GTK_POPOVER(popover), GTK_POS_TOP);
  gtk_popover_set_child(GTK_POPOVER(popover), box);
  gtk_accessible_update_property(GTK_ACCESSIBLE(popover), GTK_ACCESSIBLE_PROPERTY_LABEL, S.a11y_menu, -1);
  return popover;
}

/* Open the menu from the dock's top edge: Kiosk fits popups into the work
 * area above the dock (its strut), and GTK closes a popover given less room
 * than it needs, so one anchored inside the dock never opens. */
static void anchor_menu(GtkMenuButton *button, gpointer unused) {
  graphene_point_t top;
  (void)unused;
#ifdef TIARIS_DOCK_TEST_BROKER
  /* The smoke test's cage gives the dock the whole screen and no strut:
   * open above the bar, where the screenshots look. */
  GtkWidget *edge = D.bar;
#else
  GtkWidget *edge = D.window;
#endif
  if (gtk_widget_compute_point(edge, GTK_WIDGET(button), &GRAPHENE_POINT_INIT(0, 0), &top))
    gtk_popover_set_pointing_to(gtk_menu_button_get_popover(button),
                                &(GdkRectangle){0, (int)top.y, gtk_widget_get_width(GTK_WIDGET(button)), 1});
  menu_fit(button, edge);
}

static gboolean refuse_close(GtkWindow *window, gpointer unused) {
  (void)window; (void)unused;
  return TRUE;
}

static void build_window(int height) {
  GtkCssProvider *css = gtk_css_provider_new();
  gtk_css_provider_load_from_resource(css, "/com/tiaris/ExamDock/dock.css");
  gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
                                             GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  D.window = gtk_window_new();
  gtk_window_set_title(GTK_WINDOW(D.window), S.window_title);
  gtk_window_set_decorated(GTK_WINDOW(D.window), FALSE);
  gtk_window_set_default_size(GTK_WINDOW(D.window), 1280, height);
  gtk_widget_add_css_class(D.window, "exam-dock");
  g_signal_connect(D.window, "close-request", G_CALLBACK(refuse_close), NULL);
  g_signal_connect(D.window, "notify::focus-widget", G_CALLBACK(menu_focus_changed), NULL);

  D.bar = g_object_new(GTK_TYPE_BOX, "orientation", GTK_ORIENTATION_HORIZONTAL, "spacing", 4,
                       "accessible-role", GTK_ACCESSIBLE_ROLE_TOOLBAR, NULL);
  gtk_widget_add_css_class(D.bar, "dock-bar");
  gtk_widget_set_size_request(D.bar, -1, height);
  gtk_widget_set_valign(D.bar, GTK_ALIGN_END);
  gtk_accessible_update_property(GTK_ACCESSIBLE(D.bar), GTK_ACCESSIBLE_PROPERTY_LABEL, S.window_title, -1);

  D.sitting = gtk_label_new("");
  gtk_widget_add_css_class(D.sitting, "sitting");
  gtk_label_set_ellipsize(GTK_LABEL(D.sitting), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(D.sitting), 24);

  D.items_box = g_object_new(DOCK_TYPE_ITEMS, NULL);
  gtk_widget_add_css_class(D.items_box, "items");
  gtk_widget_set_valign(D.items_box, GTK_ALIGN_FILL);
  /* The row gets up to its natural width; leftover room goes to the status. */
  gtk_widget_set_hexpand(D.items_box, FALSE);
  gtk_accessible_update_property(GTK_ACCESSIBLE(D.items_box), GTK_ACCESSIBLE_PROPERTY_LABEL, S.items_group, -1);
  GtkWidget *more = DOCK_ITEMS(D.items_box)->more;
  GtkWidget *more_popover = menu_popover_new();
  D.more_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  GtkEventController *more_keys = gtk_event_controller_key_new();
  g_signal_connect(more_keys, "key-pressed", G_CALLBACK(popover_key), D.more_box);
  gtk_widget_add_controller(D.more_box, more_keys);
  gtk_widget_add_css_class(more_popover, "more-menu");
  gtk_popover_set_position(GTK_POPOVER(more_popover), GTK_POS_TOP);
  gtk_popover_set_child(GTK_POPOVER(more_popover), menu_scroller_new(more_popover, D.more_box));
  gtk_accessible_update_property(GTK_ACCESSIBLE(more_popover), GTK_ACCESSIBLE_PROPERTY_LABEL, S.more_menu, -1);
  g_signal_connect_after(more_popover, "map", G_CALLBACK(more_mapped), NULL);
  gtk_menu_button_set_label(GTK_MENU_BUTTON(more), S.more);
  gtk_menu_button_set_always_show_arrow(GTK_MENU_BUTTON(more), TRUE);
  gtk_menu_button_set_direction(GTK_MENU_BUTTON(more), GTK_ARROW_UP);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(more), more_popover);
  gtk_menu_button_set_create_popup_func(GTK_MENU_BUTTON(more), anchor_menu, NULL, NULL);
  gtk_widget_add_css_class(more, "a11y-button");
  gtk_widget_add_css_class(more, "more-button");
  gtk_accessible_update_property(GTK_ACCESSIBLE(more), GTK_ACCESSIBLE_PROPERTY_LABEL, S.more_menu, -1);

  D.status = g_object_new(GTK_TYPE_LABEL, "label", S.connecting, "accessible-role",
                          GTK_ACCESSIBLE_ROLE_STATUS, NULL);
  gtk_widget_add_css_class(D.status, "status");
  gtk_label_set_ellipsize(GTK_LABEL(D.status), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(D.status), 1); /* natural: see status_set_text */
  gtk_label_set_xalign(GTK_LABEL(D.status), 1);
  gtk_widget_set_hexpand(D.status, TRUE);
  status_set_text(S.connecting);

  /* Warnings and end time changes; hidden until there is one. Not
   * focusable: it never takes focus from the student's app. */
  D.notice = g_object_new(GTK_TYPE_LABEL, "accessible-role", GTK_ACCESSIBLE_ROLE_ALERT, "visible", FALSE, NULL);
  gtk_widget_add_css_class(D.notice, "notice");
  gtk_widget_set_valign(D.notice, GTK_ALIGN_CENTER);
  gtk_label_set_wrap(GTK_LABEL(D.notice), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(D.notice), 40);

  /* The countdown's accessible label is its visible text. */
  D.countdown = g_object_new(DOCK_TYPE_TIMER, NULL);
  dock_timer_set(DOCK_TIMER(D.countdown), S.countdown_unknown, S.countdown_unknown, NULL);
  gtk_widget_add_css_class(D.countdown, "countdown");
  gtk_widget_set_valign(D.countdown, GTK_ALIGN_CENTER);
  gtk_accessible_update_property(GTK_ACCESSIBLE(D.countdown), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION,
                                 S.countdown_name, -1);

  /* A laptop's battery: the student cannot see the desktop's indicator. */
  D.battery = g_object_new(GTK_TYPE_LABEL, "accessible-role", GTK_ACCESSIBLE_ROLE_STATUS, "visible", FALSE, NULL);
  gtk_widget_add_css_class(D.battery, "battery");
  gtk_widget_set_valign(D.battery, GTK_ALIGN_CENTER);

  /* Hidden until the broker's state says the exam has hand-in. */
  D.handin_button = gtk_button_new_with_label(S.hand_in);
  gtk_widget_add_css_class(D.handin_button, "handin");
  gtk_widget_set_valign(D.handin_button, GTK_ALIGN_CENTER);
  gtk_widget_set_tooltip_text(D.handin_button, S.hand_in_description);
  gtk_accessible_update_property(GTK_ACCESSIBLE(D.handin_button), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION,
                                 S.hand_in_description, -1);
  g_signal_connect(D.handin_button, "clicked", G_CALLBACK(handin_clicked), NULL);
  D.handin_label = g_object_new(GTK_TYPE_LABEL, "label", "", "accessible-role", GTK_ACCESSIBLE_ROLE_STATUS, NULL);
  gtk_widget_add_css_class(D.handin_label, "handin-receipt");
  gtk_label_set_ellipsize(GTK_LABEL(D.handin_label), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(D.handin_label), 32);
  gtk_widget_set_visible(D.handin_button, FALSE);
  gtk_widget_set_visible(D.handin_label, FALSE);

  D.menu_button = gtk_menu_button_new();
  gtk_menu_button_set_label(GTK_MENU_BUTTON(D.menu_button), S.a11y_button);
  gtk_menu_button_set_always_show_arrow(GTK_MENU_BUTTON(D.menu_button), TRUE);
  gtk_menu_button_set_direction(GTK_MENU_BUTTON(D.menu_button), GTK_ARROW_UP);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(D.menu_button), a11y_menu());
  gtk_menu_button_set_create_popup_func(GTK_MENU_BUTTON(D.menu_button), anchor_menu, NULL, NULL);
  gtk_widget_add_css_class(D.menu_button, "a11y-button");
  gtk_widget_set_valign(D.menu_button, GTK_ALIGN_CENTER);

  /* The banner: plain words ending in the code to read out, and (for something
   * that happened once) a close button. */
  D.banner = g_object_new(GTK_TYPE_BOX, "orientation", GTK_ORIENTATION_HORIZONTAL, "spacing", 8,
                          "accessible-role", GTK_ACCESSIBLE_ROLE_ALERT, "visible", FALSE, NULL);
  gtk_widget_add_css_class(D.banner, "banner");
  gtk_widget_set_valign(D.banner, GTK_ALIGN_CENTER);
  /* Its minimum is its natural width, so the items keep their names first
   * (the banner may say "click Writer"); spare width goes to the banner. */
  gtk_widget_set_hexpand(D.banner, TRUE);
  D.banner_text = gtk_label_new(NULL);
  gtk_widget_set_hexpand(D.banner_text, TRUE);
  gtk_label_set_wrap(GTK_LABEL(D.banner_text), TRUE);
  gtk_label_set_wrap_mode(GTK_LABEL(D.banner_text), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_lines(GTK_LABEL(D.banner_text), 3);
  gtk_label_set_ellipsize(GTK_LABEL(D.banner_text), PANGO_ELLIPSIZE_END);
  gtk_label_set_width_chars(GTK_LABEL(D.banner_text), 28);
  gtk_label_set_max_width_chars(GTK_LABEL(D.banner_text), 28);
  gtk_label_set_xalign(GTK_LABEL(D.banner_text), 0);
  D.banner_close = gtk_button_new_with_label("×");
  gtk_widget_add_css_class(D.banner_close, "banner-close");
  gtk_widget_set_valign(D.banner_close, GTK_ALIGN_CENTER);
  gtk_widget_set_tooltip_text(D.banner_close, S.dismiss);
  gtk_accessible_update_property(GTK_ACCESSIBLE(D.banner_close), GTK_ACCESSIBLE_PROPERTY_LABEL, S.dismiss, -1);
  g_signal_connect(D.banner_close, "clicked", G_CALLBACK(banner_dismissed), NULL);
  gtk_box_append(GTK_BOX(D.banner), D.banner_text);
  gtk_box_append(GTK_BOX(D.banner), D.banner_close);

  /* Help: one fixed signal; its state shows beside the button. Last in
   * the Tab order, after Accessibility. */
  GtkWidget *help_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_valign(help_box, GTK_ALIGN_CENTER);
  D.help_status = g_object_new(GTK_TYPE_LABEL, "accessible-role", GTK_ACCESSIBLE_ROLE_STATUS, "visible", FALSE, NULL);
  gtk_widget_add_css_class(D.help_status, "help-status");
  /* Short on screen, so the exam's items keep their room; the full name
   * for screen readers and as its tooltip. */
  D.help_button = gtk_button_new();
  gtk_button_set_child(GTK_BUTTON(D.help_button), g_object_new(GTK_TYPE_LABEL, "label", S.help_button_short,
                                                               "accessible-role", GTK_ACCESSIBLE_ROLE_PRESENTATION, NULL));
  gtk_widget_set_tooltip_text(D.help_button, S.help_button);
  gtk_accessible_update_property(GTK_ACCESSIBLE(D.help_button), GTK_ACCESSIBLE_PROPERTY_LABEL, S.help_button, -1);
  gtk_widget_add_css_class(D.help_button, "help-button");
  gtk_widget_set_sensitive(D.help_button, FALSE);
  g_signal_connect(D.help_button, "clicked", G_CALLBACK(help_clicked), NULL);
  gtk_box_append(GTK_BOX(help_box), D.help_status);
  gtk_box_append(GTK_BOX(help_box), D.help_button);

  gtk_box_append(GTK_BOX(D.bar), D.sitting);
  gtk_box_append(GTK_BOX(D.bar), D.items_box);
  gtk_box_append(GTK_BOX(D.bar), D.handin_button);
  gtk_box_append(GTK_BOX(D.bar), D.handin_label);
  gtk_box_append(GTK_BOX(D.bar), D.status);
  gtk_box_append(GTK_BOX(D.bar), D.notice);
  gtk_box_append(GTK_BOX(D.bar), D.banner);
  gtk_box_append(GTK_BOX(D.bar), D.countdown);
  gtk_box_append(GTK_BOX(D.bar), D.battery);
  gtk_box_append(GTK_BOX(D.bar), D.menu_button);
  gtk_box_append(GTK_BOX(D.bar), help_box);
  /* Cards above the bar; the bar keeps its height at the bottom. */
  gtk_widget_set_vexpand(D.bar, TRUE);
  GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_box_append(GTK_BOX(content), cards_build());
  gtk_box_append(GTK_BOX(content), D.bar);
  gtk_window_set_child(GTK_WINDOW(D.window), content);
  gtk_widget_set_sensitive(D.items_box, FALSE);
}

/* The locked end screen (`--end-screen`): the only window of its own
 * compositor (tiaris-exam-end@.service, cage). Nothing on it takes input;
 * it stays until the unit stops it. */
static void build_end_window(DockEnd end) {
  GtkCssProvider *css = gtk_css_provider_new();
  gtk_css_provider_load_from_resource(css, "/com/tiaris/ExamDock/dock.css");
  gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
                                             GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  D.window = gtk_window_new();
  gtk_window_set_title(GTK_WINDOW(D.window), S.end_window_title);
  gtk_window_set_decorated(GTK_WINDOW(D.window), FALSE);
  gtk_widget_add_css_class(D.window, "exam-end");
  g_signal_connect(D.window, "close-request", G_CALLBACK(refuse_close), NULL);
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 24);
  GtkWidget *title = g_object_new(GTK_TYPE_LABEL, "label", dock_end_title(end), "accessible-role",
                                  GTK_ACCESSIBLE_ROLE_HEADING, NULL);
  GtkWidget *body = gtk_label_new(S.end_body);
  gtk_widget_add_css_class(title, "end-title");
  gtk_widget_add_css_class(body, "end-body");
  for (GtkWidget *label = title; label; label = label == title ? body : NULL) {
    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_justify(GTK_LABEL(label), GTK_JUSTIFY_CENTER);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 40);
  }
  gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
  gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
  gtk_box_append(GTK_BOX(box), title);
  gtk_box_append(GTK_BOX(box), body);
  gtk_window_set_child(GTK_WINDOW(D.window), box);
  gtk_window_maximize(GTK_WINDOW(D.window));
}

/* Fill defaults for the environment the dock needs, without a wrapper, so
 * /proc/PID/exe is this ELF. The session may override each of them. */
static void environment_defaults(void) {
#ifdef TIARIS_DOCK_SCHEMA_DIR
  g_setenv("GSETTINGS_SCHEMA_DIR", TIARIS_DOCK_SCHEMA_DIR, FALSE);
#endif
#ifdef TIARIS_DOCK_GIO_MODULES
  g_setenv("GIO_EXTRA_MODULES", TIARIS_DOCK_GIO_MODULES, FALSE);
#endif
  /* GNOME Kiosk forces this profile for itself; the dock must write to the
   * same database so Kiosk and the apps see the accessibility keys. */
  g_setenv("DCONF_PROFILE", "gnomekiosk", FALSE);
  g_setenv("GDK_BACKEND", "wayland", TRUE);
}

static gboolean parse_arguments(int argc, char **argv, int *height, gboolean *end_screen, DockEnd *end) {
  *height = DOCK_DEFAULT_HEIGHT;
  *end_screen = FALSE;
  for (int i = 1; i < argc; i++) {
    if (i + 1 >= argc) return FALSE;
    if (g_strcmp0(argv[i], "--end-screen") == 0) {
      if (!dock_end_parse(argv[++i], end)) return FALSE;
      *end_screen = TRUE;
      continue;
    }
    if (g_strcmp0(argv[i], "--height") != 0) return FALSE;
    gchar *last = NULL;
    gint64 value = g_ascii_strtoll(argv[++i], &last, 10);
    if (!last || *last || value < 32 || value > 256) return FALSE;
    *height = (int)value;
  }
  return TRUE;
}

int main(int argc, char **argv) {
  int height;
  gboolean end_screen;
  DockEnd end = DOCK_END_TIME;
  if (getuid() == 0 || prctl(PR_SET_DUMPABLE, 0) != 0) return 1;
  if (!parse_arguments(argc, argv, &height, &end_screen, &end)) {
    g_printerr("usage: tiaris-exam-dock [--height N] [--end-screen time|invigilator]\n");
    return 2;
  }
  const char *language = dock_strings_use(g_get_language_names());
  g_debug("tiaris-exam-dock: language %s", language);
#ifdef TIARIS_DOCK_TEST_BROKER
  const char *socket_override = g_getenv("TIARIS_EXAM_DOCK_SOCKET");
  if (socket_override && *socket_override) dock_socket_path = socket_override;
#endif
  environment_defaults();
  g_set_prgname("com.tiaris.ExamDock");
  if (end_screen) {
    /* No session bus, no dconf and no broker after a sitting. */
    g_setenv("GSETTINGS_BACKEND", "memory", TRUE);
    g_set_application_name(S.end_window_title);
    gtk_init();
    build_end_window(end);
    gtk_window_present(GTK_WINDOW(D.window));
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    g_main_loop_run(loop);
    return 0;
  }
  g_set_application_name(S.window_title);
  gtk_init();

  D.buttons = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  D.menu_buttons = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  D.browser_entries = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  D.icon_files = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL); /* kept for the session */
  D.jobs = g_async_queue_new();
  D.phase = DOCK_TIME_NORMAL;
  D.applications = settings_for("org.gnome.desktop.a11y.applications", "screen-reader-enabled");
  D.a11y_interface = settings_for("org.gnome.desktop.a11y.interface", "high-contrast");
  D.interface = settings_for("org.gnome.desktop.interface", "text-scaling-factor");
  build_window(height);
  if (D.applications) g_signal_connect(D.applications, "changed", G_CALLBACK(settings_changed), NULL);
  if (D.a11y_interface) g_signal_connect(D.a11y_interface, "changed", G_CALLBACK(settings_changed), NULL);
  if (D.interface) g_signal_connect(D.interface, "changed", G_CALLBACK(settings_changed), NULL);
  toggles_sync();
  appearance_apply();

  g_thread_unref(g_thread_new("broker", worker, NULL));
  gtk_window_present(GTK_WINDOW(D.window));
  tick(NULL);
  g_timeout_add(1000, tick, NULL);
  GMainLoop *loop = g_main_loop_new(NULL, FALSE);
  g_main_loop_run(loop);
  return 0;
}
#endif /* TIARIS_DOCK_NO_UI */
