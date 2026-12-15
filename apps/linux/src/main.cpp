#include "json_util.hpp"
#include "lanhub/lanhub.h"
#include "linux_remote.hpp"

#include <gtk/gtk.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

std::string format_bps(uint64_t bps) {
    char buf[64]{};
    if (bps >= 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f MB/s", static_cast<double>(bps) / (1024.0 * 1024.0));
    } else if (bps >= 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f KB/s", static_cast<double>(bps) / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%llu B/s", static_cast<unsigned long long>(bps));
    }
    return buf;
}

std::vector<std::string> split_json_objects(const std::string& arr_json) {
    std::vector<std::string> out;
    bool in_str = false;
    bool esc = false;
    int depth = 0;
    size_t start = std::string::npos;

    for (size_t i = 0; i < arr_json.size(); ++i) {
        char c = arr_json[i];
        if (esc) {
            esc = false;
            continue;
        }
        if (c == '\\' && in_str) {
            esc = true;
            continue;
        }
        if (c == '\"') {
            in_str = !in_str;
            continue;
        }
        if (in_str) continue;
        if (c == '{') {
            if (depth == 0) start = i;
            ++depth;
        } else if (c == '}') {
            --depth;
            if (depth == 0 && start != std::string::npos) {
                out.push_back(arr_json.substr(start, i - start + 1));
                start = std::string::npos;
            }
        }
    }
    return out;
}

std::string extract_array_after_key(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\":";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return "[]";
    size_t lb = json.find('[', pos + needle.size());
    if (lb == std::string::npos) return "[]";
    size_t rb = json.rfind(']');
    if (rb == std::string::npos || rb <= lb) return "[]";
    return json.substr(lb, rb - lb + 1);
}

struct LinuxMetrics {
    int32_t battery_pct = -1;
    bool is_charging = false;
    uint64_t rx_bps = 0;
    uint64_t tx_bps = 0;
};

class LinuxMetricsCollector {
public:
    LinuxMetrics sample() {
        LinuxMetrics m;
        read_battery(m);
        read_network(m);
        return m;
    }

private:
    void read_battery(LinuxMetrics& m) {
        namespace fs = std::filesystem;
        try {
            fs::path ps_dir("/sys/class/power_supply");
            if (!fs::exists(ps_dir)) return;
            for (const auto& entry : fs::directory_iterator(ps_dir)) {
                std::string name = entry.path().filename().string();
                if (name.rfind("BAT", 0) != 0) continue;
                std::ifstream cap(entry.path() / "capacity");
                int pct = -1;
                if (cap >> pct) {
                    m.battery_pct = pct;
                    std::ifstream st(entry.path() / "status");
                    std::string status;
                    std::getline(st, status);
                    m.is_charging = (status.find("Charging") != std::string::npos ||
                                     status.find("Full") != std::string::npos);
                    return;
                }
            }
        } catch (...) {
        }
    }

    void read_network(LinuxMetrics& m) {
        std::ifstream in("/proc/net/dev");
        std::string line;
        uint64_t total_rx = 0, total_tx = 0;
        while (std::getline(in, line)) {
            auto colon = line.find(':');
            if (colon == std::string::npos) continue;
            std::string iface = line.substr(0, colon);
            auto first = iface.find_first_not_of(" \t");
            if (first != std::string::npos) iface.erase(0, first);
            if (iface == "lo" || iface.rfind("docker", 0) == 0 || iface.rfind("veth", 0) == 0) continue;

            std::istringstream ss(line.substr(colon + 1));
            uint64_t rx_bytes = 0, d = 0, tx_bytes = 0;
            if (ss >> rx_bytes >> d >> d >> d >> d >> d >> d >> d >> tx_bytes) {
                total_rx += rx_bytes;
                total_tx += tx_bytes;
            }
        }
        auto now = std::chrono::steady_clock::now();
        if (has_prev_) {
            double dt = std::chrono::duration<double>(now - prev_time_).count();
            if (dt > 0.1) {
                m.rx_bps = total_rx >= prev_rx_ ? static_cast<uint64_t>((total_rx - prev_rx_) / dt) : 0;
                m.tx_bps = total_tx >= prev_tx_ ? static_cast<uint64_t>((total_tx - prev_tx_) / dt) : 0;
            }
        }
        prev_rx_ = total_rx;
        prev_tx_ = total_tx;
        prev_time_ = now;
        has_prev_ = true;
    }

    bool has_prev_ = false;
    uint64_t prev_rx_ = 0;
    uint64_t prev_tx_ = 0;
    std::chrono::steady_clock::time_point prev_time_;
};

