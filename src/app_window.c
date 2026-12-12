#include "app_window.h"
#include "audio_engine.h"
#include "net_server.h"
#include "qr_util.h"
#include "tray_icon.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#endif

typedef struct {
    GtkApplication *app;
    GtkApplicationWindow *window;
    GtkLabel *status_pill;
    GtkButton *power_btn;
    GtkPicture *qr_picture;
    GtkLabel *wifi_url_label;
    GtkButton *copy_url_btn;
    GtkLabel *native_addr_label;
    GtkButton *adb_btn;
    GtkLabel *adb_status_label;
    GtkLabel *client_label;
    GtkLabel *telemetry_label;
    GtkLabel *mic_device_label;
    GtkDrawingArea *vu_meter;
    GtkScale *gain_scale;
    GtkLabel *gain_value_label;
    GtkScale *gate_scale;
    GtkLabel *gate_value_label;
    GtkToggleButton *mute_btn;
    GtkLabel *error_banner;

    GtkWidget *win_output_box;
    GtkButton *win_vbcable_btn;
    GtkButton *win_refresh_dev_btn;
    GtkDropDown *win_device_dropdown;
    AudioOutputDevice win_devices[32];
    size_t win_device_count;
    bool win_has_placeholder;
    bool win_updating_dropdown;

    AudioEngine *audio;
    NetServer *net;
    TrayIcon *tray;
    GdkTexture *qr_texture;
    guint timer_id;
    bool quitting;
    char lan_ip[64];
    char wifi_url[128];
} AppState;

static void show_error(AppState *st, const char *msg) {
    if (msg && msg[0]) {
        gtk_label_set_text(st->error_banner, msg);
        gtk_widget_set_visible(GTK_WIDGET(st->error_banner), TRUE);
    } else {
        gtk_widget_set_visible(GTK_WIDGET(st->error_banner), FALSE);
    }
}

static void set_status_pill(AppState *st, const char *text, const char *css_class) {
    gtk_label_set_text(st->status_pill, text);
    gtk_widget_remove_css_class(GTK_WIDGET(st->status_pill), "pill-idle");
    gtk_widget_remove_css_class(GTK_WIDGET(st->status_pill), "pill-wait");
    gtk_widget_remove_css_class(GTK_WIDGET(st->status_pill), "pill-live");
    gtk_widget_add_css_class(GTK_WIDGET(st->status_pill), css_class);
}

static void update_power_button_ui(AppState *st, bool active) {
    if (active) {
        gtk_button_set_label(st->power_btn, "Stop Server");
        gtk_widget_remove_css_class(GTK_WIDGET(st->power_btn), "btn-start");
        gtk_widget_add_css_class(GTK_WIDGET(st->power_btn), "btn-stop");
    } else {
        gtk_button_set_label(st->power_btn, "Start Server");
        gtk_widget_remove_css_class(GTK_WIDGET(st->power_btn), "btn-stop");
        gtk_widget_add_css_class(GTK_WIDGET(st->power_btn), "btn-start");
    }
}

static void refresh_network_info(AppState *st) {
    net_get_local_ipv4(st->lan_ip, sizeof(st->lan_ip));
    snprintf(st->wifi_url, sizeof(st->wifi_url), "https://%s:%u", st->lan_ip, PHONEMIC_HTTPS_PORT);

    gtk_label_set_text(st->wifi_url_label, st->wifi_url);

    char native_txt[128];
    snprintf(native_txt, sizeof(native_txt), "%s : %u", st->lan_ip, PHONEMIC_NATIVE_PORT);
    gtk_label_set_text(st->native_addr_label, native_txt);

    if (st->qr_texture) {
        g_object_unref(st->qr_texture);
        st->qr_texture = NULL;
    }
    st->qr_texture = qr_create_texture(st->wifi_url, 6);
    if (st->qr_texture) {
        gtk_picture_set_paintable(st->qr_picture, GDK_PAINTABLE(st->qr_texture));
    }
}

