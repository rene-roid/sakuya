// The window is plain Win32 around WebView2, the browser engine that comes with Windows. Where that is missing,
// the page opens in the browser and the tray icon is all there is of the app.
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <WebView2.h>

#include <atomic>
#include <map>
#include <mutex>

#include "core/paths.hpp"
#include "platform.hpp"
#include "resource.h"

namespace sakuya::desktop {
namespace {

constexpr const wchar_t* HOST_CLASS = L"SakuyaDesktopHost";
constexpr const wchar_t* WINDOW_CLASS = L"SakuyaDesktopWindow";
constexpr const wchar_t* APP_ID = L"io.github.rene-roid.sakuya";  // as in the installer's shortcuts
constexpr UINT WM_OPEN = WM_APP + 1, WM_TASKS = WM_APP + 2, WM_TRAY = WM_APP + 3;
/** Menu commands: Windows keeps the low four bits of one in a title bar menu, and those from 0xF000. */
constexpr UINT FIRST_COMMAND = 0x100, COMMAND_STEP = 0x10;

std::wstring wide(const std::string& text) { return P(text).wstring(); }
std::string narrow(const wchar_t* text) { return text ? S(std::filesystem::path(text)) : ""; }
/** For one that a WebView2 call hands over. */
std::string taken(wchar_t* text) {
  const std::string out = narrow(text);
  CoTaskMemFree(text);
  return out;
}

/** A COM callback from a lambda. */
template <class Interface, const IID& Id, class... Args>
class Handler final : public Interface {
 public:
  explicit Handler(std::function<void(Args...)> fn) : fn_(std::move(fn)) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
    if (!IsEqualIID(id, IID_IUnknown) && !IsEqualIID(id, Id)) {
      *out = nullptr;
      return E_NOINTERFACE;
    }
    *out = this;
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++count_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG left = --count_;
    if (!left) delete this;
    return left;
  }
  HRESULT STDMETHODCALLTYPE Invoke(Args... args) override {
    fn_(args...);
    return S_OK;
  }