struct AppState {
    LanhubHandle* handle = nullptr;
    LinuxMetricsCollector metrics;
    GtkWidget* window = nullptr;
    GtkWidget* status_label = nullptr;
    GtkWidget* relay_btn = nullptr;
    GtkWidget* allow_remote_check = nullptr;
    GtkWidget* peers_box = nullptr;
    GtkWidget* notifs_box = nullptr;
    GtkWidget* clip_box = nullptr;
    GtkWidget* transfers_box = nullptr;
    GtkWidget* auto_apply_check = nullptr;
    GtkTextBuffer* log_buffer = nullptr;
    GtkWidget* active_pin_dialog = nullptr;
    std::string last_local_clip;

    lanhub_linux::RemoteToast remote_toast;
    lanhub_linux::X11InputInjector input_injector;
    lanhub_linux::X11ScreenHost screen_host;
    std::string active_host_peer_id;
    lanhub_linux::RemoteViewerWindow* viewer = nullptr;
};

struct PeerActionCtx {
    AppState* app = nullptr;
    std::string target;
    std::string peer_name;
    std::string peer_os;
};

struct UiEventData {
    AppState* app = nullptr;
    LanhubEventType type = LANHUB_EVENT_LOG;
    std::string payload;
};

struct UiVideoFrame {
    AppState* app = nullptr;
    std::string peer_id;
    std::vector<uint8_t> jpeg;
};

void free_peer_action_ctx(gpointer ud, GClosure*) {
    delete static_cast<PeerActionCtx*>(ud);
}

void append_log(AppState* app, const std::string& level, const std::string& msg) {
    if (!app || !app->log_buffer) return;
    std::string line = "[" + level + "] " + msg + "\n";
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(app->log_buffer, &end);
    gtk_text_buffer_insert(app->log_buffer, &end, line.c_str(), -1);
}

void clear_container(GtkWidget* container) {
    GList* children = gtk_container_get_children(GTK_CONTAINER(container));
    for (GList* it = children; it != nullptr; it = it->next) {
        gtk_widget_destroy(GTK_WIDGET(it->data));
    }
    g_list_free(children);
}

void pick_and_send_images(AppState* app, const std::string& peer_id) {
    GtkWidget* dlg = gtk_file_chooser_dialog_new(
        "选择要发送的原图",
        GTK_WINDOW(app->window),
        GTK_FILE_CHOOSER_ACTION_OPEN,
        "取消", GTK_RESPONSE_CANCEL,
        "发送", GTK_RESPONSE_ACCEPT,
        nullptr
    );
    gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(dlg), TRUE);
    GtkFileFilter* filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "图片文件");
    gtk_file_filter_add_mime_type(filter, "image/*");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dlg), filter);

    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        GSList* files = gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(dlg));
        for (GSList* it = files; it != nullptr; it = it->next) {
            char* path = static_cast<char*>(it->data);
            std::string fname = std::filesystem::path(path).filename().string();
            lanhub_send_image_file(app->handle, peer_id.empty() ? nullptr : peer_id.c_str(), path, fname.c_str());
            g_free(path);
        }
        g_slist_free(files);
    }
    gtk_widget_destroy(dlg);
}

void close_pin_dialog(AppState* app) {
    if (app->active_pin_dialog) {
        gtk_widget_destroy(app->active_pin_dialog);
        app->active_pin_dialog = nullptr;
    }
}

void on_pin_display_response(GtkDialog* d, gint resp, gpointer ud) {
    auto* ctx = static_cast<PeerActionCtx*>(ud);
    if (resp == GTK_RESPONSE_CANCEL || resp == GTK_RESPONSE_DELETE_EVENT) {
        lanhub_cancel_pair(ctx->app->handle, ctx->target.c_str());
    }
    if (ctx->app->active_pin_dialog == GTK_WIDGET(d)) {
        ctx->app->active_pin_dialog = nullptr;
    }
    gtk_widget_destroy(GTK_WIDGET(d));
}

void on_pair_btn_clicked(GtkButton*, gpointer ud) {
    auto* ctx = static_cast<PeerActionCtx*>(ud);
    lanhub_start_pair(ctx->app->handle, ctx->target.c_str());
}

void on_send_img_peer_clicked(GtkButton*, gpointer ud) {
    auto* ctx = static_cast<PeerActionCtx*>(ud);
    pick_and_send_images(ctx->app, ctx->target);
}

void on_unpair_btn_clicked(GtkButton*, gpointer ud) {
    auto* ctx = static_cast<PeerActionCtx*>(ud);
    lanhub_unpair(ctx->app->handle, ctx->target.c_str());
}

