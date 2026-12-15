#pragma once

#include "json_util.hpp"
#include "lanhub/lanhub.h"

#include <gtk/gtk.h>
#include <gdk/gdkkeysyms.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace lanhub_linux {

struct RemoteToast {
    GtkWidget* popup = nullptr;

    void show(const std::string& message) {
        hide();
        popup = gtk_window_new(GTK_WINDOW_POPUP);
        gtk_window_set_keep_above(GTK_WINDOW(popup), TRUE);
        gtk_window_set_accept_focus(GTK_WINDOW(popup), FALSE);
        gtk_window_set_decorated(GTK_WINDOW(popup), FALSE);

        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_container_set_border_width(GTK_CONTAINER(box), 10);
        std::string txt = "🔴 " + message;
        GtkWidget* lbl = gtk_label_new(txt.c_str());
        gtk_box_pack_start(GTK_BOX(box), lbl, FALSE, FALSE, 4);
        gtk_container_add(GTK_CONTAINER(popup), box);

        GdkDisplay* display = gdk_display_get_default();
        if (display) {
            GdkMonitor* mon = gdk_display_get_primary_monitor(display);
            if (!mon) mon = gdk_display_get_monitor(display, 0);
            if (mon) {
                GdkRectangle geom{};
                gdk_monitor_get_geometry(mon, &geom);
                gtk_window_move(GTK_WINDOW(popup), geom.x + (geom.width - 320) / 2, geom.y + 18);
            }
        }
        gtk_widget_show_all(popup);
    }

    void hide() {
        if (popup) {
            gtk_widget_destroy(popup);
            popup = nullptr;
        }
    }
};

class X11InputInjector {
public:
    ~X11InputInjector() {
        if (dpy_) {
            XCloseDisplay(dpy_);
            dpy_ = nullptr;
        }
    }

    void handle_input_json(const std::string& json) {
        ensure_display();
        if (!dpy_) return;

        auto f = lanhub::json::parse_flat_object(json);
        std::string kind = f["kind"];
        int screen_num = DefaultScreen(dpy_);
        int scr_w = std::max(1, DisplayWidth(dpy_, screen_num));
        int scr_h = std::max(1, DisplayHeight(dpy_, screen_num));

        if (kind == "pointer") {
            std::string action = f["action"];
            double nx = 0.5, ny = 0.5;
            try { nx = std::clamp(std::stod(f["nx"]), 0.0, 1.0); } catch (...) {}
            try { ny = std::clamp(std::stod(f["ny"]), 0.0, 1.0); } catch (...) {}
            int x = static_cast<int>(std::lround(nx * (scr_w - 1)));
            int y = static_cast<int>(std::lround(ny * (scr_h - 1)));

            if (action == "down") {
                XTestFakeMotionEvent(dpy_, -1, x, y, CurrentTime);
                XTestFakeButtonEvent(dpy_, 1, True, CurrentTime);
            } else if (action == "move") {
                XTestFakeMotionEvent(dpy_, -1, x, y, CurrentTime);
            } else if (action == "up") {
                XTestFakeMotionEvent(dpy_, -1, x, y, CurrentTime);
                XTestFakeButtonEvent(dpy_, 1, False, CurrentTime);
            } else if (action == "click") {
                XTestFakeMotionEvent(dpy_, -1, x, y, CurrentTime);
                XTestFakeButtonEvent(dpy_, 1, True, CurrentTime);
                XTestFakeButtonEvent(dpy_, 1, False, CurrentTime);
            } else if (action == "right_click") {
                XTestFakeMotionEvent(dpy_, -1, x, y, CurrentTime);
                XTestFakeButtonEvent(dpy_, 3, True, CurrentTime);
                XTestFakeButtonEvent(dpy_, 3, False, CurrentTime);
            } else if (action == "scroll") {
                double dy = 0.0;
                try { dy = std::stod(f["dy"]); } catch (...) {}
                XTestFakeMotionEvent(dpy_, -1, x, y, CurrentTime);
                unsigned int btn = dy >= 0.0 ? 4 : 5;
                int steps = std::clamp(static_cast<int>(std::abs(dy) / 30.0) + 1, 1, 5);
                for (int i = 0; i < steps; ++i) {
                    XTestFakeButtonEvent(dpy_, btn, True, CurrentTime);
                    XTestFakeButtonEvent(dpy_, btn, False, CurrentTime);
                }
            }
            XFlush(dpy_);
        } else if (kind == "key") {
            std::string action = f["action"];
            if (action == "text") {
                inject_utf8_text(f["text"]);
            } else {
                inject_named_key(f["key"]);
            }
            XFlush(dpy_);
        }
    }

private:
    void ensure_display() {
        if (!dpy_) {
            dpy_ = XOpenDisplay(nullptr);
        }
    }