static void start_services(AppState *st) {
    show_error(st, NULL);
    refresh_network_info(st);

    char err[256] = {0};
    bool audio_ok = audio_engine_start(st->audio, err, sizeof(err));
    if (!audio_ok) {
        show_error(st, err);
    }

    char net_err[256] = {0};
    if (!net_server_start(st->net,
                          PHONEMIC_HTTPS_PORT,
                          PHONEMIC_HTTP_PORT,
                          PHONEMIC_NATIVE_PORT,
                          net_err, sizeof(net_err))) {
        show_error(st, net_err);
        audio_engine_stop(st->audio);
        update_power_button_ui(st, false);
        return;
    }

    update_power_button_ui(st, true);
}

static void stop_services(AppState *st) {
    net_server_stop(st->net);
    audio_engine_stop(st->audio);
    update_power_button_ui(st, false);
    set_status_pill(st, "Offline", "pill-idle");
    gtk_label_set_text(st->client_label, "None connected");
    gtk_label_set_text(st->telemetry_label, "0 kbps • 0 ms");
    gtk_label_set_text(st->mic_device_label, "Inactive");
    gtk_widget_queue_draw(GTK_WIDGET(st->vu_meter));
}

static void on_power_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    AppState *st = user_data;
    if (net_server_is_running(st->net)) {
        stop_services(st);
    } else {
        start_services(st);
    }
}

static void on_copy_url_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    AppState *st = user_data;
    GdkClipboard *cb = gtk_widget_get_clipboard(GTK_WIDGET(st->window));
    gdk_clipboard_set_text(cb, st->wifi_url);
    gtk_button_set_label(st->copy_url_btn, "Copied!");
}

static void on_adb_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    AppState *st = user_data;
    GSubprocess *proc = G_SUBPROCESS(source);
    GError *err = NULL;
    char *stdout_buf = NULL;
    char *stderr_buf = NULL;

    if (!g_subprocess_communicate_utf8_finish(proc, res, &stdout_buf, &stderr_buf, &err)) {
        char msg[256];
        snprintf(msg, sizeof(msg), "ADB unavailable: %s", err ? err->message : "error");
        gtk_label_set_text(st->adb_status_label, msg);
        if (err) g_error_free(err);
    } else if (g_subprocess_get_successful(proc)) {
        gtk_label_set_text(st->adb_status_label,
                           "USB tunnel active! Web: http://localhost:8080 • App: 127.0.0.1:5555");
    } else {
        const char *detail = (stderr_buf && stderr_buf[0]) ? g_strstrip(stderr_buf) : "no USB phone detected";
        char msg[256];
        snprintf(msg, sizeof(msg), "ADB: %s", detail);
        gtk_label_set_text(st->adb_status_label, msg);
    }

    g_free(stdout_buf);
    g_free(stderr_buf);
    gtk_widget_set_sensitive(GTK_WIDGET(st->adb_btn), TRUE);
}

static void on_adb_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    AppState *st = user_data;
    gtk_widget_set_sensitive(GTK_WIDGET(st->adb_btn), FALSE);
    gtk_label_set_text(st->adb_status_label, "Setting up adb reverse (ports 8080 & 5555)...");

    GError *err = NULL;
#ifdef _WIN32
    char *adb_path = g_find_program_in_path("adb");
    char fallback_adb[MAX_PATH] = {0};
    if (!adb_path) {
        const char *local_app = g_getenv("LOCALAPPDATA");
        if (local_app) {
            snprintf(fallback_adb, sizeof(fallback_adb),
                     "%s\\Android\\Sdk\\platform-tools\\adb.exe", local_app);
            if (g_file_test(fallback_adb, G_FILE_TEST_EXISTS)) {
                adb_path = g_strdup(fallback_adb);
            }
        }
    }
    const char *adb_exe = adb_path ? adb_path : "adb";
    char *cmd_str = g_strdup_printf(
        "\"%s\" reverse tcp:8080 tcp:8080 && \"%s\" reverse tcp:5555 tcp:5555",
        adb_exe, adb_exe);
    const char *argv[] = { "cmd.exe", "/c", cmd_str, NULL };
#else
    const char *argv[] = {
        "sh", "-c",
        "adb reverse tcp:8080 tcp:8080 && adb reverse tcp:5555 tcp:5555",
        NULL
    };
#endif
    GSubprocess *proc = g_subprocess_newv(
        argv,
        G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE,
        &err);
#ifdef _WIN32
    g_free(cmd_str);
    g_free(adb_path);
