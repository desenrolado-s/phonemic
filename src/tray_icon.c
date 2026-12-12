#include "tray_icon.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <shellapi.h>

#define WM_PHONEMIC_TRAY (WM_APP + 1)
#define IDM_TRAY_SHOW    1001
#define IDM_TRAY_SERVER  1002
#define IDM_TRAY_MUTE    1003
#define IDM_TRAY_QUIT    1004

struct TrayIcon {
    TrayCallbacks cbs;
    void *user_data;

    HWND hwnd;
    NOTIFYICONDATAW nid;
    HICON icon;
    bool owns_icon;
    UINT taskbar_created_msg;
    bool added;

    bool window_visible;
    bool server_running;
    bool client_connected;
    bool muted;
    char tooltip_body[160];
};

static void utf8_to_wide(const char *src, wchar_t *dst, size_t dst_chars) {
    if (!dst || dst_chars == 0) return;
    dst[0] = L'\0';
    if (!src || !src[0]) return;
    MultiByteToWideChar(CP_UTF8, 0, src, -1, dst, (int)dst_chars);
    dst[dst_chars - 1] = L'\0';
}

static void show_tray_menu(TrayIcon *t) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    const wchar_t *status_w = L"Status: Offline";
    if (t->server_running) {
        if (t->muted) status_w = L"Status: Muted";
        else if (t->client_connected) status_w = L"Status: Streaming";
        else status_w = L"Status: Waiting for phone";
    }

    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, status_w);
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, IDM_TRAY_SHOW,
                t->window_visible ? L"Hide Window" : L"Show Window");
    AppendMenuW(menu, MF_STRING, IDM_TRAY_SERVER,
                t->server_running ? L"Stop Server" : L"Start Server");
    AppendMenuW(menu, MF_STRING | (t->muted ? MF_CHECKED : MF_UNCHECKED),
                IDM_TRAY_MUTE, L"Mute Microphone");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, IDM_TRAY_QUIT, L"Quit");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(t->hwnd);
    UINT cmd = TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
        pt.x, pt.y, 0, t->hwnd, NULL);
    PostMessageW(t->hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);

    switch (cmd) {
    case IDM_TRAY_SHOW:
        if (t->cbs.on_toggle_window) t->cbs.on_toggle_window(t->user_data);
        break;
    case IDM_TRAY_SERVER:
        if (t->cbs.on_toggle_server) t->cbs.on_toggle_server(t->user_data);
        break;
    case IDM_TRAY_MUTE:
        if (t->cbs.on_toggle_mute) t->cbs.on_toggle_mute(t->user_data);
        break;
    case IDM_TRAY_QUIT:
        if (t->cbs.on_quit) t->cbs.on_quit(t->user_data);
        break;
    default:
        break;
    }
}

static LRESULT CALLBACK tray_wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    TrayIcon *t = (TrayIcon *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    if (msg == WM_NCCREATE) {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return TRUE;
    }

    if (t && t->taskbar_created_msg != 0 && msg == t->taskbar_created_msg) {
        t->added = (Shell_NotifyIconW(NIM_ADD, &t->nid) == TRUE);
        return 0;
    }

    if (t && msg == WM_PHONEMIC_TRAY) {
        if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) {
            if (t->cbs.on_toggle_window) t->cbs.on_toggle_window(t->user_data);
            return 0;
        }
        if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
            show_tray_menu(t);
            return 0;
        }
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

