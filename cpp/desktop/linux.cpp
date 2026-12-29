// The window is GTK 3 with WebKitGTK, the tray an app indicator. All three are loaded when the app starts
// instead of being linked: a system that lacks one still gets the rest, and at worst the page opens in the
// browser. Shipping our own copy is no option, WebKit alone is bigger than everything else together.
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <map>
#include <thread>

#include "core/paths.hpp"
#include "core/process.hpp"
#include "headless.hpp"

namespace sakuya::desktop {
namespace {

using Callback = void (*)();
using SourceFn = int (*)(void*);

struct Gtk {
#define GTK_FUNCTIONS(X)                                                                              \
  X(unsigned, g_timeout_add_full, (int priority, unsigned ms, SourceFn, void* data, void (*)(void*))) \
  X(int, g_source_remove, (unsigned))                                                                 \
  X(void*, g_main_loop_new, (void*, int))                                                             \
  X(void, g_main_loop_run, (void*))                                                                   \
  X(void, g_main_loop_quit, (void*))                                                                  \
  X(void, g_free, (void*))                                                                            \
  X(void, g_set_prgname, (const char*))                                                               \
  X(unsigned long, g_signal_connect_data, (void*, const char*, Callback, void* data, void*, int))     \
  X(void*, g_object_new, (std::size_t type, const char*, ...))                                        \
  X(void, g_object_unref, (void*))                                                                    \
  X(int, gtk_init_check, (int*, char***))                                                             \
  X(void*, gtk_window_new, (int))                                                                     \
  X(void, gtk_window_set_title, (void*, const char*))                                                 \
  X(void, gtk_window_set_default_size, (void*, int, int))                                             \
  X(int, gtk_window_set_icon_from_file, (void*, const char*, void**))                                 \
  X(void, gtk_window_present, (void*))                                                                \
  X(void, gtk_window_fullscreen, (void*))                                                             \
  X(void, gtk_window_unfullscreen, (void*))                                                           \
  X(void, gtk_window_iconify, (void*))                                                                \
  X(void, gtk_window_maximize, (void*))                                                               \
  X(void, gtk_window_unmaximize, (void*))                                                             \
  X(void, gtk_window_set_titlebar, (void*, void*))                                                    \
  X(void, gtk_window_begin_move_drag, (void*, int button, int x, int y, unsigned time))               \
  X(void*, gtk_box_new, (int, int))                                                                   \
  X(void, gtk_container_add, (void*, void*))                                                          \
  X(void, gtk_widget_show, (void*))                                                                   \
  X(void, gtk_widget_show_all, (void*))                                                               \
  X(void, gtk_widget_hide, (void*))                                                                   \
  X(void, gtk_widget_set_name, (void*, const char*))                                                  \
  X(void, gtk_widget_set_size_request, (void*, int, int))                                             \
  X(void*, gtk_widget_get_window, (void*))                                                            \
  X(void, gtk_widget_grab_focus, (void*))                                                             \
  X(void, gtk_widget_set_sensitive, (void*, int))                                                     \
  X(void, gtk_widget_destroy, (void*))                                                                \
  X(void*, gtk_menu_new, ())                                                                          \
  X(void*, gtk_menu_item_new_with_label, (const char*))                                               \
  X(void*, gtk_check_menu_item_new_with_label, (const char*))                                         \
  X(void, gtk_check_menu_item_set_active, (void*, int))                                               \
  X(void*, gtk_separator_menu_item_new, ())                                                           \
  X(void, gtk_menu_shell_append, (void*, void*))                                                      \
  X(void*, gtk_message_dialog_new, (void*, int, int, int, const char*, ...))                          \
  X(int, gtk_dialog_run, (void*))                                                                     \
  X(void*, gtk_file_chooser_native_new, (const char*, void*, int, const char*, const char*))          \
  X(void, gtk_file_chooser_set_current_name, (void*, const char*))                                    \
  X(void, gtk_file_chooser_set_do_overwrite_confirmation, (void*, int))                               \
  X(char*, gtk_file_chooser_get_uri, (void*))                                                         \
  X(int, gtk_native_dialog_run, (void*))                                                              \
  X(int, gdk_event_get_keyval, (const void*, unsigned*))                                              \
  X(int, gdk_event_get_state, (const void*, unsigned*))                                               \
  X(void*, gtk_css_provider_new, ())                                                                  \
  X(int, gtk_css_provider_load_from_data, (void*, const char*, long length, void**))                  \
  X(void, gtk_style_context_add_provider_for_screen, (void*, void*, unsigned priority))               \
  X(void*, gdk_screen_get_default, ())                                                                \
  X(int, gdk_window_get_state, (void*))                                                               \
  X(void*, gdk_window_get_display, (void*))                                                           \
  X(void*, gdk_window_get_device_position, (void*, void* device, int* x, int* y, unsigned* state))    \
  X(void*, gdk_display_get_default_seat, (void*))                                                     \
  X(void*, gdk_seat_get_pointer, (void*))                                                             \
  X(void, gdk_device_get_position, (void*, void** screen, int* x, int* y))
#define X(ret, name, args) ret(*name) args = nullptr;
  GTK_FUNCTIONS(X)
#undef X
};

struct WebKit {
#define WEBKIT_FUNCTIONS(X)                                                                 \
  X(std::size_t, webkit_web_view_get_type, ())                                              \
  X(void, webkit_web_view_load_uri, (void*, const char*))                                   \
  X(void, webkit_web_view_set_background_color, (void*, const double* rgba))                \
  X(void, webkit_web_view_reload, (void*))                                                  \
  X(double, webkit_web_view_get_zoom_level, (void*))                                        \
  X(void, webkit_web_view_set_zoom_level, (void*, double))                                  \
  X(void, webkit_web_view_run_javascript, (void*, const char*, void*, Callback, void*))     \
  X(void*, webkit_web_view_get_settings, (void*))                                           \
  X(void, webkit_settings_set_enable_developer_extras, (void*, int))                        \
  X(void, webkit_settings_set_enable_write_console_messages_to_stdout, (void*, int))        \
  X(void*, webkit_user_content_manager_new, ())                                             \
  X(int, webkit_user_content_manager_register_script_message_handler, (void*, const char*)) \
  X(void*, webkit_user_script_new, (const char*, int, int, const char* const*, const char* const*)) \
  X(void, webkit_user_content_manager_add_script, (void*, void*))                           \
  X(void*, webkit_javascript_result_get_js_value, (void*))                                  \
  X(char*, jsc_value_to_string, (void*))                                                    \
  X(void*, webkit_website_data_manager_new, (const char*, ...))                             \
  X(void*, webkit_website_data_manager_get_cookie_manager, (void*))                         \
  X(void, webkit_cookie_manager_set_persistent_storage, (void*, const char*, int))          \
  X(void*, webkit_web_context_new_with_website_data_manager, (void*))                       \
  X(void*, webkit_navigation_policy_decision_get_navigation_action, (void*))                \
  X(void*, webkit_navigation_action_get_request, (void*))                                   \
  X(int, webkit_response_policy_decision_is_mime_type_supported, (void*))                   \
  X(const char*, webkit_uri_request_get_uri, (void*))                                       \
  X(void, webkit_policy_decision_ignore, (void*))                                           \
  X(void, webkit_policy_decision_download, (void*))                                         \
  X(void, webkit_download_set_destination, (void*, const char*))                            \
  X(void, webkit_download_cancel, (void*))
#define X(ret, name, args) ret(*name) args = nullptr;
  WEBKIT_FUNCTIONS(X)
#undef X
};

struct Indicator {
#define INDICATOR_FUNCTIONS(X)                                   \
  X(void*, app_indicator_new, (const char*, const char*, int))   \
  X(void, app_indicator_set_status, (void*, int))                \
  X(void, app_indicator_set_title, (void*, const char*))         \
  X(void, app_indicator_set_menu, (void*, void*))
#define X(ret, name, args) ret(*name) args = nullptr;
  INDICATOR_FUNCTIONS(X)
#undef X
};

template <class F>
bool find(void* library, F*& function, const char* name) {
  function = reinterpret_cast<F*>(dlsym(library, name));
  return function;
}

/** The first of `names` the system has. Its own dependencies are searched too, GLib among them. */
void* load(std::initializer_list<const char*> names) {
  for (const char* name : names)
    if (void* library = dlopen(name, RTLD_NOW | RTLD_LOCAL)) return library;
  return nullptr;
}

bool loadGtk(Gtk& g) {
  void* library = load({"libgtk-3.so.0"});
#define X(ret, name, args) &&find(library, g.name, #name)
  return library GTK_FUNCTIONS(X);
#undef X
}
bool loadWebKit(WebKit& w) {
  void* library = load({"libwebkit2gtk-4.1.so.0", "libwebkit2gtk-4.0.so.37"});
#define X(ret, name, args) &&find(library, w.name, #name)
  return library WEBKIT_FUNCTIONS(X);
#undef X
}
bool loadIndicator(Indicator& i) {
  void* library = load({"libayatana-appindicator3.so.1", "libappindicator3.so.1"});
#define X(ret, name, args) &&find(library, i.name, #name)
  return library INDICATOR_FUNCTIONS(X);
#undef X
}

// From the GTK, GDK and WebKit headers.
constexpr int CONTROL = 1 << 2, MOD_ALT = 1 << 3;
constexpr unsigned BUTTON1 = 1 << 8;
constexpr int MAXIMIZED = 1 << 2, FULLSCREEN = 1 << 4;
constexpr unsigned KEY_F5 = 0xffc2, KEY_F11 = 0xffc8, KEY_KP_ADD = 0xffab, KEY_KP_SUBTRACT = 0xffad;
constexpr int NEW_WINDOW_ACTION = 1, RESPONSE = 2;
constexpr int RESPONSE_ACCEPT = -3;

class GtkShell : public Shell {
 public:
  GtkShell(Options options, const Gtk& gtk) : o_(std::move(options)), g(gtk), loop_(g.g_main_loop_new(nullptr, 0)) {
    hasWebView_ = loadWebKit(w);
    if (!hasWebView_) o_.log("[desktop] no WebKitGTK (libwebkit2gtk-4.1) on this system: Sakuya opens in the browser");
    Indicator indicator;
    if (loadIndicator(indicator)) {
      i = indicator;
      tray_ = i.app_indicator_new("sakuya", o_.icon.c_str(), 0);
      i.app_indicator_set_title(tray_, o_.title.c_str());
    } else {
      o_.log("[desktop] no libayatana-appindicator3 on this system: there is no tray icon");
    }
  }