 private:
  virtual ~Handler() = default;
  std::function<void(Args...)> fn_;
  std::atomic<ULONG> count_ = 0;
};
#define HANDLER(name, ...) Handler<name, IID_##name, __VA_ARGS__>

class WindowsShell : public Shell {
 public:
  explicit WindowsShell(Options options) : o_(std::move(options)) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    SetCurrentProcessExplicitAppUserModelID(APP_ID);
    icon_ = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_SAKUYA));
    for (const wchar_t* name : {HOST_CLASS, WINDOW_CLASS}) {
      WNDCLASSEXW c{};
      c.cbSize = sizeof c;
      c.hInstance = GetModuleHandleW(nullptr);
      c.lpszClassName = name;
      c.hIcon = icon_;
      c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
      c.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
      c.lpfnWndProc = [](HWND window, UINT message, WPARAM w, LPARAM l) -> LRESULT {
        auto* shell = reinterpret_cast<WindowsShell*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE)
          SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
        return shell ? shell->onMessage(window, message, w, l) : DefWindowProcW(window, message, w, l);
      };
      RegisterClassExW(&c);
    }
    // A window nobody sees gets the messages; not a message-only one, which misses the taskbar's return.
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    host_ = CreateWindowExW(0, HOST_CLASS, wide(o_.title).c_str(), 0, 0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), this);
    addTrayIcon();
    if (auto* library = LoadLibraryW(L"WebView2Loader.dll"))
      createEnvironment_ = reinterpret_cast<decltype(createEnvironment_)>(
          reinterpret_cast<void*>(GetProcAddress(library, "CreateCoreWebView2EnvironmentWithOptions")));
  }

  void run() override {
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    NOTIFYICONDATAW data = trayIcon();
    Shell_NotifyIconW(NIM_DELETE, &data);
  }
  void quit() override { PostQuitMessage(0); }

  void post(std::function<void()> fn) override {
    {
      std::lock_guard lock(mutex_);
      tasks_.push_back(std::move(fn));
    }
    PostMessageW(host_, WM_TASKS, 0, 0);
  }

  int after(i64 ms, std::function<void()> fn) override {
    timers_[++lastTimer_] = std::move(fn);
    SetTimer(host_, UINT_PTR(lastTimer_), UINT(ms), nullptr);
    return lastTimer_;
  }
  void cancel(int id) override {
    KillTimer(host_, UINT_PTR(id));
    timers_.erase(id);
  }

  void setMenu(const std::vector<MenuItem>& items) override {
    items_ = items;
    if (window_) addToTitleBar();
  }

  void show(const std::string& url) override {
    if (!createEnvironment_) return openInBrowser(url);
    if (!window_) makeWindow(url);
    if (!IsWindowVisible(window_) || IsIconic(window_)) ShowWindow(window_, IsIconic(window_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(window_);
    if (controller_) controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
  }

  void reload(const std::string& url) override {
    if (!window_) return;
    url_ = url;
    if (view_) view_->Navigate(wide(url).c_str());
  }

  void runInPage(const std::string& script) override {
    if (view_) view_->ExecuteScript(wide(script).c_str(), nullptr);
  }

  void showError(const std::string& title, const std::string& message) override {
    MessageBoxW(window_, wide(message).c_str(), wide(title).c_str(), MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
  }

 private:
  LRESULT onMessage(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == taskbarCreated_) addTrayIcon();
    switch (message) {
      case WM_OPEN:
        o_.onOpen();
        return 0;
      case WM_TASKS:
        for (;;) {
          std::function<void()> fn;
          {
            std::lock_guard lock(mutex_);
            if (tasks_.empty()) return 0;
            fn = std::move(tasks_.front());
            tasks_.erase(tasks_.begin());
          }
          fn();
        }
      case WM_TIMER: {
        KillTimer(host_, w);
        const auto it = timers_.find(int(w));
        if (it == timers_.end()) return 0;
        const auto fn = std::move(it->second);
        timers_.erase(it);
        fn();
        return 0;
      }
      case WM_TRAY:
        if (LOWORD(l) == WM_LBUTTONUP) o_.onOpen();
        if (LOWORD(l) == WM_RBUTTONUP) showTrayMenu();
        return 0;
      case WM_COMMAND:
      case WM_SYSCOMMAND:
        if (const UINT id = UINT(w) & 0xFFF0; id >= FIRST_COMMAND && id < FIRST_COMMAND + items_.size() * COMMAND_STEP) {
          const auto click = items_[(id - FIRST_COMMAND) / COMMAND_STEP].click;
          if (click) click();
          return 0;
        }
        break;
      case WM_QUERYENDSESSION:
        return TRUE;
      case WM_ENDSESSION:
        if (w && window == host_) o_.onStop();
        return 0;
      default:
        break;
    }
    if (window == window_) switch (message) {
        case WM_CLOSE:
          ShowWindow(window_, SW_HIDE);
          return 0;
        case WM_SIZE:
          fitView();
          if (controller_) controller_->put_IsVisible(w != SIZE_MINIMIZED);
          return 0;
        case WM_MOVE:
          if (controller_) controller_->NotifyParentWindowPositionChanged();
          break;
        case WM_SETFOCUS:
          if (controller_) controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
          return 0;
        case WM_DPICHANGED: {
          const RECT& r = *reinterpret_cast<RECT*>(l);
          SetWindowPos(window_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
          return 0;
        }
        default:
          break;
      }
    return DefWindowProcW(window, message, w, l);
  }

  // --- Tray and menus ---

  NOTIFYICONDATAW trayIcon() const {
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof data;
    data.hWnd = host_;
    data.uID = 1;
    data.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    data.uCallbackMessage = WM_TRAY;
    data.hIcon = icon_;
    wide(o_.title).copy(data.szTip, std::size(data.szTip) - 1);
    return data;
  }
  void addTrayIcon() {
    NOTIFYICONDATAW data = trayIcon();
    Shell_NotifyIconW(NIM_ADD, &data);
  }

  HMENU makeMenu() const {
    HMENU menu = CreatePopupMenu();
    for (std::size_t n = 0; n < items_.size(); n++) {
      const auto& item = items_[n];
      const UINT flags = item.label.empty() ? MF_SEPARATOR : MF_STRING | (item.enabled ? 0 : MF_GRAYED) | (item.checked.value_or(false) ? MF_CHECKED : 0);
      // "&" would underline the letter after it.
      AppendMenuW(menu, flags, FIRST_COMMAND + n * COMMAND_STEP, wide(replaceAll(item.label, "&", "&&")).c_str());
    }
    return menu;
  }
  void showTrayMenu() {
    HMENU menu = makeMenu();
    POINT at;
    GetCursorPos(&at);
    SetForegroundWindow(host_);  // or the menu stays when the user clicks elsewhere
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, at.x, at.y, 0, host_, nullptr);
    PostMessageW(host_, WM_NULL, 0, 0);
    DestroyMenu(menu);
  }
  /** The title bar's own menu: a right click on it, or Alt and the space bar. */
  void addToTitleBar() {
    GetSystemMenu(window_, TRUE);
    HMENU menu = GetSystemMenu(window_, FALSE);
    InsertMenuW(menu, 0, MF_BYPOSITION | MF_POPUP, reinterpret_cast<UINT_PTR>(makeMenu()), wide(o_.title).c_str());
    InsertMenuW(menu, 1, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
  }

  // --- Window ---

  void makeWindow(const std::string& url) {
    url_ = url;
    const int dpi = int(GetDpiForSystem());
    window_ = CreateWindowExW(0, WINDOW_CLASS, wide(o_.title).c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, MulDiv(1400, dpi, 96),
                              MulDiv(900, dpi, 96), nullptr, nullptr, GetModuleHandleW(nullptr), this);
    DWORD light = 1, size = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD,
                 nullptr, &light, &size);
    const BOOL dark = !light;
    DwmSetWindowAttribute(window_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    addToTitleBar();
    makeDirs(o_.storageDir);
    const HRESULT started = createEnvironment_(
        nullptr, wide(o_.storageDir).c_str(), nullptr,
        new HANDLER(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, HRESULT, ICoreWebView2Environment*)([this](HRESULT result, ICoreWebView2Environment* environment) {
          if (FAILED(result) || !environment) return noWebView(result);
          environment->CreateCoreWebView2Controller(
              window_, new HANDLER(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, HRESULT, ICoreWebView2Controller*)([this](HRESULT r, ICoreWebView2Controller* controller) {
                if (FAILED(r) || !controller) return noWebView(r);
                controller_ = controller;
                controller_->AddRef();
                controller_->get_CoreWebView2(&view_);
                setUpView();
              }));
        }));
    if (FAILED(started)) noWebView(started);
  }

  void noWebView(HRESULT why) {
    char code[16];
    std::snprintf(code, sizeof code, "0x%08lx", static_cast<unsigned long>(why));
    o_.log(std::string("[desktop] WebView2 does not start (") + code + "): Sakuya opens in the browser");
    createEnvironment_ = nullptr;
    // Not from inside the call that made it.
    post([this, window = std::exchange(window_, nullptr), url = url_] {
      DestroyWindow(window);
      openInBrowser(url);
    });
  }

  void setUpView() {
    EventRegistrationToken token;
    view_->AddScriptToExecuteOnDocumentCreated(wide(o_.pageScript).c_str(), nullptr);
    view_->add_WebMessageReceived(
        new HANDLER(ICoreWebView2WebMessageReceivedEventHandler, ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs*)([this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) {
          wchar_t *source = nullptr, *text = nullptr;
          args->get_Source(&source);
          if (originOf(taken(source)) == originOf(url_) && SUCCEEDED(args->TryGetWebMessageAsString(&text))) o_.onPageMessage(taken(text));
        }),
        &token);
    // Links to other sites open in the browser; the window only ever shows our own server.
    view_->add_NewWindowRequested(
        new HANDLER(ICoreWebView2NewWindowRequestedEventHandler, ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs*)([](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) {
          wchar_t* uri = nullptr;
          args->get_Uri(&uri);
          args->put_Handled(TRUE);
          openInBrowser(taken(uri));
        }),
        &token);
    view_->add_NavigationStarting(
        new HANDLER(ICoreWebView2NavigationStartingEventHandler, ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs*)([this](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) {
          wchar_t* uri = nullptr;
          args->get_Uri(&uri);
          const std::string target = taken(uri);
          if (!startsWith(target, "http") || originOf(target) == originOf(url_)) return;
          args->put_Cancel(TRUE);
          openInBrowser(target);
        }),
        &token);
    view_->add_ContainsFullScreenElementChanged(
        new HANDLER(ICoreWebView2ContainsFullScreenElementChangedEventHandler, ICoreWebView2*, IUnknown*)([this](ICoreWebView2* view, IUnknown*) {
          BOOL full = FALSE;
          view->get_ContainsFullScreenElement(&full);
          setFullscreen(full);
        }),
        &token);
    view_->add_ProcessFailed(
        new HANDLER(ICoreWebView2ProcessFailedEventHandler, ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs*)([this](ICoreWebView2* view, ICoreWebView2ProcessFailedEventArgs* args) {
          COREWEBVIEW2_PROCESS_FAILED_KIND kind;
          args->get_ProcessFailedKind(&kind);
          if (kind != COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED) return;
          o_.log("[desktop] the page's process ended; loading it again");
          view->Reload();
        }),
        &token);
    controller_->add_AcceleratorKeyPressed(
        new HANDLER(ICoreWebView2AcceleratorKeyPressedEventHandler, ICoreWebView2Controller*, ICoreWebView2AcceleratorKeyPressedEventArgs*)([this](ICoreWebView2Controller*, ICoreWebView2AcceleratorKeyPressedEventArgs* args) {
          COREWEBVIEW2_KEY_EVENT_KIND kind;
          UINT key = 0;
          args->get_KeyEventKind(&kind);
          args->get_VirtualKey(&key);
          if (kind != COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN || key != VK_F11) return;
          args->put_Handled(TRUE);
          setFullscreen(!fullscreen_);
        }),
        &token);
    fitView();
    controller_->put_IsVisible(TRUE);
    view_->Navigate(wide(url_).c_str());
    controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
  }

  void fitView() {
    if (!controller_) return;
    RECT bounds;
    GetClientRect(window_, &bounds);
    controller_->put_Bounds(bounds);
  }

  void setFullscreen(bool on) {
    if (on == fullscreen_) return;
    fullscreen_ = on;
    if (on) {
      before_.length = sizeof before_;
      GetWindowPlacement(window_, &before_);
      MONITORINFO monitor{};
      monitor.cbSize = sizeof monitor;
      GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor);
      const RECT& r = monitor.rcMonitor;
      SetWindowLongPtrW(window_, GWL_STYLE, WS_POPUP | WS_VISIBLE);
      SetWindowPos(window_, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED);
    } else {
      SetWindowLongPtrW(window_, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
      SetWindowPlacement(window_, &before_);
      SetWindowPos(window_, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }
  }

  Options o_;
  HICON icon_ = nullptr;
  HWND host_ = nullptr, window_ = nullptr;
  UINT taskbarCreated_ = 0;
  std::vector<MenuItem> items_;
  std::mutex mutex_;
  std::vector<std::function<void()>> tasks_;
  std::map<int, std::function<void()>> timers_;
  int lastTimer_ = 0;
  HRESULT(STDAPICALLTYPE* createEnvironment_)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*, ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*) = nullptr;
  ICoreWebView2Controller* controller_ = nullptr;
  ICoreWebView2* view_ = nullptr;
  std::string url_;
  bool fullscreen_ = false;
  WINDOWPLACEMENT before_{};
};

// --- Start at login ---

constexpr const wchar_t* RUN_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
/** Where the Task Manager notes the ones a user turned off there. */
constexpr const wchar_t* APPROVED_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
constexpr const wchar_t* RUN_NAME = L"Sakuya";
/** The Electron versions'. */
constexpr const wchar_t* OLD_RUN_NAME = L"electron.app.Sakuya";

bool hasRunEntry(const wchar_t* name) {
  if (RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, name, RRF_RT_REG_SZ, nullptr, nullptr, nullptr) != ERROR_SUCCESS) return false;
  BYTE state[12]{};
  DWORD size = sizeof state;
  return RegGetValueW(HKEY_CURRENT_USER, APPROVED_KEY, name, RRF_RT_REG_BINARY, nullptr, state, &size) != ERROR_SUCCESS || !(state[0] & 1);
}

}  // namespace