void on_remote_btn_clicked(GtkButton*, gpointer ud) {
    auto* ctx = static_cast<PeerActionCtx*>(ud);
    AppState* app = ctx->app;
    if (app->viewer) {
        app->viewer->close();
        delete app->viewer;
        app->viewer = nullptr;
    }
    auto* v = new lanhub_linux::RemoteViewerWindow();
    v->handle = app->handle;
    v->peer_id = ctx->target;
    v->peer_name = ctx->peer_name;
    v->peer_os = ctx->peer_os;
    v->on_closed = [app, v]() {
        if (app->viewer == v) {
            app->viewer = nullptr;
        }
        delete v;
    };
    app->viewer = v;
    v->open(GTK_WINDOW(app->window));
}

void on_scan_clicked(GtkButton*, gpointer ud) {
    lanhub_trigger_scan(static_cast<AppState*>(ud)->handle);
}

void update_relay_btn_label(AppState* app, const std::string& json_str) {
    if (!app || !app->relay_btn) return;
    auto f = lanhub::json::parse_flat_object(json_str);
    bool enabled = (f["enabled"] == "true");
    bool connected = (f["connected"] == "true");
    const char* txt = connected ? "中继:已连" : (enabled ? "中继:连接中" : "中继服务器");
    gtk_button_set_label(GTK_BUTTON(app->relay_btn), txt);
}

void on_relay_config_clicked(GtkButton*, gpointer ud) {
    auto* app = static_cast<AppState*>(ud);
    if (!app || !app->handle) return;

    std::string cur_json = lanhub_get_relay_config_json(app->handle);
    auto f = lanhub::json::parse_flat_object(cur_json);
    bool cur_enabled = (f["enabled"] == "true");
    std::string cur_host = f["host"];
    std::string cur_port = (f["port"].empty() || f["port"] == "0") ? "53320" : f["port"];
    std::string cur_token = f["token"];
    std::string cur_status = f["status"].empty() ? "未配置（仅局域网）" : f["status"];

    GtkWidget* dlg = gtk_dialog_new_with_buttons(
        "远程中继服务器设置",
        GTK_WINDOW(app->window),
        GTK_DIALOG_DESTROY_WITH_PARENT,
        "清除（仅局域网）", GTK_RESPONSE_REJECT,
        "取消", GTK_RESPONSE_CANCEL,
        "保存并连接", GTK_RESPONSE_OK,
        nullptr
    );
    if (!cur_enabled) {
        gtk_dialog_set_response_sensitive(GTK_DIALOG(dlg), GTK_RESPONSE_REJECT, FALSE);
    }

    GtkWidget* area = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    gtk_container_set_border_width(GTK_CONTAINER(area), 14);
    gtk_box_set_spacing(GTK_BOX(area), 8);

    GtkWidget* desc = gtk_label_new("默认仅使用局域网直连。配置中继服务器后将额外接入跨网设备（同局域网仍优先直连）。");
    gtk_label_set_line_wrap(GTK_LABEL(desc), TRUE);
    gtk_label_set_xalign(GTK_LABEL(desc), 0.0f);
    gtk_box_pack_start(GTK_BOX(area), desc, FALSE, FALSE, 0);

    std::string st_txt = "当前状态：" + cur_status;
    GtkWidget* st_lbl = gtk_label_new(st_txt.c_str());
    gtk_label_set_xalign(GTK_LABEL(st_lbl), 0.0f);
    gtk_box_pack_start(GTK_BOX(area), st_lbl, FALSE, FALSE, 0);

    GtkWidget* host_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(host_entry), "服务器 IP 或域名（如 1.2.3.4）");
    gtk_entry_set_text(GTK_ENTRY(host_entry), cur_host.c_str());
    gtk_box_pack_start(GTK_BOX(area), host_entry, FALSE, FALSE, 0);

    GtkWidget* port_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(port_entry), "端口（默认 53320）");
    gtk_entry_set_text(GTK_ENTRY(port_entry), cur_port.c_str());
    gtk_box_pack_start(GTK_BOX(area), port_entry, FALSE, FALSE, 0);

    GtkWidget* token_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(token_entry), "接入密钥 Token（可选）");
    gtk_entry_set_text(GTK_ENTRY(token_entry), cur_token.c_str());
    gtk_box_pack_start(GTK_BOX(area), token_entry, FALSE, FALSE, 0);

    gtk_widget_show_all(dlg);
    gint resp = gtk_dialog_run(GTK_DIALOG(dlg));
    if (resp == GTK_RESPONSE_OK) {
        const char* h = gtk_entry_get_text(GTK_ENTRY(host_entry));
        const char* ps = gtk_entry_get_text(GTK_ENTRY(port_entry));
        const char* t = gtk_entry_get_text(GTK_ENTRY(token_entry));
        int p = 53320;
        try { p = std::stoi(ps ? ps : "53320"); } catch (...) { p = 53320; }
        if (p <= 0 || p > 65535) p = 53320;
        lanhub_set_relay_config(app->handle, h ? h : "", static_cast<uint16_t>(p), t ? t : "");
        update_relay_btn_label(app, lanhub_get_relay_config_json(app->handle));
    } else if (resp == GTK_RESPONSE_REJECT) {
        lanhub_set_relay_config(app->handle, "", 0, "");
        update_relay_btn_label(app, lanhub_get_relay_config_json(app->handle));
    }
    gtk_widget_destroy(dlg);
}