TrayIcon *tray_icon_new(const TrayCallbacks *cbs, void *user_data) {
    TrayIcon *t = calloc(1, sizeof(TrayIcon));
    if (!t) return NULL;
    if (cbs) t->cbs = *cbs;
    t->user_data = user_data;
    t->window_visible = true;
    snprintf(t->tooltip_body, sizeof(t->tooltip_body), "PhoneMic");

    HINSTANCE hinst = GetModuleHandleW(NULL);
    const wchar_t *cls_name = L"PhoneMicTrayWindowClass";
    WNDCLASSEXW wc = {0};
    if (!GetClassInfoExW(hinst, cls_name, &wc)) {
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = tray_wnd_proc;
        wc.hInstance = hinst;
        wc.lpszClassName = cls_name;
        RegisterClassExW(&wc);
    }

    t->hwnd = CreateWindowExW(
        0, cls_name, L"PhoneMicTray", 0,
        0, 0, 0, 0, NULL, NULL, hinst, t);
    if (!t->hwnd) {
        free(t);
        return NULL;
    }

    t->taskbar_created_msg = RegisterWindowMessageW(L"TaskbarCreated");

    t->icon = (HICON)LoadImageW(
        hinst, MAKEINTRESOURCEW(1), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR);
    if (t->icon) {
        t->owns_icon = true;
    } else {
        t->icon = LoadIconW(NULL, IDI_APPLICATION);
        t->owns_icon = false;
    }

    t->nid.cbSize = sizeof(t->nid);
    t->nid.hWnd = t->hwnd;
    t->nid.uID = 1;
    t->nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    t->nid.uCallbackMessage = WM_PHONEMIC_TRAY;
    t->nid.hIcon = t->icon;
    utf8_to_wide("PhoneMic", t->nid.szTip, sizeof(t->nid.szTip) / sizeof(wchar_t));

    t->added = (Shell_NotifyIconW(NIM_ADD, &t->nid) == TRUE);
    return t;
}

void tray_icon_free(TrayIcon *t) {
    if (!t) return;
    if (t->added) {
        Shell_NotifyIconW(NIM_DELETE, &t->nid);
        t->added = false;
    }
    if (t->owns_icon && t->icon) {
        DestroyIcon(t->icon);
    }
    if (t->hwnd) {
        DestroyWindow(t->hwnd);
    }
    free(t);
}

bool tray_icon_is_available(const TrayIcon *t) {
    return t && t->added;
}

void tray_icon_update_state(TrayIcon *t,
                            bool window_visible,
                            bool server_running,
                            bool client_connected,
                            bool muted,
                            const char *detail_text) {
    if (!t) return;

    bool tooltip_changed = (t->client_connected != client_connected) ||
                           (t->server_running != server_running) ||
                           (t->muted != muted) ||
                           (detail_text && strcmp(t->tooltip_body, detail_text) != 0);

    t->window_visible = window_visible;
    t->server_running = server_running;
    t->client_connected = client_connected;
    t->muted = muted;
    if (detail_text) {
        snprintf(t->tooltip_body, sizeof(t->tooltip_body), "%s", detail_text);
    }

    if (t->added && tooltip_changed) {
        char tip[192];
        snprintf(tip, sizeof(tip), "PhoneMic - %s", t->tooltip_body);
        utf8_to_wide(tip, t->nid.szTip, sizeof(t->nid.szTip) / sizeof(wchar_t));
        t->nid.uFlags = NIF_TIP;
        Shell_NotifyIconW(NIM_MODIFY, &t->nid);
    }
}

#else /* Linux StatusNotifierItem */

#include <gio/gio.h>
#include <libdbusmenu-glib/menuitem.h>
#include <libdbusmenu-glib/server.h>
#include <unistd.h>

#define SNI_OBJ_PATH  "/StatusNotifierItem"
#define MENU_OBJ_PATH "/MenuBar"

struct TrayIcon {
    TrayCallbacks cbs;
    void *user_data;

    GDBusConnection *conn;
    GDBusNodeInfo *introspection;
    guint reg_id;
    guint own_id;
    guint watch_id;
    char bus_name[128];

    DbusmenuServer *menu_server;
    DbusmenuMenuitem *item_status;
    DbusmenuMenuitem *item_show;
    DbusmenuMenuitem *item_server;
    DbusmenuMenuitem *item_mute;
    DbusmenuMenuitem *item_quit;

    bool watcher_present;
    bool window_visible;
    bool server_running;
    bool client_connected;
    bool muted;
    char tooltip_body[160];
};

