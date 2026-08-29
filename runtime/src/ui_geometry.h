// ui_geometry.h — screen-space hit-testing shared by the runtime input
// handling and the unit tests. The rectangles here MUST mirror draw_scene()
// in runtime/src/main.cpp exactly, or clicks will not match what the user
// sees.
//
// Layout contract (window of w x h), MUST mirror draw_scene() in
// runtime/src/main.cpp exactly, or clicks will not match what the user sees.
//   dialogue box : [w*0.07, h*0.64] .. +[w*0.86, h*0.30]  (drawn EMPTY during a menu)
//   menu buttons : centered vertical stack on the scene (not in the box):
//       btn_w = w*0.46 ; btn_h = 58*F ; gap = 20*F
//       prompt_h = has_prompt ? 44*F : 0
//       stack_h = prompt_h + n*btn_h + (n-1)*gap ; start_y = (h - stack_h)/2
//       button i rect: x in [btn_x, btn_x+btn_w],
//                      y in [start_y + prompt_h + i*(btn_h+gap), +btn_h]
//       btn_x = (w - btn_w)/2 ; F = ui_scale (1.0 at the 720p design baseline)
//
//   main page buttons (runtime/src/main.cpp::draw_main_page, TEXT UI):
//       btn_h = 56*F ; gap = 20*F
//       stack_h = n*btn_h + (n-1)*gap ; start_y = (h - stack_h)/2
//       button i y in [start_y + i*(btn_h+gap), +btn_h]
//       hit band x in [w*0.10, w*0.90] (covers left/center/right text)
//       When the stack would exceed 78% of the screen height (many buttons),
//       btn_h/gap are uniformly scaled down so everything fits — see
//       main_page_layout(). F = ui_scale (1.0 at the 720p design baseline)
//       min_y = bottom of the title block (mp_min_y): start_y is clamped to
//       max(min_y, centred) so the stack never overlaps the title on short
//       windows; centred position is kept when there is room for it.
#pragma once

#include <algorithm>
#include <string>
#include <vector>