#endif
    if (!proc) {
        gtk_label_set_text(st->adb_status_label, err ? err->message : "Failed to run adb");
        if (err) g_error_free(err);
        gtk_widget_set_sensitive(GTK_WIDGET(st->adb_btn), TRUE);
        return;
    }

    g_subprocess_communicate_utf8_async(proc, NULL, NULL, on_adb_done, st);
    g_object_unref(proc);
}

#ifdef _WIN32
static void refresh_win_audio_devices(AppState *st) {
    st->win_updating_dropdown = true;
    st->win_device_count = audio_engine_list_output_devices(st->win_devices, 32);

    bool has_vc = false;
    for (size_t i = 0; i < st->win_device_count; i++) {
        if (st->win_devices[i].is_virtual_cable) {
            has_vc = true;
            break;
        }
    }
    st->win_has_placeholder = !has_vc;
    gtk_widget_set_visible(GTK_WIDGET(st->win_vbcable_btn), !has_vc);

    GtkStringList *model = gtk_string_list_new(NULL);
    if (st->win_has_placeholder) {
        gtk_string_list_append(model, "No Virtual Cable detected (Install VB-CABLE)");
    }
    for (size_t i = 0; i < st->win_device_count; i++) {
        if (st->win_devices[i].is_virtual_cable) {
            char *lbl = g_strdup_printf("[Virtual Cable] %s", st->win_devices[i].name);
            gtk_string_list_append(model, lbl);
            g_free(lbl);
        } else {
            gtk_string_list_append(model, st->win_devices[i].name);
        }
    }

    gtk_drop_down_set_model(st->win_device_dropdown, G_LIST_MODEL(model));
    g_object_unref(model);

    if (has_vc) {
        gtk_drop_down_set_selected(st->win_device_dropdown, 0);
        audio_engine_set_output_device_id(st->audio, st->win_devices[0].id);
    } else {
        gtk_drop_down_set_selected(st->win_device_dropdown, 0);
        audio_engine_set_output_device_id(st->audio, NULL);
    }
    st->win_updating_dropdown = false;
}

static void on_win_device_selected(GObject *obj, GParamSpec *pspec, gpointer user_data) {
    (void)obj; (void)pspec;
    AppState *st = user_data;
    if (st->win_updating_dropdown) return;

    guint idx = gtk_drop_down_get_selected(st->win_device_dropdown);
    if (idx == GTK_INVALID_LIST_POSITION) return;

    if (st->win_has_placeholder) {
        if (idx == 0) {
            audio_engine_set_output_device_id(st->audio, NULL);
        } else if (idx - 1 < st->win_device_count) {
            audio_engine_set_output_device_id(st->audio, st->win_devices[idx - 1].id);
        }
    } else if (idx < st->win_device_count) {
        audio_engine_set_output_device_id(st->audio, st->win_devices[idx].id);
    }

    if (net_server_is_running(st->net)) {
        audio_engine_stop(st->audio);
        show_error(st, NULL);
        char err[256] = {0};
        if (!audio_engine_start(st->audio, err, sizeof(err))) {
            show_error(st, err);
        }
    }
}

static void on_win_refresh_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    AppState *st = user_data;
    refresh_win_audio_devices(st);
    if (net_server_is_running(st->net) && !audio_engine_is_running(st->audio)) {
        show_error(st, NULL);
        char err[256] = {0};
        if (!audio_engine_start(st->audio, err, sizeof(err))) {
            show_error(st, err);
        }
    }
}

static void on_win_vbcable_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn; (void)user_data;
    ShellExecuteW(NULL, L"open", L"https://vb-audio.com/Cable/", NULL, NULL, SW_SHOWNORMAL);
}
#endif

static void on_gain_changed(GtkRange *range, gpointer user_data) {
    AppState *st = user_data;
    double val = gtk_range_get_value(range);
    audio_engine_set_gain(st->audio, (float)(val / 100.0));
    char buf[32];
    snprintf(buf, sizeof(buf), "%.0f%%", val);
    gtk_label_set_text(st->gain_value_label, buf);
}

static void on_gate_changed(GtkRange *range, gpointer user_data) {
    AppState *st = user_data;
    double val = gtk_range_get_value(range);
    audio_engine_set_noise_gate(st->audio, (float)(val / 100.0));
    char buf[32];
    if (val < 0.1) {
        snprintf(buf, sizeof(buf), "Off");
    } else {
        snprintf(buf, sizeof(buf), "%.1f%%", val);
    }
    gtk_label_set_text(st->gate_value_label, buf);
}