void on_send_img_all_clicked(GtkButton*, gpointer ud) {
    pick_and_send_images(static_cast<AppState*>(ud), "");
}

void on_push_clip_clicked(GtkButton*, gpointer ud) {
    auto* a = static_cast<AppState*>(ud);
    GtkClipboard* cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    gchar* txt = gtk_clipboard_wait_for_text(cb);
    if (txt && txt[0] != '\0') {
        a->last_local_clip = txt;
        lanhub_send_clipboard_text(a->handle, txt);
        g_free(txt);
        return;
    }
    if (txt) g_free(txt);
    GdkPixbuf* pb = gtk_clipboard_wait_for_image(cb);
    if (pb) {
        gchar* png_buf = nullptr;
        gsize png_len = 0;
        if (gdk_pixbuf_save_to_buffer(pb, &png_buf, &png_len, "png", nullptr, nullptr)) {
            lanhub_send_clipboard_image(a->handle, reinterpret_cast<const uint8_t*>(png_buf), png_len);
            g_free(png_buf);
        }
        g_object_unref(pb);
    }
}

void show_pin_display_dialog(AppState* app, const std::string& peer_name, const std::string& session_id, const std::string& pin) {
    close_pin_dialog(app);
    std::string fmt_pin = pin.size() == 6 ? (pin.substr(0, 3) + " " + pin.substr(3)) : pin;
    GtkWidget* dlg = gtk_message_dialog_new(
        GTK_WINDOW(app->window),
        GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_INFO,
        GTK_BUTTONS_CANCEL,
        "「%s」请求配对\n\n6 位配对码：%s\n\n请在对端输入此配对码（60 秒有效）",
        peer_name.c_str(),
        fmt_pin.c_str()
    );
    app->active_pin_dialog = dlg;

    g_signal_connect_data(
        dlg, "response",
        G_CALLBACK(on_pin_display_response),
        new PeerActionCtx{app, session_id},
        free_peer_action_ctx,
        static_cast<GConnectFlags>(0)
    );
    gtk_widget_show_all(dlg);
}

void show_pin_input_dialog(AppState* app, const std::string& peer_name, const std::string& session_id) {
    close_pin_dialog(app);
    GtkWidget* dlg = gtk_dialog_new_with_buttons(
        "输入 6 位配对码",
        GTK_WINDOW(app->window),
        GTK_DIALOG_DESTROY_WITH_PARENT,
        "取消", GTK_RESPONSE_CANCEL,
        "确认配对", GTK_RESPONSE_OK,
        nullptr
    );
    GtkWidget* area = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    gtk_container_set_border_width(GTK_CONTAINER(area), 14);
    gtk_box_set_spacing(GTK_BOX(area), 10);

    std::string prompt = "请输入「" + peer_name + "」屏幕上显示的 6 位配对码：";
    gtk_box_pack_start(GTK_BOX(area), gtk_label_new(prompt.c_str()), FALSE, FALSE, 0);
    GtkWidget* entry = gtk_entry_new();
    gtk_entry_set_max_length(GTK_ENTRY(entry), 6);
    gtk_box_pack_start(GTK_BOX(area), entry, FALSE, FALSE, 0);
    gtk_widget_show_all(dlg);

    app->active_pin_dialog = dlg;
    gint resp = gtk_dialog_run(GTK_DIALOG(dlg));
    if (resp == GTK_RESPONSE_OK) {
        const char* pin_text = gtk_entry_get_text(GTK_ENTRY(entry));
        lanhub_submit_pair_pin(app->handle, session_id.c_str(), pin_text ? pin_text : "");
    } else {
        lanhub_cancel_pair(app->handle, session_id.c_str());
    }
    if (app->active_pin_dialog == dlg) {
        app->active_pin_dialog = nullptr;
        gtk_widget_destroy(dlg);
    }
}