    void tap_keysym(KeySym sym, bool ctrl = false, bool shift = false) {
        KeyCode kc = XKeysymToKeycode(dpy_, sym);
        if (kc == 0) return;
        KeyCode ctrl_kc = ctrl ? XKeysymToKeycode(dpy_, XK_Control_L) : 0;
        KeyCode shift_kc = shift ? XKeysymToKeycode(dpy_, XK_Shift_L) : 0;
        if (ctrl_kc) XTestFakeKeyEvent(dpy_, ctrl_kc, True, CurrentTime);
        if (shift_kc) XTestFakeKeyEvent(dpy_, shift_kc, True, CurrentTime);
        XTestFakeKeyEvent(dpy_, kc, True, CurrentTime);
        XTestFakeKeyEvent(dpy_, kc, False, CurrentTime);
        if (shift_kc) XTestFakeKeyEvent(dpy_, shift_kc, False, CurrentTime);
        if (ctrl_kc) XTestFakeKeyEvent(dpy_, ctrl_kc, False, CurrentTime);
    }

    void inject_named_key(const std::string& key) {
        if (key == "enter") tap_keysym(XK_Return);
        else if (key == "backspace") tap_keysym(XK_BackSpace);
        else if (key == "escape") tap_keysym(XK_Escape);
        else if (key == "tab") tap_keysym(XK_Tab);
        else if (key == "space") tap_keysym(XK_space);
        else if (key == "left") tap_keysym(XK_Left);
        else if (key == "right") tap_keysym(XK_Right);
        else if (key == "up") tap_keysym(XK_Up);
        else if (key == "down") tap_keysym(XK_Down);
        else if (key == "copy") tap_keysym(XK_c, true);
        else if (key == "paste") tap_keysym(XK_v, true);
        else if (key == "select_all") tap_keysym(XK_a, true);
        else if (key == "undo") tap_keysym(XK_z, true);
    }

    void inject_utf8_text(const std::string& text) {
        if (text.empty()) return;
        // Write UTF-8 text (supports Chinese & ASCII) into X11 clipboard and trigger Ctrl+V
        GtkClipboard* cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
        gtk_clipboard_set_text(cb, text.c_str(), -1);
        gtk_clipboard_store(cb);
        tap_keysym(XK_v, true);
    }

    Display* dpy_ = nullptr;
};

class X11ScreenHost {
public:
    ~X11ScreenHost() { stop(); }