static void on_mute_toggled(GtkToggleButton *btn, gpointer user_data) {
    AppState *st = user_data;
    bool muted = gtk_toggle_button_get_active(btn);
    audio_engine_set_muted(st->audio, muted);
    gtk_button_set_label(GTK_BUTTON(btn), muted ? "Microphone Muted (Click to Unmute)" : "Mute Microphone");
}

static void draw_vu_meter(GtkDrawingArea *area,
                          cairo_t *cr,
                          int width,
                          int height,
                          gpointer user_data) {
    (void)area;
    AppState *st = user_data;

    float rms = audio_engine_get_rms_level(st->audio);
    float peak = audio_engine_get_peak_level(st->audio);

    /* Slight perceptual curve (power 0.6) so quiet speech shows clearly */
    float rms_vis = powf(rms, 0.55f);
    float peak_vis = powf(peak, 0.55f);
    if (rms_vis > 1.0f) rms_vis = 1.0f;
    if (peak_vis > 1.0f) peak_vis = 1.0f;

    /* Background */
    cairo_set_source_rgb(cr, 0.05, 0.06, 0.08);
    cairo_rectangle(cr, 0, 0, width, height);
    cairo_fill(cr);

    const int segments = 32;
    const double pad = 4.0;
    const double gap = 3.0;
    double usable_w = (double)width - pad * 2.0;
    double seg_w = (usable_w - gap * (segments - 1)) / segments;
    double seg_h = (double)height - pad * 2.0;
    if (seg_w < 2.0) seg_w = 2.0;

    int active_segs = (int)roundf(rms_vis * (float)segments);
    int peak_seg = (int)roundf(peak_vis * (float)segments) - 1;

    for (int i = 0; i < segments; i++) {
        double x = pad + i * (seg_w + gap);
        double frac = (double)i / (double)(segments - 1);

        double r, g, b;
        if (frac < 0.65) {
            r = 0.13; g = 0.77; b = 0.37; /* green */
        } else if (frac < 0.85) {
            r = 0.96; g = 0.62; b = 0.04; /* amber */
        } else {
            r = 0.94; g = 0.27; b = 0.27; /* red */
        }

        if (i < active_segs) {
            cairo_set_source_rgba(cr, r, g, b, 0.95);
        } else if (i == peak_seg && peak_vis > 0.02f) {
            cairo_set_source_rgba(cr, 0.95, 0.97, 1.0, 0.9);
        } else {
            cairo_set_source_rgba(cr, r, g, b, 0.12);
        }

        cairo_rectangle(cr, x, pad, seg_w, seg_h);
        cairo_fill(cr);
    }
}

static void sync_tray(AppState *st, const NetStats *ns) {
    if (!st->tray) return;
    bool visible = gtk_widget_get_visible(GTK_WIDGET(st->window));
    bool muted = audio_engine_is_muted(st->audio);
    char detail[160];
    if (!ns->running) {
        snprintf(detail, sizeof(detail), "Server stopped");
    } else if (ns->client_connected) {
        snprintf(detail, sizeof(detail), "%s (%s) • %.0f kbps",
                 ns->client_ip, ns->client_proto, ns->kbps);
    } else {
        snprintf(detail, sizeof(detail), "Listening at %s", st->wifi_url);
    }
    tray_icon_update_state(st->tray, visible, ns->running, ns->client_connected, muted, detail);
}