void rebuild_peers_ui(AppState* app, const std::string& payload) {
    clear_container(app->peers_box);
    std::string arr = extract_array_after_key(payload, "peers");
    auto objs = split_json_objects(arr);
    if (objs.empty()) {
        gtk_box_pack_start(GTK_BOX(app->peers_box), gtk_label_new("正在扫描局域网内的 LanHub 设备..."), FALSE, FALSE, 12);
        gtk_widget_show_all(app->peers_box);
        return;
    }

    for (const auto& obj_str : objs) {
        auto f = lanhub::json::parse_flat_object(obj_str);
        std::string id = f["device_id"];
        std::string name = f["device_name"];
        std::string os = f["os"];
        std::string ip = f["ip"];
        std::string port = f["port"];
        std::string fp = f["fp_short"];
        bool paired = (f["paired"] == "true");
        bool connected = (f["connected"] == "true");

        int bat = -1;
        uint64_t rx = 0, tx = 0;
        int notif = -1;
        try { bat = std::stoi(f["battery_pct"]); } catch (...) {}
        try { rx = std::stoull(f["net_rx_bps"]); } catch (...) {}
        try { tx = std::stoull(f["net_tx_bps"]); } catch (...) {}
        try { notif = std::stoi(f["unread_notifications"]); } catch (...) {}
        bool chg = (f["is_charging"] == "true");

        GtkWidget* frame = gtk_frame_new(nullptr);
        GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        gtk_container_set_border_width(GTK_CONTAINER(row), 10);
        gtk_container_add(GTK_CONTAINER(frame), row);

        std::string status = (paired && connected) ? "已加密连接" : (paired ? "已配对·重连中" : "未配对");
        std::string bat_str = bat >= 0 ? (std::to_string(bat) + "%" + (chg ? " ⚡" : "")) : "--";
        std::string notif_str = notif >= 0 ? (std::to_string(notif) + " 条") : "--";
        bool via_relay = (f["via_relay"] == "true");
        std::string ep = via_relay ? "服务器中继" : (ip + ":" + port);

        std::string info_text =
            name + "  [" + status + "]\n" +
            os + " · " + ep + " · FP " + fp + "\n" +
            "电量: " + bat_str + "  |  ↓" + format_bps(rx) + " ↑" + format_bps(tx) + "  |  消息: " + notif_str;

        GtkWidget* lbl = gtk_label_new(info_text.c_str());
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_box_pack_start(GTK_BOX(row), lbl, TRUE, TRUE, 0);

        GtkWidget* btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        if (!paired) {
            GtkWidget* pair_btn = gtk_button_new_with_label("6位PIN配对");
            g_signal_connect_data(
                pair_btn, "clicked",
                G_CALLBACK(on_pair_btn_clicked),
                new PeerActionCtx{app, id},
                free_peer_action_ctx,
                static_cast<GConnectFlags>(0)
            );
            gtk_box_pack_start(GTK_BOX(btns), pair_btn, FALSE, FALSE, 0);
        } else {
            GtkWidget* remote_btn = gtk_button_new_with_label("远程控制");
            gtk_widget_set_sensitive(remote_btn, connected ? TRUE : FALSE);
            g_signal_connect_data(
                remote_btn, "clicked",
                G_CALLBACK(on_remote_btn_clicked),
                new PeerActionCtx{app, id, name, os},
                free_peer_action_ctx,
                static_cast<GConnectFlags>(0)
            );
            GtkWidget* img_btn = gtk_button_new_with_label("发图");
            gtk_widget_set_sensitive(img_btn, connected ? TRUE : FALSE);
            g_signal_connect_data(
                img_btn, "clicked",
                G_CALLBACK(on_send_img_peer_clicked),
                new PeerActionCtx{app, id, name, os},
                free_peer_action_ctx,
                static_cast<GConnectFlags>(0)
            );
            GtkWidget* unpair_btn = gtk_button_new_with_label("取消配对");
            g_signal_connect_data(
                unpair_btn, "clicked",
                G_CALLBACK(on_unpair_btn_clicked),
                new PeerActionCtx{app, id, name, os},
                free_peer_action_ctx,
                static_cast<GConnectFlags>(0)
            );
            gtk_box_pack_start(GTK_BOX(btns), remote_btn, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(btns), img_btn, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(btns), unpair_btn, FALSE, FALSE, 0);
        }

        gtk_box_pack_end(GTK_BOX(row), btns, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(app->peers_box), frame, FALSE, FALSE, 4);
    }
    gtk_widget_show_all(app->peers_box);
}