    void start(LanhubHandle* handle, const std::string& peer_id, int max_fps, int max_width) {
        stop();
        running_.store(true);
        int fps = std::clamp(max_fps, 6, 15);
        int interval_ms = std::max(60, 1000 / fps);
        int cap_max_w = std::clamp(max_width, 640, 1280);

        thread_ = std::thread([this, handle, peer_id, interval_ms, cap_max_w]() {
            Display* dpy = XOpenDisplay(nullptr);
            if (!dpy) {
                running_.store(false);
                return;
            }
            int scr = DefaultScreen(dpy);
            Window root = RootWindow(dpy, scr);

            while (running_.load()) {
                auto t0 = std::chrono::steady_clock::now();
                int w = DisplayWidth(dpy, scr);
                int h = DisplayHeight(dpy, scr);
                XImage* img = (w > 0 && h > 0) ? XGetImage(dpy, root, 0, 0, static_cast<unsigned int>(w), static_cast<unsigned int>(h), AllPlanes, ZPixmap) : nullptr;
                if (img) {
                    std::vector<guchar> rgb(static_cast<size_t>(w) * static_cast<size_t>(h) * 3);
                    for (int y = 0; y < h; ++y) {
                        for (int x = 0; x < w; ++x) {
                            unsigned long px = XGetPixel(img, x, y);
                            size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 3;
                            rgb[idx] = static_cast<guchar>((px & img->red_mask) >> 16);
                            rgb[idx + 1] = static_cast<guchar>((px & img->green_mask) >> 8);
                            rgb[idx + 2] = static_cast<guchar>(px & img->blue_mask);
                        }
                    }
                    XDestroyImage(img);

                    GdkPixbuf* full_pb = gdk_pixbuf_new_from_data(
                        rgb.data(), GDK_COLORSPACE_RGB, FALSE, 8, w, h, w * 3, nullptr, nullptr
                    );
                    if (full_pb) {
                        int dst_w = w;
                        int dst_h = h;
                        GdkPixbuf* send_pb = full_pb;
                        if (w > cap_max_w) {
                            dst_w = cap_max_w & ~1;
                            dst_h = std::max(240, static_cast<int>(static_cast<double>(h) * dst_w / w)) & ~1;
                            send_pb = gdk_pixbuf_scale_simple(full_pb, dst_w, dst_h, GDK_INTERP_BILINEAR);
                        }
                        if (send_pb) {
                            gchar* jpg_buf = nullptr;
                            gsize jpg_len = 0;
                            if (gdk_pixbuf_save_to_buffer(send_pb, &jpg_buf, &jpg_len, "jpeg", nullptr, "quality", "68", nullptr)) {
                                if (jpg_buf && jpg_len > 0 && running_.load()) {
                                    lanhub_remote_send_video_frame(
                                        handle,
                                        peer_id.c_str(),
                                        static_cast<uint16_t>(dst_w),
                                        static_cast<uint16_t>(dst_h),
                                        static_cast<uint8_t>(LANHUB_CODEC_JPEG),
                                        1,
                                        reinterpret_cast<const uint8_t*>(jpg_buf),
                                        static_cast<size_t>(jpg_len)
                                    );
                                }
                                g_free(jpg_buf);
                            }
                            if (send_pb != full_pb) g_object_unref(send_pb);
                        }
                        g_object_unref(full_pb);
                    }
                }

                auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - t0
                ).count();
                if (elapsed < interval_ms) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms - elapsed));
                }
            }
            XCloseDisplay(dpy);
        });
    }

    void stop() {
        running_.store(false);
        if (thread_.joinable()) {
            thread_.join();
        }
    }

private:
    std::atomic<bool> running_{false};
    std::thread thread_;
};

struct RemoteViewerWindow {
    LanhubHandle* handle = nullptr;
    std::string peer_id;
    std::string peer_name;
    std::string peer_os;
    GtkWidget* window = nullptr;
    GtkWidget* canvas = nullptr;
    GtkWidget* text_entry = nullptr;
    GdkPixbuf* current_frame = nullptr;
    double draw_x = 0.0, draw_y = 0.0, draw_w = 1.0, draw_h = 1.0;
    bool pointer_down = false;
    std::function<void()> on_closed;

    void send_input_json(const std::string& json) {
        if (handle && !peer_id.empty()) {
            lanhub_remote_send_input(handle, peer_id.c_str(), json.c_str());
        }
    }

