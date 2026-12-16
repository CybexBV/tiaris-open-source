/* SPDX-License-Identifier: GPL-2.0-or-later
 * Dedicated trusted surface; broker authorizes only current allowed app IDs.
 * No shell, terminal, arbitrary executable input, desktop-file or URL API.
 */
#include <gtk/gtk.h>
#include <json-glib/json-glib.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>
#include <sys/prctl.h>
#include <unistd.h>
#include <pwd.h>
#include <errno.h>
#include <string.h>

static GtkWidget *window, *heading, *remaining, *apps, *status_label;
static gint64 generation = -1, policy_revision = -1;
static gchar *effective_digest;
static gboolean dutch;

static gboolean transfer(int fd, void *buffer, gsize length, gboolean writing) {
  guint8 *cursor = buffer;
  while (length) {
    ssize_t count = writing ? send(fd, cursor, length, MSG_NOSIGNAL) : recv(fd, cursor, length, 0);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) return FALSE;
    cursor += count; length -= count;
  }
  return TRUE;
}
static JsonNode *exchange(const gchar *request) {
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return NULL;
  struct sockaddr_un address = { .sun_family = AF_UNIX };
  struct timeval timeout = { .tv_sec = 1 };
  struct ucred credentials;
  socklen_t size = sizeof credentials;
  JsonNode *result = NULL;
  g_autofree gchar *bytes = NULL;
  g_autoptr(JsonParser) parser = json_parser_new();
  guint32 length = strlen(request);
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
  g_strlcpy(address.sun_path, "/run/tiaris-classroom/session.sock", sizeof address.sun_path);
  if (connect(fd, (struct sockaddr *) &address, sizeof address) != 0 ||
      getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &size) != 0 || credentials.uid != 0) goto done;
  if (!transfer(fd, &length, 4, TRUE) || !transfer(fd, (void *)request, length, TRUE) ||
      !transfer(fd, &length, 4, FALSE) || length == 0 || length > 65536) goto done;
  bytes = g_malloc(length + 1); bytes[length] = 0;
  if (!transfer(fd, bytes, length, FALSE) || !json_parser_load_from_data(parser, bytes, length, NULL) ||
      !JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser))) goto done;
  if (!json_object_has_member(json_node_get_object(json_parser_get_root(parser)), "error"))
    result = json_node_copy(json_parser_get_root(parser));