gboolean process_ui_event(gpointer raw) {
    auto* ev = static_cast<UiEventData*>(raw);
    AppState* app = ev->app;
    if (!app || !app->window) {
        delete ev;
        return G_SOURCE_REMOVE;
    }

    auto fields = lanhub::json::parse_flat_object(ev->payload);
    switch (ev->type) {
        case LANHUB_EVENT_PEERS_CHANGED:
            rebuild_peers_ui(app, ev->payload);
            break;
        case LANHUB_EVENT_LOG:
            append_log(app, fields["level"], fields["message"]);
            break;
        case LANHUB_EVENT_PAIR_PIN_DISPLAY:
            show_pin_display_dialog(app, fields["peer_name"], fields["session_id"], fields["pin"]);
            break;
        case LANHUB_EVENT_PAIR_INPUT_REQUIRED:
            show_pin_input_dialog(app, fields["peer_name"], fields["session_id"]);
            break;
        case LANHUB_EVENT_PAIR_RESULT:
            close_pin_dialog(app);
            append_log(
                app,
                fields["success"] == "true" ? "INFO" : "WARN",
                fields["success"] == "true" ? ("Paired with " + fields["peer_name"]) : ("Pair failed: " + fields["error"])
            );
            break;
        case LANHUB_EVENT_CLIPBOARD_RECEIVED: {
            std::string kind = fields["kind"];
            std::string src = fields["source_device_name"];
            std::string text = fields["text"];
            std::string path = fields["file_path"];
            std::string line = "[" + src + "] (" + kind + "): " + (kind == "text" ? text : path);
            GtkWidget* lbl = gtk_label_new(line.c_str());
            gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
            gtk_label_set_line_wrap(GTK_LABEL(lbl), TRUE);
            gtk_box_pack_start(GTK_BOX(app->clip_box), lbl, FALSE, FALSE, 4);
            gtk_widget_show(lbl);

            if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app->auto_apply_check))) {
                GtkClipboard* cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
                if (kind == "text") {
                    app->last_local_clip = text;
                    gtk_clipboard_set_text(cb, text.c_str(), -1);
                } else if (kind == "image" && !path.empty()) {
                    GdkPixbuf* pb = gdk_pixbuf_new_from_file(path.c_str(), nullptr);
                    if (pb) {
                        gtk_clipboard_set_image(cb, pb);
                        g_object_unref(pb);
                    }
                }
            }
            break;
        }
        case LANHUB_EVENT_TRANSFER_PROGRESS: {
            if (fields["done"] == "true") {
                std::string dir = fields["direction"] == "send" ? "→" : "←";
                std::string line = fields["file_name"] + " " + dir + " " + fields["peer_name"] +
                                   " (" + (fields["ok"] == "true" ? "已完成: " + fields["saved_path"] : "失败: " + fields["error"]) + ")";
                GtkWidget* lbl = gtk_label_new(line.c_str());
                gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
                gtk_box_pack_start(GTK_BOX(app->transfers_box), lbl, FALSE, FALSE, 4);
                gtk_widget_show(lbl);
            }
            break;
        }
        case LANHUB_EVENT_NOTIFICATIONS_RECEIVED: {
            clear_container(app->notifs_box);
            std::string peer = fields["peer_name"];
            auto items = split_json_objects(fields["items_json"]);
            for (const auto& item_str : items) {
                auto it = lanhub::json::parse_flat_object(item_str);
                std::string line = "[" + peer + " · " + it["app"] + " · " + it["time"] + "] " + it["title"] + " - " + it["text"];
                GtkWidget* lbl = gtk_label_new(line.c_str());
                gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
                gtk_label_set_line_wrap(GTK_LABEL(lbl), TRUE);
                gtk_box_pack_start(GTK_BOX(app->notifs_box), lbl, FALSE, FALSE, 4);
            }
            gtk_widget_show_all(app->notifs_box);
            break;
        }
        case LANHUB_EVENT_REMOTE_SESSION: {
            std::string action = fields["action"];
            std::string pid = fields["peer_id"];
            std::string pname = fields["peer_name"].empty() ? "对端" : fields["peer_name"];
            int max_fps = 15, max_width = 1280;
            try { max_fps = std::stoi(fields["max_fps"]); } catch (...) {}
            try { max_width = std::stoi(fields["max_width"]); } catch (...) {}

            if (action == "start") {
                if (app->allow_remote_check && !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app->allow_remote_check))) {
                    append_log(app, "WARN", "Remote start ignored (disabled by toggle)");
                    break;
                }
                app->active_host_peer_id = pid;
                app->remote_toast.show("正在被 " + pname + " 远程控制");
                app->screen_host.start(app->handle, pid, max_fps, max_width);
            } else if (action == "stop") {
                if (app->active_host_peer_id == pid) {
                    app->screen_host.stop();
                    app->active_host_peer_id.clear();
                    app->remote_toast.hide();
                }
                if (app->viewer && app->viewer->peer_id == pid) {
                    app->viewer->close();
                }
            }
            break;
        }
        case LANHUB_EVENT_REMOTE_INPUT: {
            if (!app->active_host_peer_id.empty() &&
                (!app->allow_remote_check || gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app->allow_remote_check)))) {
                app->input_injector.handle_input_json(ev->payload);
            }
            break;
        }
        case LANHUB_EVENT_RELAY_STATUS:
            update_relay_btn_label(app, ev->payload);
            break;
        default:
            break;
    }

    delete ev;
    return G_SOURCE_REMOVE;
}