    void send_pointer(const std::string& action, double nx, double ny, double dx = 0.0, double dy = 0.0) {
        char buf[256]{};
        std::snprintf(
            buf, sizeof(buf),
            "{\"kind\":\"pointer\",\"action\":\"%s\",\"nx\":%.5f,\"ny\":%.5f,\"dx\":%.2f,\"dy\":%.2f}",
            action.c_str(), nx, ny, dx, dy
        );
        send_input_json(buf);
    }

    void send_key(const std::string& key) {
        send_input_json("{\"kind\":\"key\",\"action\":\"press\",\"key\":" + lanhub::json::quote(key) + "}");
    }

    void send_text(const std::string& text) {
        if (text.empty()) return;
        send_input_json("{\"kind\":\"key\",\"action\":\"text\",\"text\":" + lanhub::json::quote(text) + "}");
    }

    void send_system(const std::string& act) {
        send_input_json("{\"kind\":\"system\",\"action\":" + lanhub::json::quote(act) + "}");
    }

    void update_jpeg(const std::vector<uint8_t>& jpeg) {
        GdkPixbufLoader* loader = gdk_pixbuf_loader_new_with_type("jpeg", nullptr);
        if (!loader) return;
        if (gdk_pixbuf_loader_write(loader, jpeg.data(), jpeg.size(), nullptr)) {
            gdk_pixbuf_loader_close(loader, nullptr);
            GdkPixbuf* pb = gdk_pixbuf_loader_get_pixbuf(loader);
            if (pb) {
                g_object_ref(pb);
                if (current_frame) g_object_unref(current_frame);
                current_frame = pb;
                if (canvas) gtk_widget_queue_draw(canvas);
            }
        } else {
            gdk_pixbuf_loader_close(loader, nullptr);
        }
        g_object_unref(loader);
    }

    bool map_point(double x, double y, bool clamp_outside, double& nx, double& ny) const {
        if (draw_w <= 1.0 || draw_h <= 1.0) return false;
        if (!clamp_outside && (x < draw_x || y < draw_y || x > draw_x + draw_w || y > draw_y + draw_h)) {
            return false;
        }
        nx = std::clamp((x - draw_x) / draw_w, 0.0, 1.0);
        ny = std::clamp((y - draw_y) / draw_h, 0.0, 1.0);
        return true;
    }

    static gboolean on_draw_cb(GtkWidget* widget, cairo_t* cr, gpointer ud) {
        auto* self = static_cast<RemoteViewerWindow*>(ud);
        int alloc_w = gtk_widget_get_allocated_width(widget);
        int alloc_h = gtk_widget_get_allocated_height(widget);
        cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
        cairo_paint(cr);
        if (!self->current_frame) return FALSE;

        int iw = gdk_pixbuf_get_width(self->current_frame);
        int ih = gdk_pixbuf_get_height(self->current_frame);
        if (iw <= 0 || ih <= 0) return FALSE;

        double scale = std::min(static_cast<double>(alloc_w) / iw, static_cast<double>(alloc_h) / ih);
        self->draw_w = iw * scale;
        self->draw_h = ih * scale;
        self->draw_x = (alloc_w - self->draw_w) / 2.0;
        self->draw_y = (alloc_h - self->draw_h) / 2.0;

        cairo_save(cr);
        cairo_translate(cr, self->draw_x, self->draw_y);
        cairo_scale(cr, scale, scale);
        gdk_cairo_set_source_pixbuf(cr, self->current_frame, 0, 0);
        cairo_paint(cr);
        cairo_restore(cr);
        return FALSE;
    }

    static gboolean on_btn_press_cb(GtkWidget* w, GdkEventButton* ev, gpointer ud) {
        auto* self = static_cast<RemoteViewerWindow*>(ud);
        gtk_widget_grab_focus(w);
        double nx = 0.5, ny = 0.5;
        if (!self->map_point(ev->x, ev->y, false, nx, ny)) return FALSE;
        if (ev->button == 1) {
            self->pointer_down = true;
            self->send_pointer("down", nx, ny);
        } else if (ev->button == 3) {
            self->send_pointer("right_click", nx, ny);
        }
        return TRUE;
    }