static const gchar sni_xml[] =
    "<node>"
    "  <interface name='org.kde.StatusNotifierItem'>"
    "    <property name='Category' type='s' access='read'/>"
    "    <property name='Id' type='s' access='read'/>"
    "    <property name='Title' type='s' access='read'/>"
    "    <property name='Status' type='s' access='read'/>"
    "    <property name='WindowId' type='u' access='read'/>"
    "    <property name='IconName' type='s' access='read'/>"
    "    <property name='IconThemePath' type='s' access='read'/>"
    "    <property name='ItemIsMenu' type='b' access='read'/>"
    "    <property name='Menu' type='o' access='read'/>"
    "    <property name='ToolTip' type='(sa(iiay)ss)' access='read'/>"
    "    <method name='ContextMenu'>"
    "      <arg name='x' type='i' direction='in'/>"
    "      <arg name='y' type='i' direction='in'/>"
    "    </method>"
    "    <method name='Activate'>"
    "      <arg name='x' type='i' direction='in'/>"
    "      <arg name='y' type='i' direction='in'/>"
    "    </method>"
    "    <method name='SecondaryActivate'>"
    "      <arg name='x' type='i' direction='in'/>"
    "      <arg name='y' type='i' direction='in'/>"
    "    </method>"
    "    <method name='Scroll'>"
    "      <arg name='delta' type='i' direction='in'/>"
    "      <arg name='orientation' type='s' direction='in'/>"
    "    </method>"
    "    <signal name='NewTitle'/>"
    "    <signal name='NewIcon'/>"
    "    <signal name='NewStatus'>"
    "      <arg name='status' type='s'/>"
    "    </signal>"
    "    <signal name='NewToolTip'/>"
    "  </interface>"
    "</node>";

static void handle_method_call(GDBusConnection *connection,
                               const gchar *sender,
                               const gchar *object_path,
                               const gchar *interface_name,
                               const gchar *method_name,
                               GVariant *parameters,
                               GDBusMethodInvocation *invocation,
                               gpointer user_data) {
    (void)connection; (void)sender; (void)object_path;
    (void)interface_name; (void)parameters;
    TrayIcon *t = user_data;

    if (g_strcmp0(method_name, "Activate") == 0) {
        if (t->cbs.on_toggle_window) t->cbs.on_toggle_window(t->user_data);
    } else if (g_strcmp0(method_name, "SecondaryActivate") == 0) {
        if (t->cbs.on_toggle_mute) t->cbs.on_toggle_mute(t->user_data);
    }
    g_dbus_method_invocation_return_value(invocation, NULL);
}

static GVariant *handle_get_property(GDBusConnection *connection,
                                     const gchar *sender,
                                     const gchar *object_path,
                                     const gchar *interface_name,
                                     const gchar *property_name,
                                     GError **error,
                                     gpointer user_data) {
    (void)connection; (void)sender; (void)object_path;
    (void)interface_name; (void)error;
    TrayIcon *t = user_data;

    if (g_strcmp0(property_name, "Category") == 0) {
        return g_variant_new_string("Hardware");
    }
    if (g_strcmp0(property_name, "Id") == 0) {
        return g_variant_new_string("phonemic");
    }
    if (g_strcmp0(property_name, "Title") == 0) {
        return g_variant_new_string("PhoneMic");
    }
    if (g_strcmp0(property_name, "Status") == 0) {
        return g_variant_new_string(t->server_running ? "Active" : "Passive");
    }
    if (g_strcmp0(property_name, "WindowId") == 0) {
        return g_variant_new_uint32(0);
    }
    if (g_strcmp0(property_name, "IconName") == 0) {
        if (t->muted) return g_variant_new_string("microphone-sensitivity-muted");
        return g_variant_new_string("phonemic");
    }
    if (g_strcmp0(property_name, "IconThemePath") == 0) {
        return g_variant_new_string("");
    }
    if (g_strcmp0(property_name, "ItemIsMenu") == 0) {
        return g_variant_new_boolean(FALSE);
    }
    if (g_strcmp0(property_name, "Menu") == 0) {
        return g_variant_new_object_path(MENU_OBJ_PATH);
    }
    if (g_strcmp0(property_name, "ToolTip") == 0) {
        GVariantBuilder arr;
        g_variant_builder_init(&arr, G_VARIANT_TYPE("a(iiay)"));
        return g_variant_new("(sa(iiay)ss)",
                             "phonemic",
                             &arr,
                             "PhoneMic",
                             t->tooltip_body);
    }
    return NULL;
}

