// The window is plain Win32 around WebView2, the browser engine that comes with Windows 11 and most of
// Windows 10. Where it is missing the app installs it, and if that fails the page opens in the browser and the
// tray icon is all there is of the app.
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <WebView2.h>

#include <atomic>
#include <map>
#include <mutex>
#include <thread>

#include "core/paths.hpp"
#include "core/process.hpp"
#include "platform.hpp"
#include "resource.h"

namespace sakuya::desktop {
namespace {

/** Microsoft's installer of WebView2, 2 MB. It gets the rest itself, for this user alone if need be. */
constexpr const char* RUNTIME_URL = "https://go.microsoft.com/fwlink/p/?LinkId=2124703";

constexpr const wchar_t* HOST_CLASS = L"SakuyaDesktopHost";
constexpr const wchar_t* WINDOW_CLASS = L"SakuyaDesktopWindow";
constexpr const wchar_t* APP_ID = L"io.github.rene-roid.sakuya";  // as in the installer's shortcuts
constexpr UINT WM_OPEN = WM_APP + 1, WM_TASKS = WM_APP + 2, WM_TRAY = WM_APP + 3;
constexpr UINT FIRST_COMMAND = 0x100;
constexpr COLORREF BACKGROUND = RGB(9, 9, 11);  // the page's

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
      c.hbrBackground = CreateSolidBrush(BACKGROUND);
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

  WindowState windowState() override { return {.maximized = window_ && IsZoomed(window_), .fullscreen = fullscreen_}; }
  void minimize() override { ShowWindow(window_, SW_MINIMIZE); }
  void toggleMaximize() override { ShowWindow(window_, IsZoomed(window_) ? SW_RESTORE : SW_MAXIMIZE); }
  void hide() override { ShowWindow(window_, SW_HIDE); }
  void drag() override { pressFrame(HTCAPTION); }
  void resizeTop() override { pressFrame(HTTOP); }