static gboolean on_ui_tick(gpointer user_data) {
    AppState *st = user_data;
    NetStats ns;
    net_server_get_stats(st->net, &ns);

    sync_tray(st, &ns);

    if (!gtk_widget_get_visible(GTK_WIDGET(st->window))) {
        return G_SOURCE_CONTINUE;
    }

    if (!ns.running) {
        set_status_pill(st, "Offline", "pill-idle");
    } else if (ns.client_connected) {
        set_status_pill(st, "Streaming", "pill-live");
        char client_buf[128];
        snprintf(client_buf, sizeof(client_buf), "%s • %s", ns.client_ip, ns.client_proto);
        gtk_label_set_text(st->client_label, client_buf);
    } else {
        set_status_pill(st, "Waiting", "pill-wait");
        gtk_label_set_text(st->client_label, "Waiting for phone...");
    }

    char tel_buf[96];
    uint32_t buf_ms = audio_engine_get_buffer_ms(st->audio);
    snprintf(tel_buf, sizeof(tel_buf), "%.0f kbps • %u ms", ns.kbps, buf_ms);
    gtk_label_set_text(st->telemetry_label, tel_buf);

    if (audio_engine_is_running(st->audio)) {
        gtk_label_set_text(st->mic_device_label, audio_engine_get_active_device_name(st->audio));
    } else {
        gtk_label_set_text(st->mic_device_label, "Inactive");
    }

    gtk_widget_queue_draw(GTK_WIDGET(st->vu_meter));
    return G_SOURCE_CONTINUE;
}

static void perform_full_quit(AppState *st) {
    if (st->quitting) return;
    st->quitting = true;
    if (st->timer_id > 0) {
        g_source_remove(st->timer_id);
        st->timer_id = 0;
    }
    stop_services(st);
    if (st->tray) {
        tray_icon_free(st->tray);
        st->tray = NULL;
    }
    if (st->qr_texture) {
        g_object_unref(st->qr_texture);
        st->qr_texture = NULL;
    }
    net_server_free(st->net);
    audio_engine_free(st->audio);
    GtkApplication *app = st->app;
    GtkWindow *win = GTK_WINDOW(st->window);
    g_free(st);
    gtk_window_destroy(win);
    g_application_release(G_APPLICATION(app));
}

static void on_tray_toggle_window(void *user_data) {
    AppState *st = user_data;
    if (gtk_widget_get_visible(GTK_WIDGET(st->window))) {
        gtk_widget_set_visible(GTK_WIDGET(st->window), FALSE);
    } else {
        gtk_widget_set_visible(GTK_WIDGET(st->window), TRUE);
        gtk_window_present(GTK_WINDOW(st->window));
    }
    NetStats ns;
    net_server_get_stats(st->net, &ns);
    sync_tray(st, &ns);
}

static void on_tray_toggle_server(void *user_data) {
    AppState *st = user_data;
    on_power_clicked(st->power_btn, st);
    NetStats ns;
    net_server_get_stats(st->net, &ns);
    sync_tray(st, &ns);
}

static void on_tray_toggle_mute(void *user_data) {
    AppState *st = user_data;
    bool next = !gtk_toggle_button_get_active(st->mute_btn);
    gtk_toggle_button_set_active(st->mute_btn, next);
    NetStats ns;
    net_server_get_stats(st->net, &ns);
    sync_tray(st, &ns);
}

static void on_tray_quit(void *user_data) {
    AppState *st = user_data;
    perform_full_quit(st);
}

static gboolean on_window_close_request(GtkWindow *win, gpointer user_data) {
    AppState *st = user_data;
    if (!st->quitting && tray_icon_is_available(st->tray)) {
        gtk_widget_set_visible(GTK_WIDGET(win), FALSE);
        NetStats ns;
        net_server_get_stats(st->net, &ns);
        sync_tray(st, &ns);
        return TRUE;
    }
    perform_full_quit(st);
    return TRUE;
}