std::unique_ptr<Shell> Shell::create(Options options) { return std::make_unique<WindowsShell>(std::move(options)); }

void openInBrowser(const std::string& url) {
  if (startsWith(url, "http:") || startsWith(url, "https:")) ShellExecuteW(nullptr, L"open", wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

bool claimInstance(const std::string&, i64 waitMs) {
  // It goes with the process, however that ends.
  HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\SakuyaDesktop");
  const DWORD got = WaitForSingleObject(mutex, DWORD(waitMs));
  if (got == WAIT_OBJECT_0 || got == WAIT_ABANDONED) return true;
  if (HWND other = FindWindowW(HOST_CLASS, nullptr)) {
    DWORD process = 0;
    GetWindowThreadProcessId(other, &process);
    AllowSetForegroundWindow(process);
    PostMessageW(other, WM_OPEN, 0, 0);
  }
  return false;
}

bool canStartAtLogin() { return true; }
bool startsAtLogin() { return hasRunEntry(RUN_NAME) || hasRunEntry(OLD_RUN_NAME); }
void setStartAtLogin(bool on) {
  for (const wchar_t* name : {RUN_NAME, OLD_RUN_NAME}) {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN_KEY, name);
    RegDeleteKeyValueW(HKEY_CURRENT_USER, APPROVED_KEY, name);
  }
  if (!on) return;
  const std::wstring command = L"\"" + wide(executablePath()) + L"\" --hidden";
  RegSetKeyValueW(HKEY_CURRENT_USER, RUN_KEY, RUN_NAME, REG_SZ, command.c_str(), DWORD((command.size() + 1) * sizeof(wchar_t)));
}

bool canUpdate() { return exists(joinPath(dirname(executablePath()), "Uninstall Sakuya.exe")); }
std::string feedFile() { return "latest.yml"; }

void installUpdate(const std::string& file, bool restart) {
  // The arguments electron-builder's installer takes for an update. It waits for us to be gone.
  const auto result = reinterpret_cast<INT_PTR>(
      ShellExecuteW(nullptr, L"open", wide(file).c_str(), restart ? L"--updated /S --force-run" : L"--updated /S", nullptr, SW_SHOWNORMAL));
  if (result <= 32) throw std::runtime_error("The installer did not start (error " + std::to_string(result) + ")");
}

}  // namespace sakuya::desktop
