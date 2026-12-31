// vinylclean desktop — native application window on Linux (WebKitGTK).
//
// The control page is shown in a window of its own, without a browser. The
// WebKitGTK and GTK 3 libraries of the system are loaded at run time
// (dlopen): nothing is needed to build, and the program still starts on a
// system without them (it then falls back to a browser in "app" mode, see
// openWindow in platform.h).
//
// GTK runs in a thread of its own (the only thread that touches GTK); the
// rest of the program only reads closed() and calls close(). That thread never
// ends: WebKit locks up when the thread of its main loop exits. Once the window
// is closed it just sleeps until the program quits.
#pragma once
#ifndef _WIN32

#include <dlfcn.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <clocale>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>

namespace vcd {

class GtkWindow {
public:
    GtkWindow() = default;
    GtkWindow(const GtkWindow&) = delete;
    GtkWindow& operator=(const GtkWindow&) = delete;
    ~GtkWindow() { close(); }

    // Opens the window on url. Returns false (and leaves nothing running) if
    // WebKitGTK is missing or there is no graphical display.
    bool open(const std::string& url, const std::string& title, const std::string& iconPath, int width = 1000, int height = 900) {
        if (th_.joinable()) return false;
        if (std::getenv("DISPLAY") == nullptr && std::getenv("WAYLAND_DISPLAY") == nullptr) return false;
        if (!load()) return false;
        url_ = url; title_ = title; icon_ = iconPath; w_ = width; h_ = height;
        state_ = 0;
        th_ = std::thread([this] { run(); });
        std::unique_lock<std::mutex> lk(m_);
        // The first start of WebKit can take a few seconds (shader caches…).
        cv_.wait_for(lk, std::chrono::seconds(20), [this] { return state_ != 0; });
        if (state_ != 1) {
            lk.unlock();
            th_.detach();   // failed or stuck: it ends (or sleeps) on its own
            return false;
        }
        open_ = true;
        return true;
    }
    bool isOpen() const { return open_; }
    // True once the user closed the window.
    bool closed() const { return closed_.load(); }
    // Closes the window (from any thread) and waits for the GTK thread.
    void close() {
        if (!th_.joinable()) return;
        if (!closed_.load()) f_.g_idle_add(&GtkWindow::quitIdle, this);
        std::unique_lock<std::mutex> lk(m_);
        cv_.wait_for(lk, std::chrono::seconds(5), [this] { return closed_.load(); });
        lk.unlock();
        th_.detach();
    }

private:
    using GCallback = void (*)();
    struct Fns {
        void (*gtk_disable_setlocale)() = nullptr;
        int (*gtk_init_check)(int*, char***) = nullptr;
        void* (*gtk_window_new)(int) = nullptr;
        void (*gtk_window_set_title)(void*, const char*) = nullptr;
        void (*gtk_window_set_default_size)(void*, int, int) = nullptr;
        int (*gtk_window_set_icon_from_file)(void*, const char*, void**) = nullptr;
        void (*gtk_container_add)(void*, void*) = nullptr;
        void (*gtk_widget_show_all)(void*) = nullptr;
        void (*gtk_widget_destroy)(void*) = nullptr;
        void (*gtk_main)() = nullptr;
        void (*gtk_main_quit)() = nullptr;
        void* (*gtk_settings_get_default)() = nullptr;
        void (*g_object_set)(void*, const char*, ...) = nullptr;
        void* (*gtk_file_chooser_dialog_new)(const char*, void*, int, const char*, ...) = nullptr;
        void (*gtk_file_chooser_set_do_overwrite_confirmation)(void*, int) = nullptr;
        void (*gtk_file_chooser_set_current_name)(void*, const char*) = nullptr;
        int (*gtk_file_chooser_set_current_folder)(void*, const char*) = nullptr;
        char* (*gtk_file_chooser_get_uri)(void*) = nullptr;
        int (*gtk_dialog_run)(void*) = nullptr;
        unsigned long (*g_signal_connect_data)(void*, const char*, GCallback, void*, void*, int) = nullptr;
        unsigned (*g_idle_add)(int (*)(void*), void*) = nullptr;
        void (*g_free)(void*) = nullptr;
        void (*g_set_prgname)(const char*) = nullptr;
        void (*g_set_application_name)(const char*) = nullptr;
        void* (*webkit_web_view_new)() = nullptr;
        void (*webkit_web_view_load_uri)(void*, const char*) = nullptr;
        void* (*webkit_web_view_get_settings)(void*) = nullptr;
        void (*webkit_settings_set_user_agent_with_application_details)(void*, const char*, const char*) = nullptr;
        void* (*webkit_web_context_get_default)() = nullptr;
        void (*webkit_web_context_set_preferred_languages)(void*, const char* const*) = nullptr;
        void (*webkit_download_set_destination)(void*, const char*) = nullptr;
        void (*webkit_download_cancel)(void*) = nullptr;
    };
    Fns f_;
    std::thread th_;
    std::mutex m_;
    std::condition_variable cv_;
    int state_ = 0;                       // 0 starting, 1 open, 2 failed
    bool open_ = false;
    std::atomic<bool> closed_{false};
    void* win_ = nullptr;
    std::string url_, title_, icon_;
    int w_ = 1000, h_ = 900;