GtkWindow *phonemic_window_create(GtkApplication *app) {
    GtkSettings *settings = gtk_settings_get_default();
    if (settings) {
        g_object_set(settings, "gtk-application-prefer-dark-theme", TRUE, NULL);
    }

    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_resource(css, "/org/phonemic/app/style.css");
    gtk_style_context_add_provider_for_display(
        gdk_display_get_default(),
        GTK_STYLE_PROVIDER(css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    GtkBuilder *builder = gtk_builder_new_from_resource("/org/phonemic/app/ui/window.ui");

    AppState *st = g_new0(AppState, 1);
    st->app = app;
    g_application_hold(G_APPLICATION(app));
    st->window = GTK_APPLICATION_WINDOW(gtk_builder_get_object(builder, "main_window"));
    st->status_pill = GTK_LABEL(gtk_builder_get_object(builder, "status_pill"));
    st->power_btn = GTK_BUTTON(gtk_builder_get_object(builder, "power_btn"));
    st->qr_picture = GTK_PICTURE(gtk_builder_get_object(builder, "qr_picture"));
    st->wifi_url_label = GTK_LABEL(gtk_builder_get_object(builder, "wifi_url_label"));
    st->copy_url_btn = GTK_BUTTON(gtk_builder_get_object(builder, "copy_url_btn"));
    st->native_addr_label = GTK_LABEL(gtk_builder_get_object(builder, "native_addr_label"));
    st->adb_btn = GTK_BUTTON(gtk_builder_get_object(builder, "adb_btn"));
    st->adb_status_label = GTK_LABEL(gtk_builder_get_object(builder, "adb_status_label"));
    st->client_label = GTK_LABEL(gtk_builder_get_object(builder, "client_label"));
    st->telemetry_label = GTK_LABEL(gtk_builder_get_object(builder, "telemetry_label"));
    st->mic_device_label = GTK_LABEL(gtk_builder_get_object(builder, "mic_device_label"));
    st->vu_meter = GTK_DRAWING_AREA(gtk_builder_get_object(builder, "vu_meter"));
    st->gain_scale = GTK_SCALE(gtk_builder_get_object(builder, "gain_scale"));
    st->gain_value_label = GTK_LABEL(gtk_builder_get_object(builder, "gain_value_label"));
    st->gate_scale = GTK_SCALE(gtk_builder_get_object(builder, "gate_scale"));
    st->gate_value_label = GTK_LABEL(gtk_builder_get_object(builder, "gate_value_label"));
    st->mute_btn = GTK_TOGGLE_BUTTON(gtk_builder_get_object(builder, "mute_btn"));
    st->error_banner = GTK_LABEL(gtk_builder_get_object(builder, "error_banner"));
    st->win_output_box = GTK_WIDGET(gtk_builder_get_object(builder, "win_output_box"));
    st->win_vbcable_btn = GTK_BUTTON(gtk_builder_get_object(builder, "win_vbcable_btn"));
    st->win_refresh_dev_btn = GTK_BUTTON(gtk_builder_get_object(builder, "win_refresh_dev_btn"));
    st->win_device_dropdown = GTK_DROP_DOWN(gtk_builder_get_object(builder, "win_device_dropdown"));

    gtk_window_set_application(GTK_WINDOW(st->window), app);
    g_object_unref(builder);

    st->audio = audio_engine_new();
    st->net = net_server_new(st->audio);

    TrayCallbacks tray_cbs = {
        .on_toggle_window = on_tray_toggle_window,
        .on_toggle_server = on_tray_toggle_server,
        .on_toggle_mute = on_tray_toggle_mute,
        .on_quit = on_tray_quit,
    };
    st->tray = tray_icon_new(&tray_cbs, st);

    gtk_drawing_area_set_draw_func(st->vu_meter, draw_vu_meter, st, NULL);

    g_signal_connect(st->power_btn, "clicked", G_CALLBACK(on_power_clicked), st);
    g_signal_connect(st->copy_url_btn, "clicked", G_CALLBACK(on_copy_url_clicked), st);
    g_signal_connect(st->adb_btn, "clicked", G_CALLBACK(on_adb_clicked), st);
    g_signal_connect(st->gain_scale, "value-changed", G_CALLBACK(on_gain_changed), st);
    g_signal_connect(st->gate_scale, "value-changed", G_CALLBACK(on_gate_changed), st);
    g_signal_connect(st->mute_btn, "toggled", G_CALLBACK(on_mute_toggled), st);
    g_signal_connect(st->window, "close-request", G_CALLBACK(on_window_close_request), st);

#ifdef _WIN32
    gtk_widget_set_visible(st->win_output_box, TRUE);
    refresh_win_audio_devices(st);
    g_signal_connect(st->win_device_dropdown, "notify::selected", G_CALLBACK(on_win_device_selected), st);
    g_signal_connect(st->win_refresh_dev_btn, "clicked", G_CALLBACK(on_win_refresh_clicked), st);
    g_signal_connect(st->win_vbcable_btn, "clicked", G_CALLBACK(on_win_vbcable_clicked), st);
#endif

    start_services(st);
    st->timer_id = g_timeout_add(33, on_ui_tick, st);

    return GTK_WINDOW(st->window);
}