static const GDBusInterfaceVTable sni_vtable = {
    .method_call = handle_method_call,
    .get_property = handle_get_property,
    .set_property = NULL,
};

static void register_with_watcher(TrayIcon *t) {
    if (!t->conn || !t->watcher_present || t->reg_id == 0) return;

    g_dbus_connection_call(
        t->conn,
        "org.kde.StatusNotifierWatcher",
        "/StatusNotifierWatcher",
        "org.kde.StatusNotifierWatcher",
        "RegisterStatusNotifierItem",
        g_variant_new("(s)", t->bus_name),
        NULL,
        G_DBUS_CALL_FLAGS_NONE,
        -1,
        NULL,
        NULL,
        NULL);
}

static void on_watcher_appeared(GDBusConnection *conn,
                                const gchar *name,
                                const gchar *name_owner,
                                gpointer user_data) {
    (void)conn; (void)name; (void)name_owner;
    TrayIcon *t = user_data;
    t->watcher_present = true;
    register_with_watcher(t);
}

static void on_watcher_vanished(GDBusConnection *conn,
                                const gchar *name,
                                gpointer user_data) {
    (void)conn; (void)name;
    TrayIcon *t = user_data;
    t->watcher_present = false;
}

static void on_menu_show(DbusmenuMenuitem *item, guint ts, gpointer user_data) {
    (void)item; (void)ts;
    TrayIcon *t = user_data;
    if (t->cbs.on_toggle_window) t->cbs.on_toggle_window(t->user_data);
}

static void on_menu_server(DbusmenuMenuitem *item, guint ts, gpointer user_data) {
    (void)item; (void)ts;
    TrayIcon *t = user_data;
    if (t->cbs.on_toggle_server) t->cbs.on_toggle_server(t->user_data);
}

static void on_menu_mute(DbusmenuMenuitem *item, guint ts, gpointer user_data) {
    (void)item; (void)ts;
    TrayIcon *t = user_data;
    if (t->cbs.on_toggle_mute) t->cbs.on_toggle_mute(t->user_data);
}

static void on_menu_quit(DbusmenuMenuitem *item, guint ts, gpointer user_data) {
    (void)item; (void)ts;
    TrayIcon *t = user_data;
    if (t->cbs.on_quit) t->cbs.on_quit(t->user_data);
}