    static gboolean on_motion_cb(GtkWidget*, GdkEventMotion* ev, gpointer ud) {
        auto* self = static_cast<RemoteViewerWindow*>(ud);
        if (!self->pointer_down) return FALSE;
        double nx = 0.5, ny = 0.5;
        if (self->map_point(ev->x, ev->y, true, nx, ny)) {
            self->send_pointer("move", nx, ny);
        }
        return TRUE;
    }

    static gboolean on_btn_release_cb(GtkWidget*, GdkEventButton* ev, gpointer ud) {
        auto* self = static_cast<RemoteViewerWindow*>(ud);
        if (ev->button != 1 || !self->pointer_down) return FALSE;
        self->pointer_down = false;
        double nx = 0.5, ny = 0.5;
        if (self->map_point(ev->x, ev->y, true, nx, ny)) {
            self->send_pointer("up", nx, ny);
        }
        return TRUE;
    }

    static gboolean on_scroll_cb(GtkWidget*, GdkEventScroll* ev, gpointer ud) {
        auto* self = static_cast<RemoteViewerWindow*>(ud);
        double nx = 0.5, ny = 0.5;
        if (!self->map_point(ev->x, ev->y, false, nx, ny)) return FALSE;
        double dy = (ev->direction == GDK_SCROLL_UP) ? 120.0 : ((ev->direction == GDK_SCROLL_DOWN) ? -120.0 : (-ev->delta_y * 40.0));
        self->send_pointer("scroll", nx, ny, 0.0, dy);
        return TRUE;
    }

    static gboolean on_key_press_cb(GtkWidget*, GdkEventKey* ev, gpointer ud) {
        auto* self = static_cast<RemoteViewerWindow*>(ud);
        bool is_android = (self->peer_os == "android" || self->peer_os == "ANDROID");
        if (is_android) {
            if (ev->keyval == GDK_KEY_Down) { self->send_system("swipe_up"); return TRUE; }
            if (ev->keyval == GDK_KEY_Up) { self->send_system("swipe_down"); return TRUE; }
            if (ev->keyval == GDK_KEY_Left) { self->send_system("swipe_right"); return TRUE; }
            if (ev->keyval == GDK_KEY_Right) { self->send_system("swipe_left"); return TRUE; }
        }
        switch (ev->keyval) {
            case GDK_KEY_Return: self->send_key("enter"); return TRUE;
            case GDK_KEY_BackSpace: self->send_key("backspace"); return TRUE;
            case GDK_KEY_Escape: self->send_key("escape"); return TRUE;
            case GDK_KEY_Tab: self->send_key("tab"); return TRUE;
            case GDK_KEY_Left: self->send_key("left"); return TRUE;
            case GDK_KEY_Right: self->send_key("right"); return TRUE;
            case GDK_KEY_Up: self->send_key("up"); return TRUE;
            case GDK_KEY_Down: self->send_key("down"); return TRUE;
            default: break;
        }
        return FALSE;
    }

    static void on_send_text_cb(GtkWidget*, gpointer ud) {
        auto* self = static_cast<RemoteViewerWindow*>(ud);
        const char* txt = gtk_entry_get_text(GTK_ENTRY(self->text_entry));
        if (txt && txt[0] != '\0') {
            self->send_text(txt);
            gtk_entry_set_text(GTK_ENTRY(self->text_entry), "");
        }
    }