done:
  close(fd);
  return result;
}
static void open_app(GtkButton *button, gpointer unused) {
  (void)unused;
  const gchar *app_id = g_object_get_data(G_OBJECT(button), "app_id");
  g_autoptr(JsonBuilder) builder = json_builder_new();
  json_builder_begin_object(builder);
  json_builder_set_member_name(builder, "type"); json_builder_add_string_value(builder, "student_launch");
  json_builder_set_member_name(builder, "app_id"); json_builder_add_string_value(builder, app_id);
  json_builder_set_member_name(builder, "generation"); json_builder_add_int_value(builder, generation);
  json_builder_set_member_name(builder, "policy_revision"); json_builder_add_int_value(builder, policy_revision);
  json_builder_end_object(builder);
  g_autoptr(JsonNode) request_node = json_builder_get_root(builder);
  g_autofree gchar *request = json_to_string(request_node, FALSE);
  g_autoptr(JsonNode) response = exchange(request);
  if (!response) goto failed;
  JsonObject *result = json_node_get_object(response);
  if (!json_object_has_member(result, "accepted") || !json_object_get_boolean_member(result, "accepted")) goto failed;
  gtk_label_set_text(GTK_LABEL(status_label), dutch ? "App wordt geopend" : "Opening app");
  return;
failed:
  gtk_label_set_text(GTK_LABEL(status_label), dutch ? "De les is gewijzigd. Probeer opnieuw." : "The lesson changed. Please try again.");
}
static void session_action(GtkButton *button, gpointer unused) {
  (void)unused;
  gboolean logout = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "logout"));
  if (logout) {
    GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(window), GTK_DIALOG_MODAL,
      GTK_MESSAGE_WARNING, GTK_BUTTONS_OK_CANCEL, "%s",
      dutch ? "Afmelden? Niet-opgeslagen wijzigingen kunnen verloren gaan." : "Sign out? Unsaved changes may be lost.");
    gint response = gtk_dialog_run(GTK_DIALOG(dialog)); gtk_widget_destroy(dialog);
    if (response != GTK_RESPONSE_OK) return;
  }
  g_autoptr(JsonNode) response = exchange(logout ?
    "{\"type\":\"student_session_action\",\"action\":\"logout\"}" :
    "{\"type\":\"student_session_action\",\"action\":\"lock\"}");
  if (!response) gtk_label_set_text(GTK_LABEL(status_label),
    dutch ? "Sessieactie niet beschikbaar. Probeer opnieuw." : "Session action unavailable. Please try again.");
}
static gboolean poll_lesson(gpointer unused) {
  (void)unused;
  g_autoptr(JsonNode) node = exchange("{\"type\":\"student_poll\"}");
  JsonObject *lesson = node ? json_node_get_object(node) : NULL;
  if (!lesson || !json_object_has_member(lesson, "active") || !json_object_get_boolean_member(lesson, "active")) {
    gtk_label_set_text(GTK_LABEL(heading), "Tiaris Classroom");
    gtk_label_set_text(GTK_LABEL(remaining), dutch ? "Beheer wordt hersteld" : "Restoring session management");
    gtk_widget_set_sensitive(apps, FALSE);
    gtk_widget_show_all(window); return G_SOURCE_CONTINUE;
  }
  dutch = g_strcmp0(json_object_get_string_member(lesson, "locale"), "nl") == 0;
  gint64 current = json_object_get_int_member(lesson, "generation");
  gint64 revision = json_object_get_int_member(lesson, "policy_revision");
  JsonObject *policy = json_object_get_object_member(lesson, "session_policy");
  const gchar *digest = policy ? json_object_get_string_member(policy, "effective_policy_digest") : NULL;
  gtk_widget_set_sensitive(apps, TRUE);
  if (generation != current || policy_revision != revision || g_strcmp0(effective_digest, digest) != 0) {
    g_free(effective_digest); effective_digest = g_strdup(digest);
    generation = current; policy_revision = revision;
    GList *children = gtk_container_get_children(GTK_CONTAINER(apps));
    for (GList *item = children; item; item = item->next) gtk_widget_destroy(item->data);
    g_list_free(children);
    JsonArray *entries = json_object_get_array_member(lesson, "apps");
    for (guint i = 0; i < json_array_get_length(entries); i++) {
      JsonObject *app = json_array_get_object_element(entries, i);
      GtkWidget *button = gtk_button_new_with_label(json_object_get_string_member(app, "name"));
      g_object_set_data_full(G_OBJECT(button), "app_id", g_strdup(json_object_get_string_member(app, "app_id")), g_free);
      g_signal_connect(button, "clicked", G_CALLBACK(open_app), NULL);
      gtk_box_pack_start(GTK_BOX(apps), button, FALSE, FALSE, 0);
    }
    gtk_label_set_text(GTK_LABEL(status_label), dutch ? "Kies een toegestane app. Alt+Tab wisselt tussen apps." : "Choose an allowed app. Alt+Tab switches between apps.");
    gtk_label_set_text(GTK_LABEL(heading), json_object_get_string_member(lesson, "lesson_name"));
    gtk_widget_show_all(window);
    gtk_window_present(GTK_WINDOW(window));
  }
  JsonNode *remaining_node = json_object_get_member(lesson, "remaining_ms");
  g_autofree gchar *text = NULL;
  if (!remaining_node || JSON_NODE_HOLDS_NULL(remaining_node))
    text = g_strdup(dutch ? "Beheerde werkruimte" : "Managed workspace");
  else {
    gint64 minutes = (json_node_get_int(remaining_node) + 59999) / 60000;
    text = g_strdup_printf(dutch ? "Les actief · nog %" G_GINT64_FORMAT " min" : "Lesson active · %" G_GINT64_FORMAT " min remaining", minutes);
  }
  /* Minute updates avoid a noisy per-second accessibility announcement. */
  if (g_strcmp0(gtk_label_get_text(GTK_LABEL(remaining)), text) != 0) gtk_label_set_text(GTK_LABEL(remaining), text);
  return G_SOURCE_CONTINUE;
}
static gboolean keep_visible(GtkWidget *widget, GdkEvent *event, gpointer unused) {
  (void)widget; (void)event; (void)unused; return TRUE;
}
int main(int argc, char **argv) {
  if (getuid() == 0 || argc != 1 || prctl(PR_SET_DUMPABLE, 0) != 0) return 1;
  g_setenv("GDK_BACKEND", "wayland", TRUE);
  gtk_init(&argc, &argv);
  window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_title(GTK_WINDOW(window), "Tiaris Classroom");
  gtk_window_set_default_size(GTK_WINDOW(window), 340, 180);
  gtk_window_set_deletable(GTK_WINDOW(window), FALSE);
  g_signal_connect(window, "delete-event", G_CALLBACK(keep_visible), NULL);
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
  gtk_container_set_border_width(GTK_CONTAINER(box), 16);
  gtk_container_add(GTK_CONTAINER(window), box);
  heading = gtk_label_new(""); remaining = gtk_label_new("");
  apps = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6); status_label = gtk_label_new("");
  gtk_label_set_line_wrap(GTK_LABEL(status_label), TRUE);
  gtk_box_pack_start(GTK_BOX(box), heading, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(box), remaining, FALSE, FALSE, 0);
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 120);
  gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 360);
  gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
  gtk_container_add(GTK_CONTAINER(scroll), apps);
  gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(box), status_label, FALSE, FALSE, 0);
  GtkWidget *controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *lock = gtk_button_new_with_label("Lock");
  GtkWidget *logout = gtk_button_new_with_label("Sign out");
  g_object_set_data(G_OBJECT(logout), "logout", GINT_TO_POINTER(TRUE));
  g_signal_connect(lock, "clicked", G_CALLBACK(session_action), NULL);
  g_signal_connect(logout, "clicked", G_CALLBACK(session_action), NULL);
  gtk_box_pack_start(GTK_BOX(controls), lock, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(controls), logout, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(box), controls, FALSE, FALSE, 0);
  g_timeout_add_seconds(1, poll_lesson, NULL);
  gtk_main(); return 0;
}