static void build_menu(TrayIcon *t) {
    t->menu_server = dbusmenu_server_new(MENU_OBJ_PATH);
    DbusmenuMenuitem *root = dbusmenu_menuitem_new();

    t->item_status = dbusmenu_menuitem_new();
    dbusmenu_menuitem_property_set(t->item_status, DBUSMENU_MENUITEM_PROP_LABEL, "PhoneMic: Starting...");
    dbusmenu_menuitem_property_set_bool(t->item_status, DBUSMENU_MENUITEM_PROP_ENABLED, FALSE);
    dbusmenu_menuitem_child_append(root, t->item_status);

    DbusmenuMenuitem *sep1 = dbusmenu_menuitem_new();
    dbusmenu_menuitem_property_set(sep1, DBUSMENU_MENUITEM_PROP_TYPE, "separator");
    dbusmenu_menuitem_child_append(root, sep1);

    t->item_show = dbusmenu_menuitem_new();
    dbusmenu_menuitem_property_set(t->item_show, DBUSMENU_MENUITEM_PROP_LABEL, "Hide Window");
    g_signal_connect(t->item_show, DBUSMENU_MENUITEM_SIGNAL_ITEM_ACTIVATED, G_CALLBACK(on_menu_show), t);
    dbusmenu_menuitem_child_append(root, t->item_show);

    t->item_server = dbusmenu_menuitem_new();
    dbusmenu_menuitem_property_set(t->item_server, DBUSMENU_MENUITEM_PROP_LABEL, "Stop Server");
    g_signal_connect(t->item_server, DBUSMENU_MENUITEM_SIGNAL_ITEM_ACTIVATED, G_CALLBACK(on_menu_server), t);
    dbusmenu_menuitem_child_append(root, t->item_server);

    t->item_mute = dbusmenu_menuitem_new();
    dbusmenu_menuitem_property_set(t->item_mute, DBUSMENU_MENUITEM_PROP_LABEL, "Mute Microphone");
    dbusmenu_menuitem_property_set(t->item_mute, DBUSMENU_MENUITEM_PROP_TOGGLE_TYPE, DBUSMENU_MENUITEM_TOGGLE_CHECK);
    dbusmenu_menuitem_property_set_int(t->item_mute, DBUSMENU_MENUITEM_PROP_TOGGLE_STATE, DBUSMENU_MENUITEM_TOGGLE_STATE_UNCHECKED);
    g_signal_connect(t->item_mute, DBUSMENU_MENUITEM_SIGNAL_ITEM_ACTIVATED, G_CALLBACK(on_menu_mute), t);
    dbusmenu_menuitem_child_append(root, t->item_mute);

    DbusmenuMenuitem *sep2 = dbusmenu_menuitem_new();
    dbusmenu_menuitem_property_set(sep2, DBUSMENU_MENUITEM_PROP_TYPE, "separator");
    dbusmenu_menuitem_child_append(root, sep2);

    t->item_quit = dbusmenu_menuitem_new();
    dbusmenu_menuitem_property_set(t->item_quit, DBUSMENU_MENUITEM_PROP_LABEL, "Quit");
    g_signal_connect(t->item_quit, DBUSMENU_MENUITEM_SIGNAL_ITEM_ACTIVATED, G_CALLBACK(on_menu_quit), t);
    dbusmenu_menuitem_child_append(root, t->item_quit);

    dbusmenu_server_set_root(t->menu_server, root);
    g_object_unref(root);
}

static void on_bus_acquired(GDBusConnection *conn, const gchar *name, gpointer user_data) {
    (void)name;
    TrayIcon *t = user_data;
    t->conn = g_object_ref(conn);

    GError *err = NULL;
    t->reg_id = g_dbus_connection_register_object(
        conn,
        SNI_OBJ_PATH,
        t->introspection->interfaces[0],
        &sni_vtable,
        t,
        NULL,
        &err);
    if (err) {
        fprintf(stderr, "[tray] Failed to register StatusNotifierItem: %s\n", err->message);
        g_error_free(err);
        return;
    }

    register_with_watcher(t);
}

TrayIcon *tray_icon_new(const TrayCallbacks *cbs, void *user_data) {
    TrayIcon *t = calloc(1, sizeof(TrayIcon));
    if (!t) return NULL;
    if (cbs) t->cbs = *cbs;
    t->user_data = user_data;
    t->window_visible = true;
    snprintf(t->tooltip_body, sizeof(t->tooltip_body), "PipeWire virtual microphone");

    GError *err = NULL;
    t->introspection = g_dbus_node_info_new_for_xml(sni_xml, &err);
    if (!t->introspection) {
        if (err) g_error_free(err);
        free(t);
        return NULL;
    }

    build_menu(t);

    snprintf(t->bus_name, sizeof(t->bus_name), "org.kde.StatusNotifierItem-%d-1", (int)getpid());
    t->own_id = g_bus_own_name(
        G_BUS_TYPE_SESSION,
        t->bus_name,
        G_BUS_NAME_OWNER_FLAGS_NONE,
        on_bus_acquired,
        NULL,
        NULL,
        t,
        NULL);

    t->watch_id = g_bus_watch_name(
        G_BUS_TYPE_SESSION,
        "org.kde.StatusNotifierWatcher",
        G_BUS_NAME_WATCHER_FLAGS_NONE,
        on_watcher_appeared,
        on_watcher_vanished,
        t,
        NULL);

    return t;
}

