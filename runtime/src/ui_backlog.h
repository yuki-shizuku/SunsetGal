// ui_backlog.h — player dialogue-history ring buffer (Phase G2 player freedom).
//
// Every line the player actually sees (a text line or a menu) is snapshotted
// into a Backlog: the step index, the choice path in effect at that moment,
// and the displayed speaker/text. The runtime draws the history overlay from
// this buffer and, when the player picks an entry, re-enters the story at that
// step via ScriptHost::replay_to(step, choices) — the same deterministic
// mechanism save/load uses, so the background / sprites / choices all
// reconstruct exactly.
//
// Header-only + namespaced so the unit tests can exercise it exactly like
// ui_strings.h / ui_geometry.h / ui_keys.h.

#pragma once

#include <string>
#include <vector>

namespace sunset_runtime {

struct BacklogEntry {
    int                step    = 0;  // ScriptHost step index of the line
    std::vector<int>   choices;      // choice_path snapshot at that line
    std::string        speaker;      // empty for menu entries
    std::string        line;         // dialogue text, or "prompt [choice]..." for menus
};

// Bounded history of shown lines, oldest..newest. Pushing past the cap drops
// the oldest entry (ring behavior on a std::vector — simple and cache
// friendly for the small cap used here).
struct Backlog {
    std::vector<BacklogEntry> entries;
    size_t                    max_entries = 300;

    void push(const BacklogEntry& e) {
        if (entries.size() >= max_entries) entries.erase(entries.begin());
        entries.push_back(e);
    }
    void clear() { entries.clear(); }
    size_t size() const { return entries.size(); }
    bool   empty() const { return entries.empty(); }

    // Null-safe indexed access; returns nullptr for out-of-range / empty.
    const BacklogEntry* at(size_t i) const {
        return (i < entries.size()) ? &entries[i] : nullptr;
    }
    const BacklogEntry* last() const {
        return entries.empty() ? nullptr : &entries.back();
    }
};

// Clamp a cursor into [0, n-1] (0 when n == 0). Pure, unit-testable.
inline size_t backlog_clamp(size_t n, size_t cur) {
    if (n == 0) return 0;
    return cur < n ? cur : n - 1;
}

// Move a cursor by a signed delta, clamped to the ends (no wrap-around).
inline size_t backlog_move(size_t n, size_t cur, int delta) {
    if (n == 0) return 0;
    long c = static_cast<long>(cur) + delta;
    if (c < 0) c = 0;
    if (c >= static_cast<long>(n)) c = static_cast<long>(n) - 1;
    return static_cast<size_t>(c);
}

// Compute the start index of a `visible`-row scroll window so that `cursor`
// stays on screen: the window end hugs the cursor (clamped to the buffer).
// Pure, unit-testable — the overlay draw uses this instead of ad-hoc math.
inline size_t backlog_window_start(size_t n, size_t cursor, size_t visible) {
    if (n == 0 || visible == 0 || n <= visible) return 0;
    size_t wend = cursor + 1;
    if (wend < visible) wend = visible;
    if (wend > n) wend = n;
    return wend - visible;
}

}  // namespace sunset_runtime