    static void on_swipe_up_cb(GtkButton*, gpointer ud) { static_cast<RemoteViewerWindow*>(ud)->send_system("swipe_up"); }
    static void on_swipe_down_cb(GtkButton*, gpointer ud) { static_cast<RemoteViewerWindow*>(ud)->send_system("swipe_down"); }
    static void on_back_cb(GtkButton*, gpointer ud) { static_cast<RemoteViewerWindow*>(ud)->send_system("back"); }
    static void on_home_cb(GtkButton*, gpointer ud) { static_cast<RemoteViewerWindow*>(ud)->send_system("home"); }
    static void on_recents_cb(GtkButton*, gpointer ud) { static_cast<RemoteViewerWindow*>(ud)->send_system("recents"); }
    static void on_esc_cb(GtkButton*, gpointer ud) { static_cast<RemoteViewerWindow*>(ud)->send_key("escape"); }
    static void on_copy_cb(GtkButton*, gpointer ud) { static_cast<RemoteViewerWindow*>(ud)->send_key("copy"); }
    static void on_paste_cb(GtkButton*, gpointer ud) { static_cast<RemoteViewerWindow*>(ud)->send_key("paste"); }
    static void on_enter_cb(GtkButton*, gpointer ud) { static_cast<RemoteViewerWindow*>(ud)->send_key("enter"); }
    static void on_backspace_cb(GtkButton*, gpointer ud) { static_cast<RemoteViewerWindow*>(ud)->send_key("backspace"); }
    static void on_close_btn_cb(GtkButton*, gpointer ud) {
        auto* self = static_cast<RemoteViewerWindow*>(ud);
        if (self->window) gtk_widget_destroy(self->window);
    }

    static void on_destroy_cb(GtkWidget*, gpointer ud) {
        auto* self = static_cast<RemoteViewerWindow*>(ud);
        self->window = nullptr;
        self->canvas = nullptr;
        if (self->current_frame) {
            g_object_unref(self->current_frame);
            self->current_frame = nullptr;
        }
        if (self->handle && !self->peer_id.empty()) {
            lanhub_remote_request_stop(self->handle, self->peer_id.c_str());
        }
        if (self->on_closed) self->on_closed();
    }