  void run() override { g.g_main_loop_run(loop_); }
  void quit() override { g.g_main_loop_quit(loop_); }
  void post(std::function<void()> fn) override { after(0, std::move(fn)); }

  int after(i64 ms, std::function<void()> fn) override {
    auto* once = new std::function<void()>(std::move(fn));
    return int(g.g_timeout_add_full(
        0, unsigned(ms),
        [](void* data) {
          (*static_cast<std::function<void()>*>(data))();
          return 0;
        },
        once, [](void* data) { delete static_cast<std::function<void()>*>(data); }));
  }
  void cancel(int id) override { g.g_source_remove(unsigned(id)); }

  void setMenu(const std::vector<MenuItem>& items) override {
    items_ = items;
    if (tray_) {
      i.app_indicator_set_menu(tray_, makeMenu());
      i.app_indicator_set_status(tray_, 1);
    }
  }

  void show(const std::string& url) override {
    if (!hasWebView_) return openInBrowser(url);
    if (!window_) makeWindow(url);
    g.gtk_widget_show(window_);
    g.gtk_window_present(window_);
  }

  void reload(const std::string& url) override {
    if (!window_) return;
    origin_ = originOf(url);
    w.webkit_web_view_load_uri(view_, url.c_str());
  }

  void runInPage(const std::string& script) override {
    if (view_) w.webkit_web_view_run_javascript(view_, script.c_str(), nullptr, nullptr, nullptr);
  }

