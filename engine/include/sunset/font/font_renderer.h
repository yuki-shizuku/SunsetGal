#pragma once

#include <cstdint>
#include <memory>

#include "sunset/render/renderer.h"  // FontHandle / kInvalidFont (single source)

namespace sunset {

// ============================================================================
// Tunable font-rendering constants — edit these to change text quality.
// (Kept here so they are reachable from both the engine and the runtime.)
// ============================================================================

// Supersampling factor for glyph rasterization. Each glyph is rasterized at
// kFontSupersample× its nominal size into the atlas, then drawn at the nominal
// size (linear-downsampled). Higher = crisper glyphs at any on-screen size and
// the single biggest lever against "pixelated / low-res text".
//   4 = sharp quality (default; ~1.8× atlas memory per glyph vs 3×).
inline constexpr float kFontSupersample = 4.0f;

// Edge length (px) of each per-font alpha atlas. Must stay a power of two.
// Larger = more glyphs per atlas (fewer atlas switches) but more GPU memory.
inline constexpr int kFontAtlasSize = 1024;

// Per-glyph metrics plus its location inside the font's alpha atlas.
// UVs are normalized to [0,1) within a specific atlas texture.
struct GlyphInfo {
    float  u0        = 0.0f;   // atlas UV (left)
    float  v0        = 0.0f;   // atlas UV (top)
    float  u1        = 0.0f;   // atlas UV (right)
    float  v1        = 0.0f;   // atlas UV (bottom)
    int    atlas     = 0;      // which per-font atlas texture this glyph lives in
    int    width     = 0;      // bitmap width  (pixels)
    int    height    = 0;      // bitmap height (pixels)
    int    bearing_x = 0;      // pen offset to bitmap left edge (pixels)
    int    bearing_y = 0;      // baseline offset to bitmap top  (pixels, negative = above)
    int    advance   = 0;      // pen advance (pixels)
    bool   valid     = false;  // glyph exists (missing glyphs fall back to .notdef)
};

// DirectWrite-backed font service: lazy glyph rasterization into per-font
// alpha atlases. The engine renderer uploads the atlas texels as GPU textures
// and samples them when drawing text quads.
class FontRenderer {
public:
    FontRenderer();
    ~FontRenderer();

    FontRenderer(const FontRenderer&) = delete;
    FontRenderer& operator=(const FontRenderer&) = delete;

    bool init();
    void shutdown();

    // `path_or_family`: absolute TTF/OTF path, or a system font family name
    // (e.g. "Microsoft YaHei"). Empty => "Microsoft YaHei".
    // `size_px`: nominal glyph size in pixels (used for metrics + raster).
    // Returns kInvalidFont on failure.
    FontHandle load_font(const char* path_or_family, float size_px);

    // Lazy-rasterize and return metrics for a codepoint (UTF-32).
    GlyphInfo get_glyph(FontHandle font, std::uint32_t codepoint);

    // ---- SDF (Signed Distance Field) font API (Phase 5) ------------------
    // Load a font for SDF rendering. Size_px is the base size; the SDF atlas
    // stores distance values (128 = edge, <128 = outside, >128 = inside).
    FontHandle load_font_sdf(const char* path_or_family, float size_px, float spread = 4.0f);

    // Get glyph info for an SDF font. Returns SDF glyph metrics.
    GlyphInfo get_glyph_sdf(FontHandle font, std::uint32_t codepoint);

    // Check if a font handle refers to an SDF font.
    bool is_sdf_font(FontHandle font) const;

    // ---- Atlas access (consumed by the renderer) --------------------------
    int  atlas_count(FontHandle font) const;
    // `out_w/out_h` = atlas texel size. `dirty` = atlas changed since the last
    // mark_atlas_uploaded(font, index) and therefore needs a GPU re-upload.
    const std::uint8_t* atlas_pixels(FontHandle font, int index,
                                     int& out_w, int& out_h, bool& dirty);
    void mark_atlas_uploaded(FontHandle font, int index);

    // Line height in pixels at the font's loaded size (ascent + descent).
    float line_height(FontHandle font) const;

    // Ascent (baseline-to-top) in pixels at the font's loaded size.
    float ascent(FontHandle font) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sunset
