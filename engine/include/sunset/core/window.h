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

    bool create(const std::wstring& title, int width, int height);
    void destroy();
    void show(int nCmdShow = 1);
    void poll_events();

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

    // Mouse input (Phase 5): WM_LBUTTONDOWN client coordinates accumulate in
    // a queue (client pixels — the window is per-monitor DPI aware).
    void on_click(int x, int y);

    // Consume the oldest buffered click, if any. Returns false when empty.
    bool pop_click(int& out_x, int& out_y);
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
};

}  // namespace sunset