gboolean process_video_frame(gpointer raw) {
    auto* vf = static_cast<UiVideoFrame*>(raw);
    if (vf->app && vf->app->viewer && vf->app->viewer->peer_id == vf->peer_id) {
        vf->app->viewer->update_jpeg(vf->jpeg);
    }
    delete vf;
    return G_SOURCE_REMOVE;
}

void on_core_video(
    const char* peer_id,
    uint16_t,
    uint16_t,
    uint8_t codec,
    uint8_t,
    const uint8_t* data,
    size_t len,
    void* ud
) {
    if (codec != LANHUB_CODEC_JPEG || !data || len == 0) return;
    auto* vf = new UiVideoFrame();
    vf->app = static_cast<AppState*>(ud);
    vf->peer_id = peer_id ? peer_id : "";
    vf->jpeg.assign(data, data + len);
    g_idle_add(process_video_frame, vf);
}

void on_core_event(LanhubEventType type, const char* payload, void* ud) {
    auto* ev = new UiEventData{static_cast<AppState*>(ud), type, payload ? payload : "{}"};
    g_idle_add(process_ui_event, ev);
}

gboolean on_metrics_tick(gpointer ud) {
    auto* app = static_cast<AppState*>(ud);
    if (!app || !app->handle) return G_SOURCE_REMOVE;

    auto m = app->metrics.sample();
    LanhubLocalStatus st{};
    st.battery_pct = m.battery_pct;
    st.is_charging = m.is_charging ? 1 : 0;
    st.net_rx_bps = m.rx_bps;
    st.net_tx_bps = m.tx_bps;
    st.unread_notifications = -1;
    lanhub_update_local_status(app->handle, &st);

    std::string bat = m.battery_pct >= 0 ? (std::to_string(m.battery_pct) + "%" + (m.is_charging ? " ⚡" : "")) : "桌面电源";
    std::string bar = "FP: " + std::string(lanhub_get_fingerprint_short(app->handle)) +
                      "  |  电量: " + bat +
                      "  |  ↓" + format_bps(m.rx_bps) + " ↑" + format_bps(m.tx_bps);
    gtk_label_set_text(GTK_LABEL(app->status_label), bar.c_str());
    return G_SOURCE_CONTINUE;
}

} // namespace