    void open(GtkWindow* parent) {
        window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
        gtk_window_set_title(GTK_WINDOW(window), ("远程控制 - " + peer_name).c_str());
        gtk_window_set_default_size(GTK_WINDOW(window), 920, 620);
        if (parent) gtk_window_set_transient_for(GTK_WINDOW(window), parent);

        GtkWidget* vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_container_add(GTK_CONTAINER(window), vbox);

        GtkWidget* top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_container_set_border_width(GTK_CONTAINER(top), 6);
        GtkWidget* lbl = gtk_label_new(("🟢 正在远控：" + peer_name + " (" + peer_os + ")").c_str());
        gtk_box_pack_start(GTK_BOX(top), lbl, FALSE, FALSE, 4);

        GtkWidget* close_btn = gtk_button_new_with_label("断开控制");
        g_signal_connect(close_btn, "clicked", G_CALLBACK(on_close_btn_cb), this);
        gtk_box_pack_end(GTK_BOX(top), close_btn, FALSE, FALSE, 0);

        if (peer_os == "android" || peer_os == "ANDROID") {
            GtkWidget* b1 = gtk_button_new_with_label("↓下滑");
            GtkWidget* b2 = gtk_button_new_with_label("↑上滑");
            GtkWidget* b3 = gtk_button_new_with_label("返回");
            GtkWidget* b4 = gtk_button_new_with_label("Home");
            GtkWidget* b5 = gtk_button_new_with_label("多任务");
            g_signal_connect(b1, "clicked", G_CALLBACK(on_swipe_up_cb), this);
            g_signal_connect(b2, "clicked", G_CALLBACK(on_swipe_down_cb), this);
            g_signal_connect(b3, "clicked", G_CALLBACK(on_back_cb), this);
            g_signal_connect(b4, "clicked", G_CALLBACK(on_home_cb), this);
            g_signal_connect(b5, "clicked", G_CALLBACK(on_recents_cb), this);
            gtk_box_pack_end(GTK_BOX(top), b5, FALSE, FALSE, 0);
            gtk_box_pack_end(GTK_BOX(top), b4, FALSE, FALSE, 0);
            gtk_box_pack_end(GTK_BOX(top), b3, FALSE, FALSE, 0);
            gtk_box_pack_end(GTK_BOX(top), b2, FALSE, FALSE, 0);
            gtk_box_pack_end(GTK_BOX(top), b1, FALSE, FALSE, 0);
        } else {
            GtkWidget* b1 = gtk_button_new_with_label("Esc");
            GtkWidget* b2 = gtk_button_new_with_label("复制");
            GtkWidget* b3 = gtk_button_new_with_label("粘贴");
            g_signal_connect(b1, "clicked", G_CALLBACK(on_esc_cb), this);
            g_signal_connect(b2, "clicked", G_CALLBACK(on_copy_cb), this);
            g_signal_connect(b3, "clicked", G_CALLBACK(on_paste_cb), this);
            gtk_box_pack_end(GTK_BOX(top), b3, FALSE, FALSE, 0);
            gtk_box_pack_end(GTK_BOX(top), b2, FALSE, FALSE, 0);
            gtk_box_pack_end(GTK_BOX(top), b1, FALSE, FALSE, 0);
        }
        gtk_box_pack_start(GTK_BOX(vbox), top, FALSE, FALSE, 0);

        canvas = gtk_drawing_area_new();
        gtk_widget_set_can_focus(canvas, TRUE);
        gtk_widget_add_events(
            canvas,
            GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK | GDK_KEY_PRESS_MASK
        );
        g_signal_connect(canvas, "draw", G_CALLBACK(on_draw_cb), this);
        g_signal_connect(canvas, "button-press-event", G_CALLBACK(on_btn_press_cb), this);
        g_signal_connect(canvas, "motion-notify-event", G_CALLBACK(on_motion_cb), this);
        g_signal_connect(canvas, "button-release-event", G_CALLBACK(on_btn_release_cb), this);
        g_signal_connect(canvas, "scroll-event", G_CALLBACK(on_scroll_cb), this);
        g_signal_connect(canvas, "key-press-event", G_CALLBACK(on_key_press_cb), this);
        gtk_box_pack_start(GTK_BOX(vbox), canvas, TRUE, TRUE, 0);

        GtkWidget* bot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_container_set_border_width(GTK_CONTAINER(bot), 6);
        text_entry = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(text_entry), "输入中英文文本后回车发送到远端...");
        g_signal_connect(text_entry, "activate", G_CALLBACK(on_send_text_cb), this);
        GtkWidget* send_btn = gtk_button_new_with_label("发送文本");
        GtkWidget* enter_btn = gtk_button_new_with_label("回车");
        GtkWidget* bs_btn = gtk_button_new_with_label("退格");
        g_signal_connect(send_btn, "clicked", G_CALLBACK(on_send_text_cb), this);
        g_signal_connect(enter_btn, "clicked", G_CALLBACK(on_enter_cb), this);
        g_signal_connect(bs_btn, "clicked", G_CALLBACK(on_backspace_cb), this);
        gtk_box_pack_start(GTK_BOX(bot), text_entry, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(bot), send_btn, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(bot), enter_btn, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(bot), bs_btn, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(vbox), bot, FALSE, FALSE, 0);

        g_signal_connect(window, "destroy", G_CALLBACK(on_destroy_cb), this);
        gtk_widget_show_all(window);

        lanhub_remote_request_start_codec(handle, peer_id.c_str(), 15, 1280, 3000, static_cast<uint8_t>(LANHUB_CODEC_JPEG));
    }

    void close() {
        if (window) {
            gtk_widget_destroy(window);
            window = nullptr;
        }
    }
};

} // namespace lanhub_linux
