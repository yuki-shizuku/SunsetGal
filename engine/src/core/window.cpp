#include "sunset/core/window.h"

#include <windowsx.h>
#include <algorithm>
#include <mutex>
#include <unordered_map>

namespace sunset {

namespace {

struct Registry {
    std::mutex                                          mutex;
    std::unordered_map<HWND, Window*>                   by_hwnd;
};

Registry& registry() {
    static Registry r;
    return r;
}

// Effective DPI for a window. Prefer the per-window value (Win10 1607+,
// accounts for the monitor the window sits on); fall back to system DPI.
// Returns 96 when no per-monitor API is available.
int current_dpi(HWND hwnd) {
    if (auto* gdw = reinterpret_cast<UINT(WINAPI*)(HWND)>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"),
                           "GetDpiForWindow"))) {
        const UINT d = gdw(hwnd);
        if (d > 0) return static_cast<int>(d);
    }
    if (auto* gds = reinterpret_cast<UINT(WINAPI*)(void)>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"),
                           "GetDpiForSystem"))) {
        const UINT d = gds();
        if (d > 0) return static_cast<int>(d);
    }
    return USER_DEFAULT_SCREEN_DPI;  // 96
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Window* self = nullptr;
    {
        std::lock_guard<std::mutex> lock(registry().mutex);
        auto it = registry().by_hwnd.find(hwnd);
        if (it != registry().by_hwnd.end()) self = it->second;
    }

    switch (msg) {
        case WM_CLOSE:
            if (self) {
                self->set_should_close(true);
                // Hide the window immediately so the user sees it disappear.
                // Do NOT call DefWindowProcW — it calls DestroyWindow which
                // invalidates the swap chain while the main loop still needs
                // to exit cleanly. The Window::destroy() call in shutdown()
                // handles proper destruction.
                ShowWindow(hwnd, SW_HIDE);
            }
            return 0;

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;

        case WM_SIZE: {
            if (self) self->set_size(static_cast<int>(LOWORD(lp)),
                                     static_cast<int>(HIWORD(lp)));
            return 0;
        }

        case WM_KEYDOWN:
            if (self) self->on_key(static_cast<int>(wp));
            return 0;

        case WM_LBUTTONDOWN:
            if (self) { self->on_button_down(); self->on_click(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); }
            return 0;

        case WM_RBUTTONDOWN:
            if (self) self->on_right_click(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            return 0;

        case WM_LBUTTONUP:
            if (self) self->on_button_up();
            return 0;

        case WM_MOUSEMOVE:
            if (self) self->on_mouse_move(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            return 0;

        case WM_MOUSEWHEEL: {
            // zDelta is a multiple of WHEEL_DELTA (120); high-res / smooth
            // wheels may send fractional values. Normalize to ±1 per notch
            // message — the runtime sees a clean notch count, and a fast
            // wheel burst sums naturally across messages.
            const int z = GET_WHEEL_DELTA_WPARAM(wp);
            const int notch = (z > 0) - (z < 0);   // +1 / 0 / -1
            if (self && notch != 0) self->on_wheel(notch);
            return 0;
        }

        case WM_DPICHANGED: {
            // `lp` is a pointer to the suggested window RECT for the new DPI
            // (device pixels, frame included). Adopting it keeps the *logical*
            // size constant when the window moves between monitors. WM_SIZE
            // then resizes the swap chain and the runtime recomputes ui_scale
            // from the new backbuffer height. At 96 DPI this message never
            // fires, so behavior is unchanged.
            // While in borderless fullscreen we ignore the suggestion and stay
            // pinned to the (possibly new) monitor at native resolution.
            RECT* prc = reinterpret_cast<RECT*>(lp);
            if (self && self->is_fullscreen()) {
                self->set_fullscreen(true);   // re-pin to the monitor at native res
            } else if (self) {
                SetWindowPos(hwnd, nullptr, prc->left, prc->top,
                             prc->right - prc->left, prc->bottom - prc->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            return 0;
        }

        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

}  // namespace

struct Window::Impl {
    HWND         hwnd  = nullptr;
    HINSTANCE    hinst = nullptr;
    std::wstring class_name = L"SunsetGalWindowClass";
    int          width  = 0;
    int          height = 0;
    bool         should_close = false;
    bool         class_registered = false;
    // Fullscreen (borderless) state + the windowed style/rect to restore to.
    bool         fullscreen   = false;
    LONG         saved_style  = 0;
    RECT         saved_rect{0, 0, 0, 0};
    std::vector<int>                    key_queue;    // WM_KEYDOWN vk codes
    std::vector<std::pair<int, int>>    click_queue;  // WM_LBUTTONDOWN (x, y)
    std::vector<std::pair<int, int>>    right_click_queue;  // WM_RBUTTONDOWN (x, y)
    int                                 mouse_x = 0;   // last WM_MOUSEMOVE
    int                                 mouse_y = 0;
    bool                                mouse_down = false;  // left button held
    int                                 wheel_notches = 0;  // signed notches since last consume_wheel()
};

Window::Window()  = default;
Window::~Window() { destroy(); }

bool Window::create(const std::wstring& title, int w, int h, bool fullscreen) {
    impl_ = std::make_unique<Impl>();
    impl_->hinst  = GetModuleHandleW(nullptr);
    impl_->width  = w;
    impl_->height = h;

    // Per-monitor DPI awareness so client pixels == device pixels (Phase 2).
    if (auto* fn = reinterpret_cast<BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT)>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"),
                           "SetProcessDpiAwarenessContext"))) {
        fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    }

    {
        std::lock_guard<std::mutex> lock(registry().mutex);
        if (!impl_->class_registered) {
            WNDCLASSEXW wc{};
            wc.cbSize        = sizeof(wc);
            wc.style         = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
            wc.lpfnWndProc   = wnd_proc;
            wc.hInstance     = impl_->hinst;
            wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
            wc.hbrBackground = reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
            wc.lpszClassName = impl_->class_name.c_str();
            if (!RegisterClassExW(&wc)) {
                return false;
            }
            impl_->class_registered = true;
        }
    }

    DWORD style = WS_OVERLAPPEDWINDOW;
    RECT  rc{0, 0, w, h};
    AdjustWindowRect(&rc, style, FALSE);

    impl_->hwnd = CreateWindowExW(
        0,
        impl_->class_name.c_str(),
        title.c_str(),
        style,
        CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, impl_->hinst, nullptr
    );
    if (!impl_->hwnd) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(registry().mutex);
        registry().by_hwnd[impl_->hwnd] = this;
    }

    // Phase D: open the window at the device-pixel size for this monitor's DPI
    // so it shows at its intended *logical* size (and ui_scale scales text up)
    // on HiDPI displays. At 96 DPI the window is already correct, so this is a
    // no-op. SetWindowPos triggers WM_SIZE, which updates width()/height() to
    // the device size the renderer will track.
    // In fullscreen the window covers the whole monitor at native resolution,
    // so the DPI-scaling step is skipped and enter_fullscreen() positions it.
    if (fullscreen) {
        enter_fullscreen();
    } else {
        const int dpi = current_dpi(impl_->hwnd);
        if (dpi != USER_DEFAULT_SCREEN_DPI) {
            const int cw = Window::scale_dimension(impl_->width, dpi);
            const int ch = Window::scale_dimension(impl_->height, dpi);
            RECT rc{0, 0, cw, ch};
            AdjustWindowRect(&rc, style, FALSE);
            SetWindowPos(impl_->hwnd, nullptr, 0, 0,
                         rc.right - rc.left, rc.bottom - rc.top,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    return true;
}

void Window::destroy() {
    if (!impl_) return;
    if (impl_->hwnd) {
        {
            std::lock_guard<std::mutex> lock(registry().mutex);
            registry().by_hwnd.erase(impl_->hwnd);
        }
        if (IsWindow(impl_->hwnd)) {
            DestroyWindow(impl_->hwnd);
        }
        impl_->hwnd = nullptr;
    }
    impl_.reset();
}

void Window::show(int nCmdShow) {
    if (impl_ && impl_->hwnd) {
        ShowWindow(impl_->hwnd, nCmdShow);
        UpdateWindow(impl_->hwnd);
    }
}

void Window::poll_events() {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

int  Window::width()        const { return impl_ ? impl_->width        : 0; }
int  Window::height()       const { return impl_ ? impl_->height       : 0; }
bool Window::should_close() const { return impl_ && impl_->should_close; }

HWND Window::native_handle() const {
    return impl_ ? impl_->hwnd : nullptr;
}

void Window::set_should_close(bool v) {
    if (impl_) impl_->should_close = v;
}

void Window::set_size(int w, int h) {
    if (!impl_) return;
    impl_->width  = w;
    impl_->height = h;
}

void Window::toggle_fullscreen() {
    if (!impl_) return;
    if (impl_->fullscreen) exit_fullscreen();
    else                   enter_fullscreen();
}

void Window::set_fullscreen(bool on) {
    if (!impl_) return;
    if (on && !impl_->fullscreen)      enter_fullscreen();
    else if (!on && impl_->fullscreen) exit_fullscreen();
}

bool Window::is_fullscreen() const {
    return impl_ && impl_->fullscreen;
}

// Borderless fullscreen: re-style the window as a frameless popup that covers
// the entire primary monitor at its native resolution, remembering the
// windowed style + rect so it can be restored later.
void Window::enter_fullscreen() {
    if (!impl_ || !impl_->hwnd) return;
    impl_->saved_style = GetWindowLongW(impl_->hwnd, GWL_STYLE);
    GetWindowRect(impl_->hwnd, &impl_->saved_rect);
    SetWindowLongW(impl_->hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
    HMONITOR mon = MonitorFromWindow(impl_->hwnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        SetWindowPos(impl_->hwnd, HWND_TOP,
                     mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_NOZORDER | SWP_FRAMECHANGED);
    }
    impl_->fullscreen = true;
}

// Restore the windowed style + rect saved by enter_fullscreen().
void Window::exit_fullscreen() {
    if (!impl_ || !impl_->hwnd) return;
    SetWindowLongW(impl_->hwnd, GWL_STYLE, impl_->saved_style);
    SetWindowPos(impl_->hwnd, nullptr,
                 impl_->saved_rect.left, impl_->saved_rect.top,
                 impl_->saved_rect.right - impl_->saved_rect.left,
                 impl_->saved_rect.bottom - impl_->saved_rect.top,
                 SWP_NOZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    impl_->fullscreen = false;
}

void Window::on_key(int vk) {
    if (impl_) impl_->key_queue.push_back(vk);
}

bool Window::key_pressed(int vk) const {
    if (!impl_) return false;
    return std::find(impl_->key_queue.begin(), impl_->key_queue.end(), vk) !=
           impl_->key_queue.end();
}

void Window::clear_keys() {
    if (impl_) impl_->key_queue.clear();
}

void Window::on_click(int x, int y) {
    if (impl_) impl_->click_queue.emplace_back(x, y);
}

void Window::on_right_click(int x, int y) {
    if (impl_) impl_->right_click_queue.emplace_back(x, y);
}

bool Window::pop_click(int& out_x, int& out_y) {
    if (!impl_ || impl_->click_queue.empty()) return false;
    const auto [x, y] = impl_->click_queue.front();
    impl_->click_queue.erase(impl_->click_queue.begin());
    out_x = x;
    out_y = y;
    return true;
}

bool Window::pop_right_click(int& out_x, int& out_y) {
    if (!impl_ || impl_->right_click_queue.empty()) return false;
    const auto [x, y] = impl_->right_click_queue.front();
    impl_->right_click_queue.erase(impl_->right_click_queue.begin());
    out_x = x;
    out_y = y;
    return true;
}

void Window::clear_clicks() {
    if (impl_) { impl_->click_queue.clear(); impl_->right_click_queue.clear(); }
}

void Window::on_mouse_move(int x, int y) {
    if (impl_) { impl_->mouse_x = x; impl_->mouse_y = y; }
}

int Window::mouse_x() const { return impl_ ? impl_->mouse_x : 0; }
int Window::mouse_y() const { return impl_ ? impl_->mouse_y : 0; }
bool Window::is_mouse_down() const { return impl_ ? impl_->mouse_down : false; }
void Window::on_button_down() { if (impl_) impl_->mouse_down = true; }
void Window::on_button_up()   { if (impl_) impl_->mouse_down = false; }
void Window::on_wheel(int notch) { if (impl_) impl_->wheel_notches += notch; }
int  Window::consume_wheel() {
    if (!impl_) return 0;
    const int n = impl_->wheel_notches;
    impl_->wheel_notches = 0;
    return n;
}

}  // namespace sunset
