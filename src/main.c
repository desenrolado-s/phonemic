#include "app_window.h"
#include <gtk/gtk.h>

static void on_activate(GtkApplication *app, gpointer user_data) {
    (void)user_data;
    GList *windows = gtk_application_get_windows(app);
    if (windows && windows->data) {
        GtkWindow *existing = GTK_WINDOW(windows->data);
        gtk_widget_set_visible(GTK_WIDGET(existing), TRUE);
        gtk_window_present(existing);
        return;
    }
    GtkWindow *win = phonemic_window_create(app);
    gtk_window_present(win);
}

int main(int argc, char *argv[]) {
    GtkApplication *app = gtk_application_new("org.phonemic.app", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
    int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}
