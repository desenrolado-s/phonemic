#ifndef PHONEMIC_TRAY_ICON_H
#define PHONEMIC_TRAY_ICON_H

#include <stdbool.h>

typedef struct TrayIcon TrayIcon;

typedef struct {
    void (*on_toggle_window)(void *user_data);
    void (*on_toggle_server)(void *user_data);
    void (*on_toggle_mute)(void *user_data);
    void (*on_quit)(void *user_data);
} TrayCallbacks;

TrayIcon *tray_icon_new(const TrayCallbacks *cbs, void *user_data);
void tray_icon_free(TrayIcon *tray);

bool tray_icon_is_available(const TrayIcon *tray);
void tray_icon_update_state(TrayIcon *tray,
                            bool window_visible,
                            bool server_running,
                            bool client_connected,
                            bool muted,
                            const char *detail_text);

#endif /* PHONEMIC_TRAY_ICON_H */