int main(int argc, char** argv) {
    gtk_init(&argc, &argv);

    AppState app;
    char host_buf[128]{};
    ::gethostname(host_buf, sizeof(host_buf) - 1);
    std::string hostname = host_buf[0] ? host_buf : "Linux PC";

    const char* home = std::getenv("HOME");
    std::string data_dir = home ? (std::string(home) + "/.local/share/lanhub") : "/tmp/lanhub";

    LanhubConfig cfg{};
    cfg.device_id = nullptr;
    cfg.device_name = hostname.c_str();
    cfg.os_type = LANHUB_OS_LINUX;
    cfg.data_dir = data_dir.c_str();
    cfg.service_port = 53317;
    cfg.discovery_port = 53318;

    app.handle = lanhub_create(&cfg);
    lanhub_set_event_callback(app.handle, on_core_event, &app);
    lanhub_set_video_callback(app.handle, on_core_video, &app);

    app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(app.window), ("LanHub - " + hostname).c_str());
    gtk_window_set_default_size(GTK_WINDOW(app.window), 820, 560);

    for (const char* icon_candidate : {"/usr/share/icons/hicolor/256x256/apps/lanhub.png", "./lanhub.png", "assets/lanhub.png"}) {
        if (std::filesystem::exists(icon_candidate)) {
            gtk_window_set_icon_from_file(GTK_WINDOW(app.window), icon_candidate, nullptr);
            break;
        }
    }

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(root), 10);
    gtk_container_add(GTK_CONTAINER(app.window), root);

    GtkWidget* top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    app.status_label = gtk_label_new("正在启动...");
    gtk_label_set_xalign(GTK_LABEL(app.status_label), 0.0f);
    app.allow_remote_check = gtk_check_button_new_with_label("允许免确认远控");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.allow_remote_check), TRUE);
    app.relay_btn = gtk_button_new_with_label("中继服务器");
    g_signal_connect(app.relay_btn, "clicked", G_CALLBACK(on_relay_config_clicked), &app);
    update_relay_btn_label(&app, lanhub_get_relay_config_json(app.handle));
    GtkWidget* scan_btn = gtk_button_new_with_label("重新扫描");
    g_signal_connect(scan_btn, "clicked", G_CALLBACK(on_scan_clicked), &app);
    GtkWidget* send_img_btn = gtk_button_new_with_label("发送原图");
    g_signal_connect(send_img_btn, "clicked", G_CALLBACK(on_send_img_all_clicked), &app);
    gtk_box_pack_start(GTK_BOX(top), app.status_label, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(top), send_img_btn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(top), scan_btn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(top), app.relay_btn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(top), app.allow_remote_check, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root), top, FALSE, FALSE, 0);

    GtkWidget* tabs = gtk_notebook_new();
    gtk_box_pack_start(GTK_BOX(root), tabs, TRUE, TRUE, 0);

    GtkWidget* peers_scroll = gtk_scrolled_window_new(nullptr, nullptr);
    app.peers_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(app.peers_box), 8);
    gtk_container_add(GTK_CONTAINER(peers_scroll), app.peers_box);
    gtk_notebook_append_page(GTK_NOTEBOOK(tabs), peers_scroll, gtk_label_new("设备列表"));

    GtkWidget* notifs_scroll = gtk_scrolled_window_new(nullptr, nullptr);
    app.notifs_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(app.notifs_box), 8);
    gtk_container_add(GTK_CONTAINER(notifs_scroll), app.notifs_box);
    gtk_notebook_append_page(GTK_NOTEBOOK(tabs), notifs_scroll, gtk_label_new("消息通知"));

    GtkWidget* clip_tab = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(clip_tab), 8);
    GtkWidget* clip_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    app.auto_apply_check = gtk_check_button_new_with_label("收到后自动写入本机剪贴板");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.auto_apply_check), TRUE);
    GtkWidget* push_clip_btn = gtk_button_new_with_label("推送本机剪贴板");
    g_signal_connect(push_clip_btn, "clicked", G_CALLBACK(on_push_clip_clicked), &app);
    gtk_box_pack_start(GTK_BOX(clip_bar), app.auto_apply_check, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(clip_bar), push_clip_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(clip_tab), clip_bar, FALSE, FALSE, 0);
    GtkWidget* clip_scroll = gtk_scrolled_window_new(nullptr, nullptr);
    app.clip_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_add(GTK_CONTAINER(clip_scroll), app.clip_box);
    gtk_box_pack_start(GTK_BOX(clip_tab), clip_scroll, TRUE, TRUE, 0);
    gtk_notebook_append_page(GTK_NOTEBOOK(tabs), clip_tab, gtk_label_new("剪贴板"));

    GtkWidget* tx_scroll = gtk_scrolled_window_new(nullptr, nullptr);
    app.transfers_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(app.transfers_box), 8);
    gtk_container_add(GTK_CONTAINER(tx_scroll), app.transfers_box);
    gtk_notebook_append_page(GTK_NOTEBOOK(tabs), tx_scroll, gtk_label_new("图片互传"));

    GtkWidget* log_scroll = gtk_scrolled_window_new(nullptr, nullptr);
    GtkWidget* log_view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(log_view), FALSE);
    app.log_buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(log_view));
    gtk_container_add(GTK_CONTAINER(log_scroll), log_view);
    gtk_notebook_append_page(GTK_NOTEBOOK(tabs), log_scroll, gtk_label_new("调试日志"));

    g_signal_connect(app.window, "destroy", G_CALLBACK(gtk_main_quit), nullptr);

    lanhub_start(app.handle);
    g_timeout_add_seconds(2, on_metrics_tick, &app);
    on_metrics_tick(&app);

    gtk_widget_show_all(app.window);
    gtk_main();

    app.screen_host.stop();
    app.remote_toast.hide();
    if (app.viewer) {
        app.viewer->close();
    }
    lanhub_set_video_callback(app.handle, nullptr, nullptr);
    lanhub_set_event_callback(app.handle, nullptr, nullptr);
    lanhub_stop(app.handle);
    lanhub_destroy(app.handle);
    app.handle = nullptr;
    return 0;
}