  WindowState windowState() override {
    void* window = window_ ? g.gtk_widget_get_window(window_) : nullptr;
    const int state = window ? g.gdk_window_get_state(window) : 0;
    return {.maximized = (state & MAXIMIZED) != 0, .fullscreen = (state & FULLSCREEN) != 0};
  }
  void minimize() override { g.gtk_window_iconify(window_); }
  void toggleMaximize() override {
    if (windowState().maximized) g.gtk_window_unmaximize(window_);
    else g.gtk_window_maximize(window_);
  }
  void hide() override { g.gtk_widget_hide(window_); }
  void drag() override {
    void* window = g.gtk_widget_get_window(window_);
    void* pointer = g.gdk_seat_get_pointer(g.gdk_display_get_default_seat(g.gdk_window_get_display(window)));
    int x = 0, y = 0;
    unsigned state = 0;
    g.gdk_window_get_device_position(window, pointer, &x, &y, &state);
    // Let go by now: the window would stick to the pointer.
    if (!(state & BUTTON1)) return;
    g.gdk_device_get_position(pointer, nullptr, &x, &y);
    g.gtk_window_begin_move_drag(window_, 1, x, y, 0);
  }
  void resizeTop() override {}  // the frame has edges of its own, outside the page

  void showError(const std::string& title, const std::string& message) override {
    void* dialog = g.gtk_message_dialog_new(window_, 1, 3, 2, "%s\n\n%s", title.c_str(), message.c_str());
    g.gtk_window_set_title(dialog, o_.title.c_str());
    g.gtk_dialog_run(dialog);
    g.gtk_widget_destroy(dialog);
  }