namespace sunset_runtime {

// Returns the index of the menu button hit by (mx, my), or -1 if the click
// landed outside every button. `choices.size()` is the current menu's option
// count. `ui_scale` is the dynamic UI scale (see draw_scene / Phase 7.5);
// `has_prompt` must match whether draw_scene drew a prompt line above the
// stack (it shifts the whole stack down by prompt_h).
inline int menu_option_at(const std::vector<std::string>& choices,
                          int mx, int my, int w, int h,
                          float ui_scale = 1.0f,
                          bool has_prompt = false) {
    const float F = ui_scale;
    const float btn_w   = static_cast<float>(w) * 0.46f;
    const float btn_h   = 58.0f * F;
    const float gap     = 20.0f * F;
    const float prompt_h = has_prompt ? 44.0f * F : 0.0f;
    const float n = static_cast<float>(choices.size());
    const float stack_h = prompt_h + n * btn_h + (n > 1.0f ? (n - 1.0f) * gap : 0.0f);
    const float start_y = (static_cast<float>(h) - stack_h) / 2.0f;
    const float btn_x   = (static_cast<float>(w) - btn_w) / 2.0f;
    for (size_t i = 0; i < choices.size(); ++i) {
        const float by = start_y + prompt_h + static_cast<float>(i) * (btn_h + gap);
        if (mx >= btn_x && mx <= btn_x + btn_w && my >= by && my <= by + btn_h) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

// True when (mx, my) falls inside the dialogue box.
inline bool dialogue_box_hit(int mx, int my, int w, int h) {
    const float bx = static_cast<float>(w) * 0.07f;
    const float by = static_cast<float>(h) * 0.64f;
    const float bw = static_cast<float>(w) * 0.86f;
    const float bh = static_cast<float>(h) * 0.30f;
    return mx >= bx && mx <= bx + bw && my >= by && my <= by + bh;
}

// ---------------------------------------------------------------------------
// Main-page buttons (runtime/src/main.cpp::draw_main_page).
// Geometry-only view of a button: only `align` affects hit-testing. 0 = left,
// 1 = center (default — "测试时以中间为准"), 2 = right.
// ---------------------------------------------------------------------------
struct MainPageButtonGeo {
    int align = 1;
};

// Single source of truth for the main-page menu layout. BOTH draw_main_page()
// and main_page_button_at() must use this so what the user sees matches what
// the clicks hit. When the button stack would exceed 78% of the screen
// height, btn_h/gap are uniformly scaled down so every entry stays on screen.
struct MainPageLayout {
    float btn_h   = 56.0f;   // entry height
    float gap     = 20.0f;   // gap between entries
    float start_y = 0.0f;    // y of the first entry's top
};

inline MainPageLayout main_page_layout(int n, int h, float ui_scale = 1.0f,
                                      float min_y = 0.0f) {
    const float F = ui_scale;
    MainPageLayout L;
    L.btn_h = 56.0f * F;
    L.gap   = 20.0f * F;
    if (n <= 0) { L.start_y = min_y; return L; }
    // The stack may use up to 78% of the screen height, but never more than
    // the space below the title (h - min_y), so shrink-to-fit never spills
    // off the bottom edge even with a tall title and many buttons.
    const float avail = std::min(static_cast<float>(h) * 0.78f,
                                 std::max(0.0f, static_cast<float>(h) - min_y));
    float stack_h = static_cast<float>(n) * L.btn_h +
                    (n > 1 ? static_cast<float>(n - 1) * L.gap : 0.0f);
    if (stack_h > avail) {
        const float scale = avail / stack_h;   // uniform shrink to fit
        L.btn_h *= scale;
        L.gap   *= scale;
        stack_h = static_cast<float>(n) * L.btn_h +
                  (n > 1 ? static_cast<float>(n - 1) * L.gap : 0.0f);
    }
    L.start_y = std::max(min_y, (static_cast<float>(h) - stack_h) / 2.0f);
    return L;
}

// Returns the index of the main-page button hit by (mx, my), or -1 if the
// click landed outside every button. `ui_scale` is the dynamic UI scale
// (see draw_main_page / Phase 7.5).
inline int main_page_button_at(const std::vector<MainPageButtonGeo>& btns,
                               int mx, int my, int w, int h,
                               float ui_scale = 1.0f, float min_y = 0.0f) {
    const float hit_x0 = static_cast<float>(w) * 0.10f;
    const float hit_x1 = static_cast<float>(w) * 0.90f;
    const int n = static_cast<int>(btns.size());
    if (n == 0) return -1;
    const MainPageLayout L = main_page_layout(n, h, ui_scale, min_y);
    for (int i = 0; i < n; ++i) {
        const float by = L.start_y + static_cast<float>(i) * (L.btn_h + L.gap);
        if (mx >= hit_x0 && mx <= hit_x1 && my >= by && my <= by + L.btn_h) {
            return i;
        }
    }
    return -1;
}

// ---------------------------------------------------------------------------
// Load/save slot grid (runtime/src/main.cpp::draw_slot_grid).
// Ren'Py-style paginated file picker: kSlotCols columns x kSlotRows rows =
// kSlotsPerPage cards per page; the total capacity is kSlotTotal. Both the
// draw function and the hit-tests below MUST use slot_grid_geo() / the rect
// helpers so clicks land on the card the user sees. A cursor is a GLOBAL slot
// index (0..kSlotTotal-1); the page is cursor / kSlotsPerPage and the local
// card index is cursor % kSlotsPerPage.
// ---------------------------------------------------------------------------
constexpr int kSlotCols     = 2;                        // 纵二 (columns)
constexpr int kSlotRows     = 3;                        // 长三 (rows)
constexpr int kSlotsPerPage = kSlotCols * kSlotRows;    // 6 per page
constexpr int kSlotTotal    = 9;                        // total slots (2 pages: 6 + 3)
                                                         // MUST match persist's slot range (1..9).

struct SlotGridGeo {
    float x0 = 0, y0 = 0;        // top-left of the grid block
    float grid_w = 0, grid_h = 0;
    float card_w = 0, card_h = 0;
    float gap_x = 0, gap_y = 0;
    int   cols = kSlotCols, rows = kSlotRows;
};

// Single source of truth for the grid block. Mirrors draw_slot_grid().
// Geometry is proportional to w/h (fixed fractions), so ui_scale is accepted
// for API symmetry but does not change the layout.
inline SlotGridGeo slot_grid_geo(int w, int h, float ui_scale = 1.0f, float left_inset = 0.0f) {
    (void)ui_scale;
    SlotGridGeo G;
    G.cols = kSlotCols;
    G.rows = kSlotRows;
    const float top     = static_cast<float>(h) * 0.20f;  // grid top (below title)
    const float bottom  = static_cast<float>(h) * 0.84f;  // grid bottom (above page nav)
    const float margin_x = static_cast<float>(w) * 0.08f;
    G.x0 = left_inset + margin_x;          // reserve left_inset (side tab bar) on the left
    G.y0 = top;
    G.grid_w = static_cast<float>(w) - 2.0f * margin_x - left_inset;
    G.grid_h = bottom - top;
    G.gap_x  = G.grid_w * 0.05f;
    G.gap_y  = G.grid_h * 0.06f;
    G.card_w = (G.grid_w - (G.cols - 1) * G.gap_x) / G.cols;
    G.card_h = (G.grid_h - (G.rows - 1) * G.gap_y) / G.rows;
    return G;
}

// Top-left of the card at grid row r (0..rows-1), column c (0..cols-1).
inline void slot_card_rect(const SlotGridGeo& G, int r, int c, float& x, float& y) {
    x = G.x0 + c * (G.card_w + G.gap_x);
    y = G.y0 + r * (G.card_h + G.gap_y);
}

// Returns the LOCAL card index (0..kSlotsPerPage-1) on `page` under (mx,my),
// or -1 if the pointer is outside every card. The caller turns it into a
// global slot index: global = page*kSlotsPerPage + local (then bounds-checks
// against kSlotTotal). MUST mirror draw_slot_grid()'s card rectangles.
inline int load_slot_grid_at(int mx, int my, int w, int h, float ui_scale, int page,
                             float left_inset = 0.0f) {
    (void)page;  // returns the LOCAL card index; the caller maps it via page
    const SlotGridGeo G = slot_grid_geo(w, h, ui_scale, left_inset);
    for (int r = 0; r < G.rows; ++r) {
        for (int c = 0; c < G.cols; ++c) {
            float x, y;
            slot_card_rect(G, r, c, x, y);
            if (mx >= x && mx <= x + G.card_w && my >= y && my <= y + G.card_h) {
                return r * G.cols + c;
            }
        }
    }
    return -1;
}

// Prev/next page button rectangles — shared by draw + hit-test so they agree.
// `prev`/`next` carry an `enabled` flag (false at the first/last page).
struct SlotNavRect { float x = 0, y = 0, w = 0, h = 0; bool enabled = false; };
inline void slot_page_nav_rects(int w, int h, float ui_scale, int page, int total,
                                SlotNavRect& prev, SlotNavRect& next,
                                float left_inset = 0.0f) {
    const int pages = (total + kSlotsPerPage - 1) / kSlotsPerPage;
    const float F = ui_scale;
    const float btn_w = 150.0f * F;
    const float btn_h = 38.0f * F;
    const float by    = static_cast<float>(h) * 0.90f - btn_h / 2.0f;
    const float cx    = left_inset + (static_cast<float>(w) - left_inset) * 0.5f;
    const float gap   = 44.0f * F;
    prev.x = cx - gap - btn_w; prev.y = by; prev.w = btn_w; prev.h = btn_h;
    next.x = cx + gap;         next.y = by; next.w = btn_w; next.h = btn_h;
    prev.enabled = (page > 0);
    next.enabled = (page < pages - 1);
}

// Returns 0 = previous page, 1 = next page, -1 = none (also -1 when a single
// page means there is nothing to navigate). MUST mirror slot_page_nav_rects().
inline int slot_page_nav_at(int mx, int my, int w, int h, float ui_scale, int page, int total,
                            float left_inset = 0.0f) {
    SlotNavRect prev, next;
    slot_page_nav_rects(w, h, ui_scale, page, total, prev, next, left_inset);
    if (prev.enabled && mx >= prev.x && mx <= prev.x + prev.w &&
        my >= prev.y && my <= prev.y + prev.h) return 0;
    if (next.enabled && mx >= next.x && mx <= next.x + next.w &&
        my >= next.y && my <= next.y + next.h) return 1;
    return -1;
}

// Keyboard navigation WITHIN a page. Arrows move the highlight across the grid
// (clamped to valid slots on a partial last page); they never cross pages.
// Page changes go through slot_page_nav_at() / PageUp / PageDown. `total` is
// the capacity (kSlotTotal).
inline int slot_grid_nav(int cursor, bool up, bool down, bool left, bool right,
                         int total) {
    if (total <= 0) return 0;
    const int per = kSlotsPerPage;
    const int pages = (total + per - 1) / per;
    const int page = cursor / per;
    const int page_first = page * per;
    const int page_last  = std::min(page_first + per, total) - 1;
    int idx = cursor - page_first;
    if (idx < 0 || idx > page_last - page_first) idx = page_last - page_first;
    int col = idx % kSlotCols, row = idx / kSlotCols;
    if (up && row > 0) row--;
    if (down)  { const int t = (row + 1) * kSlotCols + col + page_first; if (t <= page_last) row++; }
    if (left && col > 0) col--;
    if (right) { const int t = row * kSlotCols + (col + 1) + page_first; if (t <= page_last) col++; }
    (void)pages;
    return page_first + row * kSlotCols + col;
}

// ---------------------------------------------------------------------------
// Shared left side-tab bar (runtime/src/main.cpp::draw_side_tabs).
// A single vertical tab strip on the left edge of the Save / Load / Settings
// overlays so the user can jump directly between them. Tab indices:
//   0 = Save (存档), 1 = Load (读档), 2 = Settings (设置).
// Draw and hit-test MUST share side_tab_geo() / side_tab_at().
// ---------------------------------------------------------------------------
constexpr int kSideTabCount = 3;
inline float side_tab_width(float F) { return 156.0f * F; }

struct SideTabGeo {
    float x = 0, y = 0, w = 0, h = 0, item_h = 0, gap = 0;
    int   n = kSideTabCount;
};

inline SideTabGeo side_tab_geo(int h, float F) {
    SideTabGeo g;
    g.w = side_tab_width(F);
    g.x = 0.0f;
    g.n = kSideTabCount;
    g.gap = 14.0f * F;
    g.item_h = 60.0f * F;
    const float total = g.n * g.item_h + (g.n - 1) * g.gap;
    g.y = (static_cast<float>(h) - total) / 2.0f;
    g.h = total;
    return g;
}

// Returns the tab index (0..kSideTabCount-1) under (mx,my), or -1 if outside
// the strip. MUST mirror draw_side_tabs().
inline int side_tab_at(float mx, float my, int h, float F) {
    const SideTabGeo g = side_tab_geo(h, F);
    if (mx < g.x || mx > g.x + g.w) return -1;
    for (int i = 0; i < g.n; ++i) {
        const float yy = g.y + i * (g.item_h + g.gap);
        if (my >= yy && my <= yy + g.item_h) return i;
    }
    return -1;
}

// ---------------------------------------------------------------------------
// Pause-menu buttons (runtime/src/main.cpp::draw_pause_overlay).
// The pause menu is a centered vertical stack of fixed text buttons drawn in
// the SAME geometry as the main-page menu (shared main_page_layout: btn_h
// 56*F, gap 20*F, shrink-to-fit when overflowing). Button 0 is the topmost;
// hit band spans [w*0.10, w*0.90] exactly like the main page. MUST mirror
// draw_pause_overlay() or a click picks the wrong menu entry.
// ---------------------------------------------------------------------------
inline int pause_button_at(int n, int mx, int my, int w, int h, float ui_scale = 1.0f) {
    const float hit_x0 = static_cast<float>(w) * 0.10f;
    const float hit_x1 = static_cast<float>(w) * 0.90f;
    if (n <= 0) return -1;
    const MainPageLayout L = main_page_layout(n, h, ui_scale);
    for (int i = 0; i < n; ++i) {
        const float by = L.start_y + static_cast<float>(i) * (L.btn_h + L.gap);
        if (mx >= hit_x0 && mx <= hit_x1 && my >= by && my <= by + L.btn_h) {
            return i;
        }
    }
    return -1;
}

}  // namespace sunset_runtime