    template <class T> static bool sym(void* lib, const char* name, T& out) {
        out = reinterpret_cast<T>(dlsym(lib, name));
        return out != nullptr;
    }
    bool load() {
        // WebKitGTK 4.1 (libsoup 3) first, then 4.0. Both use GTK 3.
        void* wk = dlopen("libwebkit2gtk-4.1.so.0", RTLD_NOW | RTLD_GLOBAL);
        if (!wk) wk = dlopen("libwebkit2gtk-4.0.so.37", RTLD_NOW | RTLD_GLOBAL);
        if (!wk) return false;
        void* gtk = dlopen("libgtk-3.so.0", RTLD_NOW | RTLD_GLOBAL);
        void* gob = dlopen("libgobject-2.0.so.0", RTLD_NOW | RTLD_GLOBAL);
        void* gl  = dlopen("libglib-2.0.so.0", RTLD_NOW | RTLD_GLOBAL);
        if (!gtk || !gob || !gl) return false;
        bool ok = true;
        ok &= sym(gtk, "gtk_disable_setlocale", f_.gtk_disable_setlocale);
        ok &= sym(gtk, "gtk_init_check", f_.gtk_init_check);
        ok &= sym(gtk, "gtk_window_new", f_.gtk_window_new);
        ok &= sym(gtk, "gtk_window_set_title", f_.gtk_window_set_title);
        ok &= sym(gtk, "gtk_window_set_default_size", f_.gtk_window_set_default_size);
        ok &= sym(gtk, "gtk_window_set_icon_from_file", f_.gtk_window_set_icon_from_file);
        ok &= sym(gtk, "gtk_container_add", f_.gtk_container_add);
        ok &= sym(gtk, "gtk_widget_show_all", f_.gtk_widget_show_all);
        ok &= sym(gtk, "gtk_widget_destroy", f_.gtk_widget_destroy);
        ok &= sym(gtk, "gtk_main", f_.gtk_main);
        ok &= sym(gtk, "gtk_main_quit", f_.gtk_main_quit);
        ok &= sym(gtk, "gtk_settings_get_default", f_.gtk_settings_get_default);
        ok &= sym(gob, "g_object_set", f_.g_object_set);
        ok &= sym(gtk, "gtk_file_chooser_dialog_new", f_.gtk_file_chooser_dialog_new);
        ok &= sym(gtk, "gtk_file_chooser_set_do_overwrite_confirmation", f_.gtk_file_chooser_set_do_overwrite_confirmation);
        ok &= sym(gtk, "gtk_file_chooser_set_current_name", f_.gtk_file_chooser_set_current_name);
        ok &= sym(gtk, "gtk_file_chooser_set_current_folder", f_.gtk_file_chooser_set_current_folder);
        ok &= sym(gtk, "gtk_file_chooser_get_uri", f_.gtk_file_chooser_get_uri);
        ok &= sym(gtk, "gtk_dialog_run", f_.gtk_dialog_run);
        ok &= sym(gob, "g_signal_connect_data", f_.g_signal_connect_data);
        ok &= sym(gl, "g_idle_add", f_.g_idle_add);
        ok &= sym(gl, "g_free", f_.g_free);
        ok &= sym(gl, "g_set_prgname", f_.g_set_prgname);
        ok &= sym(gl, "g_set_application_name", f_.g_set_application_name);
        ok &= sym(wk, "webkit_web_view_new", f_.webkit_web_view_new);
        ok &= sym(wk, "webkit_web_view_load_uri", f_.webkit_web_view_load_uri);
        ok &= sym(wk, "webkit_web_view_get_settings", f_.webkit_web_view_get_settings);
        ok &= sym(wk, "webkit_settings_set_user_agent_with_application_details", f_.webkit_settings_set_user_agent_with_application_details);
        ok &= sym(wk, "webkit_web_context_get_default", f_.webkit_web_context_get_default);
        ok &= sym(wk, "webkit_web_context_set_preferred_languages", f_.webkit_web_context_set_preferred_languages);
        ok &= sym(wk, "webkit_download_set_destination", f_.webkit_download_set_destination);
        ok &= sym(wk, "webkit_download_cancel", f_.webkit_download_cancel);
        if (!ok) f_ = Fns{};
        return ok;
    }
    void connect(void* obj, const char* sig, GCallback cb) { f_.g_signal_connect_data(obj, sig, cb, this, nullptr, 0); }
    void setState(int s) { { std::lock_guard<std::mutex> lk(m_); state_ = s; } cv_.notify_all(); }