void tray_icon_free(TrayIcon *t) {
    if (!t) return;
    if (t->watch_id) g_bus_unwatch_name(t->watch_id);
    if (t->own_id) g_bus_unown_name(t->own_id);
    if (t->conn) {
        if (t->reg_id) g_dbus_connection_unregister_object(t->conn, t->reg_id);
        g_object_unref(t->conn);
    }
    if (t->menu_server) g_object_unref(t->menu_server);
    if (t->introspection) g_dbus_node_info_unref(t->introspection);
    free(t);
}

bool tray_icon_is_available(const TrayIcon *t) {
    return t && t->watcher_present;
}

void tray_icon_update_state(TrayIcon *t,
                            bool window_visible,
                            bool server_running,
                            bool client_connected,
                            bool muted,
                            const char *detail_text) {
    if (!t) return;

    bool status_changed = (t->server_running != server_running);
    bool mute_changed = (t->muted != muted);
    bool tooltip_changed = (t->client_connected != client_connected) ||
                           (detail_text && strcmp(t->tooltip_body, detail_text) != 0);

    t->window_visible = window_visible;
    t->server_running = server_running;
    t->client_connected = client_connected;
    t->muted = muted;
    if (detail_text) {
        snprintf(t->tooltip_body, sizeof(t->tooltip_body), "%s", detail_text);
    }

    dbusmenu_menuitem_property_set(
        t->item_show,
        DBUSMENU_MENUITEM_PROP_LABEL,
        window_visible ? "Hide Window" : "Show Window");
    dbusmenu_menuitem_property_set(
        t->item_server,
        DBUSMENU_MENUITEM_PROP_LABEL,
        server_running ? "Stop Server" : "Start Server");
    dbusmenu_menuitem_property_set_int(
        t->item_mute,
        DBUSMENU_MENUITEM_PROP_TOGGLE_STATE,
        muted ? DBUSMENU_MENUITEM_TOGGLE_STATE_CHECKED : DBUSMENU_MENUITEM_TOGGLE_STATE_UNCHECKED);

    char status_lbl[192];
    if (!server_running) {
        snprintf(status_lbl, sizeof(status_lbl), "Status: Offline");
    } else if (muted) {
        snprintf(status_lbl, sizeof(status_lbl), "Status: Muted");
    } else if (client_connected) {
        snprintf(status_lbl, sizeof(status_lbl), "Status: Streaming");
    } else {
        snprintf(status_lbl, sizeof(status_lbl), "Status: Waiting for phone");
    }
    dbusmenu_menuitem_property_set(t->item_status, DBUSMENU_MENUITEM_PROP_LABEL, status_lbl);

    if (t->conn && t->reg_id) {
        if (status_changed) {
            g_dbus_connection_emit_signal(
                t->conn, NULL, SNI_OBJ_PATH, "org.kde.StatusNotifierItem", "NewStatus",
                g_variant_new("(s)", server_running ? "Active" : "Passive"), NULL);
        }
        if (mute_changed) {
            g_dbus_connection_emit_signal(
                t->conn, NULL, SNI_OBJ_PATH, "org.kde.StatusNotifierItem", "NewIcon", NULL, NULL);
        }
        if (tooltip_changed) {
            g_dbus_connection_emit_signal(
                t->conn, NULL, SNI_OBJ_PATH, "org.kde.StatusNotifierItem", "NewToolTip", NULL, NULL);
        }
    }
}

#endif /* _WIN32 */