  void showError(const std::string& title, const std::string& message) override {
    MessageBoxW(window_, wide(message).c_str(), wide(title).c_str(), MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
  }

 private:
  LRESULT onMessage(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == taskbarCreated_) addTrayIcon();
    switch (message) {
      case WM_OPEN:
        o_.onOpen(w != 0);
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
        if (LOWORD(l) == WM_LBUTTONUP) o_.onOpen(false);
        if (LOWORD(l) == WM_RBUTTONUP) showTrayMenu();
        return 0;
      case WM_COMMAND:
        if (const UINT id = LOWORD(w); id >= FIRST_COMMAND && id < FIRST_COMMAND + items_.size()) {
          const auto click = items_[id - FIRST_COMMAND].click;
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
        case WM_PAINT:
          paint();
          return 0;
        case WM_NCCALCSIZE: {
          // The frame without its title bar: Windows still gives it the shadow, the other three edges to
          // resize by, and snapping.
          if (!w || fullscreen_) break;
          RECT& area = reinterpret_cast<NCCALCSIZE_PARAMS*>(l)->rgrc[0];
          const LONG top = area.top;
          DefWindowProcW(window, message, w, l);
          area.top = top;
          // A maximized window reaches past the screen by its frame.
          const UINT dpi = GetDpiForWindow(window);
          if (IsZoomed(window)) area.top += GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
          return 0;
        }
        case WM_GETMINMAXINFO: {
          const int dpi = int(GetDpiForWindow(window));
          reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = {MulDiv(420, dpi, 96), MulDiv(360, dpi, 96)};
          return 0;
        }
        case WM_SIZE:
          fitView();
          if (w != SIZE_MINIMIZED) o_.onWindowState(windowState());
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
      AppendMenuW(menu, flags, FIRST_COMMAND + n, wide(replaceAll(item.label, "&", "&&")).c_str());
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

  // --- Window ---

  void makeWindow(const std::string& url) {
    url_ = url;
    const int dpi = int(GetDpiForSystem());
    window_ = CreateWindowExW(0, WINDOW_CLASS, wide(o_.title).c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, MulDiv(1400, dpi, 96),
                              MulDiv(900, dpi, 96), nullptr, nullptr, GetModuleHandleW(nullptr), this);
    // Its size was worked out before `window_` was known, so with a title bar.
    SetWindowPos(window_, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    const BOOL dark = TRUE;  // as the page always is, so the thin border matches
    DwmSetWindowAttribute(window_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    makeDirs(o_.storageDir);
    startView();
  }

  void startView() {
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
    if (why == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) && !std::exchange(triedRuntime_, true)) return installRuntime();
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

  void installRuntime() {
    o_.log("[desktop] this system has no WebView2; installing it");
    installing_ = true;
    InvalidateRect(window_, nullptr, TRUE);
    std::thread([this] {
      std::string error;
      try {
        const std::string file = joinPath(o_.storageDir, "MicrosoftEdgeWebview2Setup.exe");
        for (const auto& [program, args] : {std::pair<std::string, std::vector<std::string>>{
                                                "curl", {"--fail", "--location", "--silent", "--show-error", "--proto", "=https", "--output", file, RUNTIME_URL}},
                                            {file, {"/silent", "/install"}}})
          if (const auto result = runProgram(program, args); result.code)
            throw std::runtime_error(program + " exited with " + std::to_string(result.code) + " " + trim(result.err));
        removeFile(file);
      } catch (const std::exception& err) {
        error = err.what();
      }
      post([this, error] {
        installing_ = false;
        InvalidateRect(window_, nullptr, TRUE);
        if (!error.empty()) o_.log("[desktop] installing WebView2 failed: " + error);
        startView();
      });
    }).detach();
  }

  void paint() {
    PAINTSTRUCT area;
    HDC canvas = BeginPaint(window_, &area);
    if (installing_) {
      RECT bounds;
      GetClientRect(window_, &bounds);
      HFONT font = CreateFontW(-MulDiv(15, int(GetDpiForWindow(window_)), 96), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
      const auto before = SelectObject(canvas, font);
      SetBkMode(canvas, TRANSPARENT);
      SetTextColor(canvas, RGB(161, 161, 170));
      DrawTextW(canvas, L"Getting Sakuya ready. This happens once and takes about a minute.", -1, &bounds, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      DeleteObject(SelectObject(canvas, before));
    }
    EndPaint(window_, &area);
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
    // White otherwise, until the page is there.
    ICoreWebView2Controller2* controller = nullptr;
    if (SUCCEEDED(controller_->QueryInterface(IID_ICoreWebView2Controller2, reinterpret_cast<void**>(&controller)))) {
      controller->put_DefaultBackgroundColor({255, GetRValue(BACKGROUND), GetGValue(BACKGROUND), GetBValue(BACKGROUND)});
      controller->Release();
    }
    fitView();
    controller_->put_IsVisible(TRUE);
    view_->Navigate(wide(url_).c_str());
    controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
  }

  /** As if the pointer, whose button went down in the page, had pressed that part of the frame. */
  void pressFrame(WPARAM part) {
    // Let go by now: the window would stick to the pointer.
    if (!(GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000)) return;
    POINT at;
    GetCursorPos(&at);
    ReleaseCapture();
    PostMessageW(window_, WM_NCLBUTTONDOWN, part, MAKELPARAM(at.x, at.y));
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
  bool fullscreen_ = false, installing_ = false, triedRuntime_ = false;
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

const bool PAGE_COVERS_TOP_EDGE = true;

void openInBrowser(const std::string& url) {
  if (startsWith(url, "http:") || startsWith(url, "https:")) ShellExecuteW(nullptr, L"open", wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

bool claimInstance(const std::string&, i64 waitMs, bool browser) {
  // It goes with the process, however that ends.
  HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\SakuyaDesktop");
  const DWORD got = WaitForSingleObject(mutex, DWORD(waitMs));
  if (got == WAIT_OBJECT_0 || got == WAIT_ABANDONED) return true;
  if (HWND other = FindWindowW(HOST_CLASS, nullptr)) {
    DWORD process = 0;
    GetWindowThreadProcessId(other, &process);
    AllowSetForegroundWindow(process);
    PostMessageW(other, WM_OPEN, browser, 0);
  }
  return false;
}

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
