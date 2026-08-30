#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace sunset {

// Handles into engine-owned resources. 0 == invalid.
using TextureHandle = std::uint64_t;
using FontHandle    = std::uint64_t;

class FontRenderer;  // attached via set_fonts()

constexpr TextureHandle kInvalidTexture = 0;
constexpr FontHandle    kInvalidFont    = 0;

struct Color {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;

    static Color rgba(float r, float g, float b, float a) { return {r, g, b, a}; }
    static Color rgb(float r, float g, float b)           { return {r, g, b, 1.0f}; }
    static Color hex(std::uint32_t argb);  // 0xFFRRGGBB

    static const Color kWhite;
    static const Color kBlack;
    static const Color kClear;
};

// 9-slice (nine-patch) borders, in source-image pixels.
struct NineSlice {
    int left   = 0;
    int top    = 0;
    int right  = 0;
    int bottom = 0;
};

// Post-process "visual filters" applied to the WHOLE rendered scene as a single
// cosmetic fullscreen pass. They influence ONLY how the art LOOKS — never game
// logic (script branches, menu choices, save/load, read-flags, variables,
// audio, or anything the story depends on). Authors tune the defaults through
// the `assets/style.css` file; players toggle individual effects in Settings.
//   1.0f = neutral / no change for every multiplier.
//   sepia / vignette / scanlines are 0..1 "amount" knobs.
struct VisualFilters {
    float brightness = 1.0f;  // 0..2  (multiplier)
    float contrast   = 1.0f;  // 0..2
    float saturate   = 1.0f;  // 0..2  (1 = original tones; 0 = grayscale)
    float sepia      = 0.0f;  // 0..1 amount
    float vignette   = 0.0f;  // 0..1 amount
    float scanlines  = 0.0f;  // 0..1 amount
    float hue        = 0.0f;  // degrees 0..360 (hue rotation; 0 = unchanged)
    float grayscale  = 0.0f;  // 0..1 amount (extra desaturation on top of saturate)
    float invert     = 0.0f;  // 0..1 amount (colour inversion)
    // True when any knob deviates from neutral — i.e. the post pass is needed.
    bool active() const {
        return brightness != 1.0f || contrast != 1.0f || saturate != 1.0f ||
               sepia > 0.0f || vignette > 0.0f || scanlines > 0.0f ||
               hue != 0.0f || grayscale > 0.0f || invert > 0.0f;
    }
};

class Renderer {
public:
    Renderer();
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // `native_window_handle` is an HWND on Windows.
    bool init(void* native_window_handle, int width, int height, bool vsync);
    void shutdown();

    void begin_frame();
    void end_frame();

    // ---- Textures ---------------------------------------------------------
    // Decode an image file (PNG/JPEG/BMP/TIFF via WIC). Relative paths are
    // resolved against the renderer's resource root (see set_resource_root).
    TextureHandle load_texture(const char* path);

    // Decode an image from memory (Phase 4: resources read from a .vpk).
    TextureHandle load_texture_mem(const void* data, std::size_t size);

    // Upload raw RGBA8 pixels (no copy after return).
    TextureHandle create_texture_rgba(int width, int height, const std::uint8_t* rgba);

    // Update the content of an existing texture from RGBA8 pixels.
    // The texture must have been created with create_texture_rgba() and
    // the new data must match the texture's dimensions.  Used for video
    // frame updates where re-creating a texture each frame is wasteful.
    void update_texture_rgba(TextureHandle tex, const std::uint8_t* rgba);

    void texture_size(TextureHandle tex, int& out_w, int& out_h) const;
    void release_texture(TextureHandle tex);

    void set_resource_root(const char* root_dir);  // for load_texture() relative paths

    // ---- Fonts ------------------------------------------------------------
    // `path_or_family`: absolute path to a TTF/OTF file, or a system font
    // family name (e.g. "Microsoft YaHei"). Empty => "Microsoft YaHei".
    FontHandle load_font(const char* path_or_family, float size_px);

    // ---- Draw -------------------------------------------------------------
    // Coordinate space: pixels, origin top-left, +Y down.

    void draw_rect(float x, float y, float w, float h, const Color& c);

    // Legacy 4-arg form (tint = opaque white).
    void draw_texture(TextureHandle tex, float x, float y, float w, float h);
    // Tinted form. w/h <= 0 => use the texture's native size.
    void draw_texture(TextureHandle tex, float x, float y, float w, float h, const Color& tint);
    void draw_texture_rot(TextureHandle tex, float x, float y, float w, float h,
                          float angle_deg, const Color& tint = Color::kWhite);

    // 9-slice UI primitive: stretches the middle areas, keeps corners fixed.
    void draw_nine_slice(TextureHandle tex, float x, float y, float w, float h,
                         const NineSlice& ns, const Color& tint = Color::kWhite);

    // Legacy 4-arg form (renders at the font's loaded size, white).
    void draw_text(FontHandle font, const char* text, float x, float y);
    // Sized + tinted. `size` <= 0 => font's loaded size.
    void draw_text(FontHandle font, const char* text, float x, float y,
                   float size, const Color& c = Color::kWhite);
    // Word/character wrapped within `max_width` (<= 0 => no wrap).
    void draw_text_box(FontHandle font, const char* text, float x, float y,
                       float max_width, float size, const Color& c = Color::kWhite);

    // Phase 5: SDF (Signed Distance Field) text rendering.
    // Renders text using the SDF font atlas with a smooth step for crisp
    // edges at any scale. `size` <= 0 => font's loaded size.
    FontHandle load_font_sdf(const char* path_or_family, float size_px, float spread = 2.0f);
    void draw_text_sdf(FontHandle font, const char* text, float x, float y,
                       float size, const Color& c = Color::kWhite);
    void draw_text_sdf_box(FontHandle font, const char* text, float x, float y,
                           float max_width, float size, const Color& c = Color::kWhite);

    // Measure text without drawing (pixel width of the first line / all lines).
    float text_width(FontHandle font, const char* text, float size) const;
    float text_height(FontHandle font, const char* text, float max_width, float size) const;

    // ---- Frame control ----------------------------------------------------
    void resize(int width, int height);
    int  width()  const;
    int  height() const;

    void set_clear_color(const Color& c);

    // Saturation / "grayscale" control, expressed as a single signed byte.
    //   0      ->素材原本的色调（不变）
    //   negative-> 去饱和，越负越接近灰度（最小 -128 = 纯灰度）
    //   positive-> 加饱和，越正越鲜艳（最大 +127 ≈ 2× 饱和度）
    // Stored as int8_t (-128..127). Applied as a fullscreen post-process.
    // Kept for backward compatibility — it is a thin wrapper over
    // set_visual_filters() that only touches the `saturate` member.
    void set_grayscale(int8_t v);
    int8_t grayscale() const;

    // Full visual-filter stack (brightness / contrast / saturate / sepia /
    // vignette / scanlines). Supersedes set_grayscale(); purely cosmetic. When
    // nothing is active the scene is presented untouched (no offscreen copy,
    // no extra pass — zero cost).
    void set_visual_filters(const VisualFilters& vf);
    VisualFilters visual_filters() const;

    // Attach the font service used by draw_text*(). Called by Application
    // right after init; optional (text drawing is a no-op without it).
    void set_fonts(FontRenderer* fonts);

    // Read back the last presented frame as RGBA8 (row-major, top-left origin).
    // Used for verification / screenshots. Returns false if no frame yet.
    bool capture_frame(std::vector<std::uint8_t>& out_rgba);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sunset