 private:
  static GtkShell& self(void* data) { return *static_cast<GtkShell*>(data); }
  template <class F>
  void connect(void* object, const char* signal, F handler, void* data) {
    g.g_signal_connect_data(object, signal, reinterpret_cast<Callback>(handler), data, nullptr, 0);
  }

  void* makeMenu() {
    void* menu = g.gtk_menu_new();
    for (const auto& item : items_) {
      void* widget;
      if (item.label.empty()) {
        widget = g.gtk_separator_menu_item_new();
      } else if (item.checked) {
        widget = g.gtk_check_menu_item_new_with_label(item.label.c_str());
        g.gtk_check_menu_item_set_active(widget, *item.checked);
      } else {
        widget = g.gtk_menu_item_new_with_label(item.label.c_str());
      }
      g.gtk_widget_set_sensitive(widget, item.enabled);
      if (item.click) {
        auto* click = new Click{this, item.click};
        // Later, not here: it replaces the menu this click is coming from.
        g.g_signal_connect_data(
            widget, "activate",
            reinterpret_cast<Callback>(+[](void*, void* data) {
              auto* c = static_cast<Click*>(data);
              c->shell->post(c->fn);
            }),
            click, reinterpret_cast<void*>(+[](void* data, void*) { delete static_cast<Click*>(data); }), 0);
      }
      g.gtk_menu_shell_append(menu, widget);
    }
    g.gtk_widget_show_all(menu);
    return menu;
  }
  struct Click {
    GtkShell* shell;
    std::function<void()> fn;
  };

