// style.h — a tiny, SAFE CSS-subset for cosmetic "art optimization".
//
// IMPORTANT: this module is strictly cosmetic. A StyleSheet influences ONLY
// how the rendered scene LOOKS (post-process filters + dialogue-box colours).
// It MUST NEVER affect game logic — script branches, menu choices, save/load,
// read-flags, variables, audio, or anything the story depends on. The renderer
// is the only consumer.
//
// Supported subset (best-effort; unknown selectors / properties are ignored):
//
//   background {                       /* and `sprites {` — same effect */
//     filter: brightness(1.1) contrast(1.05) saturate(1.2)
//             sepia(0.3) vignette(0.4) scanlines(0.25)
//             hue-rotate(15) grayscale(0.2) invert(0.1);
//   }
//   ui.dialogue {
//     color: #ffffff;                  /* dialogue text colour */
//     box-bg: #10101e;                 /* dialogue box gradient top..bottom */
//     box-border: #5a32a0;             /* dialogue box border glow colour */
//   }

#pragma once

#include <string>
#include "sunset/render/renderer.h"  // VisualFilters, Color

namespace sunset {

// Dialogue-box colour overrides parsed from `ui.dialogue`. Every field is
// opt-in: the renderer keeps its built-in look until a property is set.
struct DialogueStyle {
    bool  text_set      = false;
    Color text           = Color::kWhite;
    bool  box_bg_set     = false;
    Color box_bg         = Color::rgb(0.062f, 0.055f, 0.118f);  // ~#10101e
    bool  box_border_set = false;
    Color box_border     = Color::rgb(0.353f, 0.196f, 0.627f);  // ~#5a32a0
};

// A parsed CSS-subset sheet. Parsing is best-effort and never throws: a bad
// rule only skips itself; `ok()` stays true so callers can't be broken by a
// malformed file. Deliberate — authoring mistakes must never crash the
// runtime, and (again) the sheet can't alter logic even if it parses wrong.
class StyleSheet {
public:
    // Parse CSS-subset text. `out_error` (if non-null) collects the first
    // diagnostic; parsing is best-effort either way and always yields a usable
    // sheet (possibly all-default).
    static StyleSheet parse(const std::string& text, std::string* out_error = nullptr);

    // Post-process filters for the background + sprites (the "art" layer).
    // Identity by default; only properties present in the CSS are overridden.
    const VisualFilters& background_filters() const { return bg_filters_; }

    // Dialogue-box colour overrides (opt-in per field).
    const DialogueStyle& dialogue() const { return dialogue_; }

    // Always true: parsing is best-effort and never fatal.
    bool ok() const { return true; }

private:
    VisualFilters bg_filters_;
    DialogueStyle dialogue_;
};

}  // namespace sunset