    void run() {
        f_.g_set_prgname("vinylclean");          // window class: the desktop file and the icon are found
        f_.g_set_application_name("vinylclean");
        // The language of the system for the dialogs, but numbers always with a point: with a
        // decimal comma (French, German…), the messages exchanged with the page would be broken.
        f_.gtk_disable_setlocale();
        std::setlocale(LC_CTYPE, "");
        std::setlocale(LC_MESSAGES, "");
        if (!f_.gtk_init_check(nullptr, nullptr)) { setState(2); return; }
        // Dark theme, like the page: lists and dialogs match it.
        if (void* gs = f_.gtk_settings_get_default()) f_.g_object_set(gs, "gtk-application-prefer-dark-theme", 1, nullptr);
        win_ = f_.gtk_window_new(0 /* GTK_WINDOW_TOPLEVEL */);
        if (!win_) { setState(2); return; }
        f_.gtk_window_set_title(win_, title_.c_str());
        f_.gtk_window_set_default_size(win_, w_, h_);
        if (!icon_.empty()) f_.gtk_window_set_icon_from_file(win_, icon_.c_str(), nullptr);
        void* view = f_.webkit_web_view_new();
        if (!view) { f_.gtk_widget_destroy(win_); setState(2); return; }
        f_.gtk_container_add(win_, view);
        // The page knows it is in this window (its file dialog has no folder mode).
        if (void* ws = f_.webkit_web_view_get_settings(view))
            f_.webkit_settings_set_user_agent_with_application_details(ws, "vinylclean-window", "1");
        connect(win_, "destroy", reinterpret_cast<GCallback>(&GtkWindow::onDestroy));
        {   // Language of the page (navigator.language) = language of the system.
            static const char* fr[] = {"fr", "en", nullptr};
            static const char* en[] = {"en", nullptr};
            f_.webkit_web_context_set_preferred_languages(f_.webkit_web_context_get_default(), isFrench() ? fr : en);
        }
        connect(f_.webkit_web_context_get_default(), "download-started", reinterpret_cast<GCallback>(&GtkWindow::onDownload));
        f_.webkit_web_view_load_uri(view, url_.c_str());
        f_.gtk_widget_show_all(win_);
        setState(1);
        f_.gtk_main();
        { std::lock_guard<std::mutex> lk(m_); closed_ = true; }
        cv_.notify_all();
        // Never return (see the top of the file).
        for (;;) ::pause();
    }

    static void onDestroy(void*, void* self) {
        auto* w = static_cast<GtkWindow*>(self);
        w->win_ = nullptr;
        w->f_.gtk_main_quit();
    }
    static int quitIdle(void* self) {
        auto* w = static_cast<GtkWindow*>(self);
        if (w->win_) w->f_.gtk_widget_destroy(w->win_);   // -> onDestroy -> gtk_main_quit
        else w->f_.gtk_main_quit();
        return 0;   // G_SOURCE_REMOVE
    }
    // A download (cleaned file, recording, table of the sides): ask where to save it.
    static void onDownload(void*, void* download, void* self) {
        auto* w = static_cast<GtkWindow*>(self);
        w->connect(download, "decide-destination", reinterpret_cast<GCallback>(&GtkWindow::onDestination));
    }
    static int onDestination(void* download, const char* suggested, void* self) {
        auto* w = static_cast<GtkWindow*>(self);
        const Fns& f = w->f_;
        const bool fr = isFrench();
        void* dlg = f.gtk_file_chooser_dialog_new(fr ? "Enregistrer le fichier" : "Save the file", w->win_, 1 /* SAVE */,
                                                  fr ? "_Annuler" : "_Cancel", -6 /* CANCEL */,
                                                  fr ? "_Enregistrer" : "_Save", -3 /* ACCEPT */, nullptr);
        if (!dlg) { f.webkit_download_cancel(download); return 1; }
        f.gtk_file_chooser_set_do_overwrite_confirmation(dlg, 1);
        if (suggested && *suggested) f.gtk_file_chooser_set_current_name(dlg, suggested);
        if (const char* h = std::getenv("HOME")) f.gtk_file_chooser_set_current_folder(dlg, h);
        if (f.gtk_dialog_run(dlg) == -3) {
            char* uri = f.gtk_file_chooser_get_uri(dlg);
            if (uri) { f.webkit_download_set_destination(download, uri); f.g_free(uri); }
            else f.webkit_download_cancel(download);
        } else {
            f.webkit_download_cancel(download);
        }
        f.gtk_widget_destroy(dlg);
        return 1;   // handled
    }
    static bool isFrench() {
        for (const char* v : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
            const char* s = std::getenv(v);
            if (s && *s) return s[0] == 'f' && s[1] == 'r';
        }
        return false;
    }
};

} // namespace vcd

#endif
