#pragma once

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace sunset {

class Window {
public:
    Window();
    ~Window();

    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    // `fullscreen` opens the window in borderless fullscreen on the primary
    // monitor (true fullscreen, no title bar / taskbar). The player can toggle
    // it at runtime with Window::toggle_fullscreen(); see below.
    bool create(const std::wstring& title, int width, int height,
                bool fullscreen = false);
    void destroy();
    void show(int nCmdShow = 1);
    void poll_events();

    // ---- Fullscreen (author-config + player F11 toggle) --------------------
    // Borderless fullscreen: the window is re-styled as a frameless popup that
    // covers the entire primary monitor at its native resolution, and the
    // swap chain is resized to match (handled by the host's main loop). Leaving
    // fullscreen restores the previously-saved windowed style + rect, so the
    // author's `window.width/height` is honored again.
    void toggle_fullscreen();        // flip between fullscreen and windowed
    void set_fullscreen(bool on);    // explicit set (no-op if already in state)
    bool is_fullscreen() const;      // current state

    int  width()  const;
    int  height() const;
    bool should_close() const;

#ifdef _WIN32
    HWND native_handle() const;
#endif

    // Platform-only setters used by the WndProc.
    void set_should_close(bool v);
    void set_size(int w, int h);

    // Key input (Phase 3): WM_KEYDOWN virtual-key codes accumulate in a queue.
    void on_key(int vk);

    // True if `vk` has been pressed since the last clear_keys().
    bool key_pressed(int vk) const;
    void clear_keys();

    // Mouse input (Phase 5): WM_LBUTTONDOWN / WM_RBUTTONDOWN client
    // coordinates accumulate in separate queues (client pixels — the window
    // is per-monitor DPI aware).
    void on_click(int x, int y);
    void on_right_click(int x, int y);

    // Consume the oldest buffered click, if any. Returns false when empty.
    bool pop_click(int& out_x, int& out_y);
    bool pop_right_click(int& out_x, int& out_y);
    void clear_clicks();

    // Last known mouse position (client pixels), updated on every WM_MOUSEMOVE.
    // Used for hover-style UI (e.g. the main-page cursor follows the pointer).
    void on_mouse_move(int x, int y);
    int  mouse_x() const;
    int  mouse_y() const;

    // True while the left mouse button is held (for drag interactions such as
    // the settings sliders). Updated by WM_LBUTTONDOWN / WM_LBUTTONUP.
    bool is_mouse_down() const;
    void on_button_down();   // called from WM_LBUTTONDOWN
    void on_button_up();     // called from WM_LBUTTONUP

    // Mouse wheel (Phase 7+: Settings overlay scroll). WM_MOUSEWHEEL deltas
    // accumulate as signed notch counts (±1 per message, regardless of the
    // WHEEL_DELTA magnitude high-res wheels send). consume_wheel() atomically
    // returns the accumulated count since the last call and resets to 0. The
    // runtime adds it to the list cursor (whose own clamp keeps the selected
    // row visible, so the wheel also drives scroll for free).
    void on_wheel(int notch);
    int  consume_wheel();

    // ---- DPI (Phase D: DPI-adaptive UI) -----------------------------------
    // A logical design size at 96 DPI maps to device pixels through these so
    // the window appears at its intended *physical* size on any monitor. The
    // runtime's ui_scale (= backbuffer height / 720) then keeps text and UI at
    // a constant physical size. At 96 DPI (100%) both are identity, so prior
    // behavior is unchanged.
    static float dpi_scale(int dpi) { return static_cast<float>(dpi) / 96.0f; }
    static int   scale_dimension(int logical, int dpi) {
        // integer round to nearest: (logical*dpi + 48) / 96  (48 == half of 96)
        return static_cast<int>((static_cast<long long>(logical) * dpi + 48) / 96);
    }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    // Internal fullscreen transitions (use the saved windowed style/rect).
    void enter_fullscreen();
    void exit_fullscreen();
};

}  // namespace sunset