  void makeWindow(const std::string& url) {
    origin_ = originOf(url);
    window_ = g.gtk_window_new(0);
    g.gtk_window_set_title(window_, o_.title.c_str());
    g.gtk_window_set_default_size(window_, 1400, 900);
    g.gtk_widget_set_size_request(window_, 420, 360);
    g.gtk_window_set_icon_from_file(window_, o_.icon.c_str(), nullptr);
    // One that is never shown: the window keeps its shadow and edges, and the page draws the title bar.
    g.gtk_window_set_titlebar(window_, g.gtk_box_new(0, 0));
    g.gtk_widget_set_name(window_, "sakuya");
    // The page's color until it is there. And without a compositor the edges are a solid band, in the theme's.
    void* style = g.gtk_css_provider_new();
    g.gtk_css_provider_load_from_data(style, 
                                      "#sakuya { background: #09090b; }"
                                      ".solid-csd decoration { margin: 3px; background: #27272a; border: none; box-shadow: none; }",
                                      -1, nullptr);
    g.gtk_style_context_add_provider_for_screen(g.gdk_screen_get_default(), style, 600);
    connect(window_, "window-state-event", +[](void*, void*, void* data) {
      self(data).o_.onWindowState(self(data).windowState());
      return 0;
    }, this);
    connect(window_, "delete-event", +[](void* window, void*, void* data) {
      self(data).g.gtk_widget_hide(window);
      return 1;
    }, this);
    connect(window_, "key-press-event", +[](void*, void* event, void* data) { return self(data).onKey(event); }, this);

    const std::string cache = joinPath(o_.storageDir, "cache");
    makeDirs(cache);
    void* store = w.webkit_website_data_manager_new("base-data-directory", o_.storageDir.c_str(), "base-cache-directory", cache.c_str(), nullptr);
    // Without a file, signing in would last until the app quits.
    w.webkit_cookie_manager_set_persistent_storage(w.webkit_website_data_manager_get_cookie_manager(store),
                                                   joinPath(o_.storageDir, "cookies.sqlite").c_str(), 1);
    void* context = w.webkit_web_context_new_with_website_data_manager(store);
    connect(context, "download-started", +[](void*, void* download, void* data) {
      self(data).connect(download, "decide-destination",
                         +[](void* d, const char* name, void* shell) { return self(shell).onDownload(d, name); }, data);
    }, this);

    void* scripts = w.webkit_user_content_manager_new();
    w.webkit_user_content_manager_add_script(scripts, w.webkit_user_script_new(o_.pageScript.c_str(), 1, 0, nullptr, nullptr));
    connect(scripts, "script-message-received::sakuya", +[](void*, void* result, void* data) {
      GtkShell& shell = self(data);
      char* text = shell.w.jsc_value_to_string(shell.w.webkit_javascript_result_get_js_value(result));
      const std::string message = text ? text : "";
      shell.g.g_free(text);
      shell.o_.onPageMessage(message);
    }, this);
    w.webkit_user_content_manager_register_script_message_handler(scripts, "sakuya");

    view_ = g.g_object_new(w.webkit_web_view_get_type(), "web-context", context, "user-content-manager", scripts, nullptr);
    constexpr double background[] = {9 / 255., 9 / 255., 11 / 255., 1};  // the page's
    w.webkit_web_view_set_background_color(view_, background);
    void* settings = w.webkit_web_view_get_settings(view_);
    w.webkit_settings_set_enable_developer_extras(settings, 1);
    w.webkit_settings_set_enable_write_console_messages_to_stdout(settings, 1);
    connect(view_, "decide-policy", +[](void*, void* decision, int type, void* data) { return self(data).onPolicy(decision, type); }, this);
    connect(view_, "web-process-terminated", +[](void* view, int, void* data) {
      self(data).o_.log("[desktop] the page's process ended; loading it again");
      self(data).w.webkit_web_view_reload(view);
    }, this);

    g.gtk_container_add(window_, view_);
    g.gtk_widget_show(view_);
    g.gtk_widget_grab_focus(view_);
    w.webkit_web_view_load_uri(view_, url.c_str());
  }

  /** Links to other sites open in the browser; the window only ever shows our own server. */
  int onPolicy(void* decision, int type) {
    if (type == RESPONSE) {
      if (w.webkit_response_policy_decision_is_mime_type_supported(decision)) return 0;
      w.webkit_policy_decision_download(decision);
      return 1;
    }
    const char* uri = w.webkit_uri_request_get_uri(
        w.webkit_navigation_action_get_request(w.webkit_navigation_policy_decision_get_navigation_action(decision)));
    const std::string target = uri ? uri : "";
    if (type != NEW_WINDOW_ACTION && (!startsWith(target, "http") || originOf(target) == origin_)) return 0;
    if (startsWith(target, "http:") || startsWith(target, "https:")) openInBrowser(target);
    w.webkit_policy_decision_ignore(decision);
    return 1;
  }

  int onDownload(void* download, const char* name) {
    void* dialog = g.gtk_file_chooser_native_new("Save File", window_, 1, nullptr, nullptr);
    g.gtk_file_chooser_set_current_name(dialog, name && *name ? name : "download");
    g.gtk_file_chooser_set_do_overwrite_confirmation(dialog, 1);
    char* uri = g.gtk_native_dialog_run(dialog) == RESPONSE_ACCEPT ? g.gtk_file_chooser_get_uri(dialog) : nullptr;
    if (uri) w.webkit_download_set_destination(download, uri);
    else w.webkit_download_cancel(download);
    g.g_free(uri);
    g.g_object_unref(dialog);
    return 1;
  }

  /** What a browser does with these keys. Everything else goes to the page. */
  int onKey(void* event) {
    unsigned key = 0, state = 0;
    g.gdk_event_get_keyval(event, &key);
    g.gdk_event_get_state(event, &state);
    const bool control = state & CONTROL && !(state & MOD_ALT);
    if (key == KEY_F5 || (control && (key == 'r' || key == 'R'))) {
      w.webkit_web_view_reload(view_);
    } else if (key == KEY_F11) {
      if (windowState().fullscreen) g.gtk_window_unfullscreen(window_);
      else g.gtk_window_fullscreen(window_);
    } else if (control && (key == '+' || key == '=' || key == KEY_KP_ADD)) {
      zoom(1.1);
    } else if (control && (key == '-' || key == KEY_KP_SUBTRACT)) {
      zoom(1 / 1.1);
    } else if (control && key == '0') {
      w.webkit_web_view_set_zoom_level(view_, 1);
    } else {
      return 0;
    }
    return 1;
  }
  void zoom(double by) { w.webkit_web_view_set_zoom_level(view_, std::min(5.0, std::max(0.25, w.webkit_web_view_get_zoom_level(view_) * by))); }

  Options o_;
  Gtk g;
  WebKit w;
  Indicator i;
  void* loop_;
  bool hasWebView_ = false;
  std::vector<MenuItem> items_;
  void *tray_ = nullptr, *window_ = nullptr, *view_ = nullptr;
  std::string origin_;
};

/** Set once the app has a shell; until then a second start has nothing to show. */
std::function<void(bool browser)> onSecondStart;
std::mutex secondStartMutex;

std::string autostartFile() {
  const auto config = getEnv("XDG_CONFIG_HOME");
  return joinPath(config && isAbsolute(*config) ? *config : joinPath(homeDir(), ".config"), "autostart", "sakuya.desktop");
}

}  // namespace

std::unique_ptr<Shell> Shell::create(Options options) {
  // WebKit draws nothing at all through this path on NVIDIA's own driver.
  if (exists("/proc/driver/nvidia/version") && !getEnv("WEBKIT_DISABLE_DMABUF_RENDERER")) setEnv("WEBKIT_DISABLE_DMABUF_RENDERER", "1");
  std::unique_ptr<Shell> shell;
  Gtk gtk;
  if (!loadGtk(gtk)) {
    options.log("[desktop] no GTK 3 on this system: Sakuya opens in the browser");
  } else {
    gtk.g_set_prgname("sakuya");
    if (gtk.gtk_init_check(nullptr, nullptr)) shell = std::make_unique<GtkShell>(options, gtk);
    else options.log("[desktop] no display: Sakuya opens in the browser");
  }
  if (!shell) shell = std::make_unique<HeadlessShell>(options);
  std::lock_guard lock(secondStartMutex);
  onSecondStart = [s = shell.get(), open = options.onOpen](bool browser) { s->post([open, browser] { open(browser); }); };
  return shell;
}

const bool PAGE_COVERS_TOP_EDGE = false;

void openInBrowser(const std::string& url) {
  try {
    Child::spawn("xdg-open", {url}, {.discardOutput = true, .track = false});
  } catch (const std::exception& err) {
    logError("Open " + url + " in a browser (" + err.what() + ")");
  }
}

bool claimInstance(const std::string& dataDir, i64 waitMs, bool browser) {
  // The lock goes with the process, however that ends. The socket is how a second start says hello.
  const int lock = open(joinPath(dataDir, "desktop.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (lock < 0) return true;
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  const std::string path = joinPath(dataDir, "desktop.sock");
  if (path.size() >= sizeof address.sun_path) return flock(lock, LOCK_EX | LOCK_NB) == 0;
  path.copy(address.sun_path, path.size());
  auto* where = reinterpret_cast<sockaddr*>(&address);

  for (const i64 deadline = nowMs() + waitMs; flock(lock, LOCK_EX | LOCK_NB) != 0; sleepMs(250)) {
    if (nowMs() < deadline) continue;
    const int peer = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (!connect(peer, where, sizeof address)) (void)!write(peer, browser ? "b" : "w", 1);
    close(peer);
    return false;
  }
  unlink(path.c_str());
  const int server = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (server < 0 || bind(server, where, sizeof address) || listen(server, 4)) return true;
  chmod(path.c_str(), 0600);
  std::thread([server] {
    for (;;) {
      const int peer = accept4(server, nullptr, nullptr, SOCK_CLOEXEC);
      if (peer < 0) {
        sleepMs(1000);
        continue;
      }
      char what = 'w';
      (void)!read(peer, &what, 1);
      close(peer);
      std::lock_guard guard(secondStartMutex);
      if (onSecondStart) onSecondStart(what == 'b');
    }
  }).detach();
  return true;
}

/** The file of ours that lasts: an AppImage runs from a mount that goes away with it. */
std::string ownFile() {
  const std::string image = getEnv("APPIMAGE").value_or("");
  return image.empty() ? executablePath() : image;
}

// Linux has no login-item API; the XDG autostart folder is what every desktop reads.
bool startsAtLogin() { return exists(autostartFile()); }
void setStartAtLogin(bool on) {
  const std::string file = autostartFile();
  if (!on) return removeFile(file);
  makeDirs(dirname(file));
  writeFile(file, "[Desktop Entry]\nType=Application\nName=Sakuya\nExec=\"" + ownFile() + "\" --hidden\nTerminal=false\n");
}

bool canUpdate() { return !getEnv("APPIMAGE").value_or("").empty(); }
#if defined(__aarch64__)
std::string feedFile() { return "latest-linux-arm64.yml"; }
#else
std::string feedFile() { return "latest-linux.yml"; }
#endif

void installUpdate(const std::string& file, bool restart) {
  const std::string current = getEnv("APPIMAGE").value_or("");
  if (current.empty()) throw std::runtime_error("Sakuya is not running from an AppImage, so it can't replace itself");
  // One named after its version gets the new name; one the user renamed keeps theirs, and so their shortcuts.
  const std::string name = basename(current);
  bool versioned = false;
  for (std::size_t at = 0; at < name.size() && !versioned; at++) {
    int major = 0, minor = 0, patch = 0;
    versioned = isdigit(static_cast<unsigned char>(name[at])) && sscanf(name.c_str() + at, "%d.%d.%d", &major, &minor, &patch) == 3;
  }
  const std::string target = versioned ? joinPath(dirname(current), basename(file)) : current;
  if (chmod(file.c_str(), 0755)) throw std::runtime_error("The downloaded update is gone");
  // Often another drive: copied next to the old one first, so the last step can't leave half a file.
  const std::string staged = target + ".new";
  copyFile(file, staged);
  chmod(staged.c_str(), 0755);
  renameFile(staged, target);
  if (target != current) removeFile(current);
  removeAll(dirname(file));
  if (!restart) return;
  setEnv("APPIMAGE_SILENT_INSTALL", "true");  // it waits for us to be gone
  Child::spawn(target, {}, {.discardOutput = true, .ownGroup = true, .track = false});
}

}  // namespace sakuya::desktop
