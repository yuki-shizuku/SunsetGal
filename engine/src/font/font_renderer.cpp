// font_renderer.cpp — Phase 2: DirectWrite glyph rasterization + alpha atlases.
//
//   - IDWriteFactory + system font collection (plus TTF/OTF file loading)
//   - Per-font glyph cache; lazy rasterization via IDWriteGlyphRunAnalysis
//   - Grayscale alpha glyphs packed into per-font 1024x1024 atlases
//     (a font grows a new atlas when the current one fills up)
//   - Renderer consumes atlas texels through atlas_pixels()/mark_atlas_uploaded()

#include "sunset/font/font_renderer.h"

#include <dwrite.h>
// DirectWrite glyph rasterization notes:
//   - IDWriteGlyphRunAnalysis::CreateAlphaTexture needs a buffer that is at
//     least as large as GetAlphaTextureBounds. In practice the runtime may
//     pad rows, so we allocate natural_size + rows*4 + 64 to avoid
//     E_INSUFFICIENT_BUFFER (0x8007007A).
//   - We use the standard ClearType pair (NATURAL + CLEARTYPE_3x1) as primary
//     and convert RGB sub-pixels to single-channel alpha. ALIASED 1-bit is
//     the fallback for fonts/runtimes where ClearType fails.
#include "sunset/wrl_compat.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace sunset {

namespace {

// Font atlas size and supersampling factor are defined as public constants in
// sunset/font/font_renderer.h (kFontAtlasSize / kFontSupersample) so they can be
// tuned at the code level. Edit them there.

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

// Heuristic: does the input look like a file path rather than a family name?
bool looks_like_file_path(const std::string& s) {
    if (s.find('\\') != std::string::npos || s.find('/') != std::string::npos)
        return true;
    std::string low;
    low.reserve(s.size());
    for (unsigned char c : s) low.push_back(static_cast<char>(std::tolower(c)));
    return low.ends_with(".ttf") || low.ends_with(".otf") || low.ends_with(".ttc") ||
           low.ends_with(".woff") || low.ends_with(".woff2");
}

}  // namespace

struct FontAtlas {
    std::vector<std::uint8_t> pixels;   // kFontAtlasSize * kFontAtlasSize, alpha-only
    int  next_x     = 0;
    int  next_y     = 0;
    int  row_height = 0;
    bool dirty      = true;             // needs GPU re-upload

    FontAtlas() : pixels(static_cast<size_t>(kFontAtlasSize) * kFontAtlasSize, 0) {}
};

struct Font {
    ComPtr<IDWriteFontFace> face;
    float size_px     = 24.0f;
    float units_per_em = 0.0f;
    float ascent_px   = 0.0f;
    float descent_px  = 0.0f;
    float line_gap_px = 0.0f;
    std::vector<FontAtlas> atlases;
    std::vector<bool> dirty_flags;
    std::unordered_map<std::uint32_t, GlyphInfo> cache;
    bool   sdf   = false;   // Phase 5: SDF (Signed Distance Field) mode
    float  spread = 4.0f;   // SDF spread in pixels

    float line_height() const { return ascent_px + descent_px; }
};

// Brute-force signed distance transform (Phase 5).
// Converts a binary (thresholded) grayscale glyph at src[w*h] into an SDF
// stored in dst[w*h]. Values are normalized: 0 = outside (far), 128 = edge,
// 255 = inside (far). The `spread` parameter controls how far the distance
// propagates (in pixels); distance beyond spread is clamped.
//
// Uses a brute-force O(n²) search for each pixel. For typical glyph sizes
// (< 100×100) this is fast enough (< 1M comparisons) and produces accurate
// Euclidean distance fields — much better quality than the 2-pass
// dead-reckoning approximation for complex CJK characters.
void sdf_from_gray(const std::uint8_t* src, std::uint8_t* dst,
                   int w, int h, float spread,
                   std::uint8_t threshold = 128) {
    const float inv_spread = 1.0f / spread;
    const int n = w * h;

    // Collect inside and outside pixel coordinates.
    struct Point { int x, y; };
    std::vector<Point> inside, outside;
    inside.reserve(static_cast<size_t>(n));
    outside.reserve(static_cast<size_t>(n));
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int idx = y * w + x;
            if (src[idx] >= threshold)
                inside.push_back({x, y});
            else
                outside.push_back({x, y});
        }
    }

    // Compute distance for each pixel: find nearest pixel of opposite type.
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int idx = y * w + x;
            const bool in_pixel = src[idx] >= threshold;
            float min_dist = spread;  // clamp to spread
            const auto& targets = in_pixel ? outside : inside;
            if (targets.empty()) {
                dst[idx] = in_pixel ? 255 : 0;
                continue;
            }
            // Brute-force search over all opposite-type pixels.
            for (const auto& t : targets) {
                const float dx = static_cast<float>(x - t.x);
                const float dy = static_cast<float>(y - t.y);
                const float d = std::sqrt(dx * dx + dy * dy);
                if (d < min_dist) min_dist = d;
            }
            // Signed: positive for inside, negative for outside.
            float d = in_pixel ? min_dist : -min_dist;
            d = std::max(-spread, std::min(spread, d));
            d = d * inv_spread * 0.5f + 0.5f;  // 0..1
            const int v = static_cast<int>(d * 255.0f + 0.5f);
            dst[idx] = static_cast<std::uint8_t>(std::max(0, std::min(255, v)));
        }
    }
}

struct FontRenderer::Impl {
    ComPtr<IDWriteFactory>         factory;
    ComPtr<IDWriteFontCollection>  system_collection;
    std::vector<Font>              fonts;  // FontHandle = index + 1
    bool ready = false;

    // Rasterize a single glyph into the per-font alpha atlas.
    //
    // DirectWrite's IDWriteGlyphRunAnalysis::CreateAlphaTexture is the lowest-
    // dependency way to get anti-aliased glyph coverage. Two texture types are
    // reliably supported:
    //   - DWRITE_TEXTURE_CLEARTYPE_3x1: RGB sub-pixel mask. Bounds are in
    //     pixel units; the returned buffer is width*height*3 bytes, row-major
    //     with stride = width*3. We average R/G/B to a single 8-bit alpha.
    //   - DWRITE_TEXTURE_ALIASED_1x1: 1-bit mask, expanded to 8-bit alpha as a
    //     last-resort fallback for fonts/runtimes where ClearType fails.
    //
    // The original invisible-text bug was caused by misinterpreting the
    // CLEARTYPE_3x1 bounds as sub-pixel units and the row stride as width
    // instead of width*3, which produced 1/3-width, diagonally-sheared glyphs.
    GlyphInfo rasterize_grayscale(Font& font, std::uint32_t cp) {
        GlyphInfo info;
        if (cp > 0x10FFFF) return info;

        UINT16 glyph_index = 0;
        const UINT32 cp32 = cp;
        font.face->GetGlyphIndices(&cp32, 1, &glyph_index);

        DWRITE_GLYPH_METRICS gm{};
        font.face->GetDesignGlyphMetrics(&glyph_index, 1, &gm, FALSE);
        const float scale = font.size_px / font.units_per_em;
        info.advance = static_cast<int>(std::lround(gm.advanceWidth * scale));
        if (glyph_index == 0 && cp != 0xFFFD) {
            info.valid = true;  // missing glyph: advance only
            return info;
        }
        if (gm.advanceWidth == 0 || cp == ' ' || cp == '\t' || cp == 0x3000) {
            info.valid = true;
            return info;
        }

        DWRITE_GLYPH_RUN run{};
        run.fontFace      = font.face.Get();
        run.fontEmSize    = font.size_px;
        run.glyphCount    = 1;
        run.glyphIndices  = &glyph_index;
        // glyphAdvances are in ems, not pixels.
        const float adv_em = gm.advanceWidth / font.units_per_em;
        run.glyphAdvances = &adv_em;
        run.isSideways    = FALSE;
        run.bidiLevel     = 0;

        ComPtr<IDWriteGlyphRunAnalysis> analysis;
        RECT bounds{};

        auto buffer_for_rows = [](int row_bytes, int rows, int channels = 1) -> size_t {
            // Leave a small safety margin so CreateAlphaTexture does not return
            // E_INSUFFICIENT_BUFFER (0x8007007A) on runtimes that pad rows.
            return static_cast<size_t>(row_bytes) * rows * channels + 64;
        };

        // ---- Primary path: ClearType (NATURAL + CLEARTYPE_3x1) ----
        {
            HRESULT hr = factory->CreateGlyphRunAnalysis(
                &run, kFontSupersample, nullptr, DWRITE_RENDERING_MODE_NATURAL,
                DWRITE_MEASURING_MODE_NATURAL,
                0.0f, 0.0f, &analysis);
            if (SUCCEEDED(hr)) {
                hr = analysis->GetAlphaTextureBounds(DWRITE_TEXTURE_CLEARTYPE_3x1, &bounds);
                if (SUCCEEDED(hr)) {
                    const int bw = bounds.right - bounds.left;
                    const int bh = bounds.bottom - bounds.top;
                    if (bw > 0 && bh > 0) {
                        std::vector<BYTE> rgba(buffer_for_rows(bw, bh, 3));
                        hr = analysis->CreateAlphaTexture(
                            DWRITE_TEXTURE_CLEARTYPE_3x1, &bounds,
                            rgba.data(), static_cast<UINT32>(rgba.size()));
                        if (SUCCEEDED(hr)) {
                            std::vector<BYTE> alpha(static_cast<size_t>(bw) * bh);
                            for (int y = 0; y < bh; ++y) {
                                const auto* src_row = rgba.data() +
                                    static_cast<size_t>(y) * bw * 3;
                                for (int x = 0; x < bw; ++x) {
                                    const int c0 = src_row[x * 3 + 0];
                                    const int c1 = src_row[x * 3 + 1];
                                    const int c2 = src_row[x * 3 + 2];
                                    alpha[y * bw + x] =
                                        static_cast<BYTE>((c0 + c1 + c2) / 3);
                                }
                            }
                            GlyphInfo packed = pack_alpha_into_atlas(
                                font, info, alpha.data(), bw, bh, bounds);
                            // Report metrics in nominal (screen) pixels; the
                            // atlas bitmap stays kFontSupersample× denser for crisp downscale.
                            packed.width     = static_cast<int>(std::lround(packed.width     / kFontSupersample));
                            packed.height    = static_cast<int>(std::lround(packed.height    / kFontSupersample));
                            packed.bearing_x = static_cast<int>(std::lround(bounds.left  / kFontSupersample));
                            packed.bearing_y = static_cast<int>(std::lround(bounds.top   / kFontSupersample));
                            return packed;
                        }
                    }
                }
            }
            if (FAILED(hr)) {
                spdlog::debug("[Font] U+{:04X} ClearType analysis failed (0x{:08X})",
                              cp, static_cast<unsigned>(hr));
            }
        }

        // ---- Fallback: ALIASED 1-bit mask expanded to 8-bit alpha ----
        {
            HRESULT hr = factory->CreateGlyphRunAnalysis(
                &run, kFontSupersample, nullptr, DWRITE_RENDERING_MODE_ALIASED,
                DWRITE_MEASURING_MODE_NATURAL,
                0.0f, 0.0f, &analysis);
            if (SUCCEEDED(hr)) {
                hr = analysis->GetAlphaTextureBounds(DWRITE_TEXTURE_ALIASED_1x1, &bounds);
                if (SUCCEEDED(hr)) {
                    const int bw = bounds.right - bounds.left;
                    const int bh = bounds.bottom - bounds.top;
                    if (bw > 0 && bh > 0) {
                        const int src_stride = (bw + 7) / 8;
                        std::vector<BYTE> bits(buffer_for_rows(src_stride, bh));
                        hr = analysis->CreateAlphaTexture(
                            DWRITE_TEXTURE_ALIASED_1x1, &bounds,
                            bits.data(), static_cast<UINT32>(bits.size()));
                        if (SUCCEEDED(hr)) {
                            std::vector<BYTE> alpha(static_cast<size_t>(bw) * bh);
                            for (int y = 0; y < bh; ++y) {
                                const BYTE* src_row = bits.data() +
                                    static_cast<size_t>(y) * src_stride;
                                BYTE* dst_row = alpha.data() +
                                    static_cast<size_t>(y) * bw;
                                for (int x = 0; x < bw; ++x) {
                                    const int byte_idx = x / 8;
                                    const int bit = 7 - (x % 8);
                                    dst_row[x] =
                                        ((src_row[byte_idx] >> bit) & 1) ? 255 : 0;
                                }
                            }
                            GlyphInfo packed = pack_alpha_into_atlas(
                                font, info, alpha.data(), bw, bh, bounds);
                            // Report metrics in nominal (screen) pixels; the
                            // atlas bitmap stays kFontSupersample× denser for crisp downscale.
                            packed.width     = static_cast<int>(std::lround(packed.width     / kFontSupersample));
                            packed.height    = static_cast<int>(std::lround(packed.height    / kFontSupersample));
                            packed.bearing_x = static_cast<int>(std::lround(bounds.left  / kFontSupersample));
                            packed.bearing_y = static_cast<int>(std::lround(bounds.top   / kFontSupersample));
                            return packed;
                        }
                    }
                }
            }
        }

        spdlog::warn("[Font] U+{:04X} could not be rasterized", cp);
        info.valid = true;  // preserve advance; glyph is invisible
        return info;
    }

    // Pack a single-channel alpha buffer into the font atlas.
    GlyphInfo pack_alpha_into_atlas(Font& font, GlyphInfo info,
                                    const BYTE* alpha, int bw, int bh,
                                    RECT bounds) {
        constexpr int kPad = 1;
        FontAtlas* at = &font.atlases.back();
        if (at->next_x + bw + kPad * 2 > kFontAtlasSize) {
            at->next_x = 0;
            at->next_y += at->row_height + kPad * 2;
            at->row_height = 0;
        }
        if (at->next_y + bh + kPad * 2 > kFontAtlasSize) {
            font.atlases.emplace_back();
            font.dirty_flags.push_back(true);
            at = &font.atlases.back();
        }
        const int px = at->next_x + kPad;
        const int py = at->next_y + kPad;
        for (int y = 0; y < bh; ++y) {
            auto* dst_row = at->pixels.data() + static_cast<size_t>(py + y) * kFontAtlasSize + px;
            const auto* src_row = alpha + static_cast<size_t>(y) * bw;
            std::memcpy(dst_row, src_row, static_cast<size_t>(bw));
        }
        const int atlas_idx = static_cast<int>(font.atlases.size()) - 1;
        font.dirty_flags[static_cast<size_t>(atlas_idx)] = true;
        at->next_x += bw + kPad * 2;
        at->row_height = std::max(at->row_height, bh + kPad * 2);

        info.u0 = static_cast<float>(px) / kFontAtlasSize;
        info.v0 = static_cast<float>(py) / kFontAtlasSize;
        info.u1 = static_cast<float>(px + bw) / kFontAtlasSize;
        info.v1 = static_cast<float>(py + bh) / kFontAtlasSize;
        info.atlas     = atlas_idx;
        info.width     = bw;
        info.height    = bh;
        info.bearing_x = bounds.left;
        info.bearing_y = bounds.top;
        info.advance   = info.advance;
        info.valid     = true;
        return info;
    }

    // SDF rasterize: rasterize glyph then convert to SDF.
    GlyphInfo rasterize_sdf(Font& font, std::uint32_t cp) {
        GlyphInfo info = rasterize_grayscale(font, cp);
        if (!info.valid || info.width <= 0 || info.height <= 0) return info;
        FontAtlas& at = font.atlases[static_cast<size_t>(info.atlas)];
        // Locate the glyph in the atlas. Extract using the atlas bitmap's true
        // size (UV delta), which is independent of the (supersample-divided)
        // GlyphInfo.width/height — so SDF stays correct after supersampling.
        const int px = static_cast<int>(info.u0 * kFontAtlasSize + 0.5f);
        const int py = static_cast<int>(info.v0 * kFontAtlasSize + 0.5f);
        const int bw = static_cast<int>(std::lround((info.u1 - info.u0) * kFontAtlasSize));
        const int bh = static_cast<int>(std::lround((info.v1 - info.v0) * kFontAtlasSize));
        // Extract the glyph data from the atlas.
        std::vector<std::uint8_t> glyph_data(static_cast<size_t>(bw) * bh);
        for (int y = 0; y < bh; ++y) {
            const auto* src_row = at.pixels.data() + static_cast<size_t>(py + y) * kFontAtlasSize + px;
            auto* dst_row = glyph_data.data() + static_cast<size_t>(y) * bw;
            std::memcpy(dst_row, src_row, static_cast<size_t>(bw));
        }
        // Compute SDF in-place.
        sdf_from_gray(glyph_data.data(), glyph_data.data(), bw, bh, font.spread);
        // Write back to the atlas.
        for (int y = 0; y < bh; ++y) {
            auto* dst_row = at.pixels.data() + static_cast<size_t>(py + y) * kFontAtlasSize + px;
            const auto* src_row = glyph_data.data() + static_cast<size_t>(y) * bw;
            std::memcpy(dst_row, src_row, static_cast<size_t>(bw));
        }
        // Mark atlas dirty so GPU re-uploads the converted SDF data.
        font.dirty_flags[static_cast<size_t>(info.atlas)] = true;
        return info;
    }

    ComPtr<IDWriteFontFace> find_family_face(const std::wstring& family) const {
        UINT32 idx = 0;
        BOOL exists = FALSE;
        HRESULT hr = system_collection->FindFamilyName(family.c_str(), &idx, &exists);
        if (FAILED(hr) || !exists) {
            spdlog::warn("[Font] requested system family not found; falling back to Microsoft YaHei");
            system_collection->FindFamilyName(L"Microsoft YaHei", &idx, &exists);
        }
        if (!exists) return nullptr;
        ComPtr<IDWriteFontFamily> family_obj;
        if (FAILED(system_collection->GetFontFamily(idx, &family_obj))) return nullptr;
        ComPtr<IDWriteFont> font;
        if (FAILED(family_obj->GetFont(0, &font))) return nullptr;
        ComPtr<IDWriteFontFace> face;
        if (FAILED(font->CreateFontFace(&face))) return nullptr;
        return face;
    }

    GlyphInfo rasterize(Font& font, std::uint32_t cp) {
        // Single public rasterization entry: ClearType first, ALIASED fallback.
        return rasterize_grayscale(font, cp);
    }
};

FontRenderer::FontRenderer() = default;
FontRenderer::~FontRenderer() { shutdown(); }

bool FontRenderer::init() {
    impl_ = std::make_unique<Impl>();
    HRESULT hr = DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(impl_->factory.GetAddressOf()));
    if (FAILED(hr)) {
        spdlog::error("[Font] DWriteCreateFactory failed: 0x{:08X}", static_cast<unsigned>(hr));
        return false;
    }
    hr = impl_->factory->GetSystemFontCollection(&impl_->system_collection, TRUE);
    if (FAILED(hr)) {
        spdlog::error("[Font] GetSystemFontCollection failed: 0x{:08X}", static_cast<unsigned>(hr));
        return false;
    }
    impl_->ready = true;
    spdlog::info("[Font] DirectWrite ready");
    return true;
}

void FontRenderer::shutdown() {
    if (!impl_) return;
    spdlog::info("[Font] shutdown");
    impl_.reset();
}

FontHandle FontRenderer::load_font(const char* path_or_family, float size_px) {
    if (!impl_ || !impl_->ready) return kInvalidFont;
    if (size_px <= 0.0f) size_px = 24.0f;

    Font font;
    font.size_px = size_px;

    const bool has_input = path_or_family && path_or_family[0];
    const bool is_file = has_input && looks_like_file_path(path_or_family);
    bool loaded_from_file = false;

    if (has_input) {
        const std::wstring wpath = utf8_to_wide(path_or_family);

        if (is_file) {
            // Try to load as a font file. Use IDWriteFontFile::Analyze to get the
            // correct DWRITE_FONT_FACE_TYPE (TRUETYPE / OPENTYPE / etc.) so we do
            // not silently fail on OpenType/CFF fonts and fall back to a system
            // font. The old hard-coded TRUETYPE type caused exactly that fallback
            // for some fonts, which made "loaded <path>" logs misleading.
            ComPtr<IDWriteFontFile> file;
            HRESULT hr = impl_->factory->CreateFontFileReference(wpath.c_str(), nullptr, &file);
            if (SUCCEEDED(hr)) {
                DWRITE_FONT_FILE_TYPE file_type = DWRITE_FONT_FILE_TYPE_UNKNOWN;
                DWRITE_FONT_FACE_TYPE face_type = DWRITE_FONT_FACE_TYPE_UNKNOWN;
                UINT32 num_faces = 0;
                BOOL supported = FALSE;
                hr = file->Analyze(&supported, &file_type, &face_type, &num_faces);
                if (SUCCEEDED(hr) && supported && num_faces > 0) {
                    ComPtr<IDWriteFontFace> face;
                    hr = impl_->factory->CreateFontFace(
                            face_type, 1, file.GetAddressOf(), 0,
                            DWRITE_FONT_SIMULATIONS_NONE, &face);
                    if (SUCCEEDED(hr)) {
                        font.face = face;
                        loaded_from_file = true;
                    } else {
                        spdlog::warn("[Font] CreateFontFace failed for '{}': 0x{:08X}",
                                     path_or_family, static_cast<unsigned>(hr));
                    }
                } else {
                    spdlog::warn("[Font] Analyze failed/unsupported for '{}': hr=0x{:08X} supported={} faces={}",
                                 path_or_family, static_cast<unsigned>(hr), supported ? 1 : 0, num_faces);
                }
            } else {
                spdlog::warn("[Font] CreateFontFileReference failed for '{}': 0x{:08X}",
                             path_or_family, static_cast<unsigned>(hr));
            }
            if (!font.face) {
                spdlog::warn("[Font] File load failed for '{}'; trying system family fallback",
                             path_or_family);
                font.face = impl_->find_family_face(wpath);
            }
        } else {
            // Treat the input as a system font family name.
            font.face = impl_->find_family_face(wpath);
        }
    } else {
        font.face = impl_->find_family_face(L"Microsoft YaHei");
    }

    if (!font.face) {
        spdlog::warn("[Font] could not load '{}' @ {}px", path_or_family ? path_or_family : "<default>",
                     size_px);
        return kInvalidFont;
    }

    DWRITE_FONT_METRICS fm{};
    font.face->GetMetrics(&fm);
    font.units_per_em = static_cast<float>(fm.designUnitsPerEm);
    if (font.units_per_em <= 0.0f) return kInvalidFont;
    font.ascent_px   = static_cast<float>(fm.ascent)   * size_px / font.units_per_em;
    font.descent_px  = static_cast<float>(fm.descent)  * size_px / font.units_per_em;
    font.line_gap_px = static_cast<float>(fm.lineGap)  * size_px / font.units_per_em;
    font.atlases.emplace_back();
    font.dirty_flags.push_back(true);

    const FontHandle handle = static_cast<FontHandle>(impl_->fonts.size() + 1);
    impl_->fonts.push_back(std::move(font));
    spdlog::info("[Font] loaded '{}' @ {}px (handle {}) (source: {})",
                 path_or_family ? path_or_family : "Microsoft YaHei", size_px, handle,
                 loaded_from_file ? "font file" : "system family");
    return handle;
}

GlyphInfo FontRenderer::get_glyph(FontHandle handle, std::uint32_t cp) {
    if (!impl_ || handle == kInvalidFont) return {};
    const size_t fi = static_cast<size_t>(handle - 1);
    if (fi >= impl_->fonts.size()) return {};
    Font& font = impl_->fonts[fi];

    const auto it = font.cache.find(cp);
    if (it != font.cache.end()) return it->second;

    GlyphInfo info = impl_->rasterize(font, cp);
    font.cache.emplace(cp, info);
    return info;
}

int FontRenderer::atlas_count(FontHandle handle) const {
    if (!impl_ || handle == kInvalidFont) return 0;
    const size_t fi = static_cast<size_t>(handle - 1);
    if (fi >= impl_->fonts.size()) return 0;
    return static_cast<int>(impl_->fonts[fi].atlases.size());
}

const std::uint8_t* FontRenderer::atlas_pixels(FontHandle handle, int index,
                                               int& out_w, int& out_h, bool& dirty) {
    out_w = out_h = 0;
    dirty = false;
    if (!impl_ || handle == kInvalidFont) return nullptr;
    const size_t fi = static_cast<size_t>(handle - 1);
    if (fi >= impl_->fonts.size()) return nullptr;
    const Font& font = impl_->fonts[fi];
    if (index < 0 || static_cast<size_t>(index) >= font.atlases.size()) return nullptr;
    out_w = kFontAtlasSize;
    out_h = kFontAtlasSize;
    dirty = font.dirty_flags[static_cast<size_t>(index)];
    return font.atlases[static_cast<size_t>(index)].pixels.data();
}

void FontRenderer::mark_atlas_uploaded(FontHandle handle, int index) {
    if (!impl_ || handle == kInvalidFont) return;
    const size_t fi = static_cast<size_t>(handle - 1);
    if (fi >= impl_->fonts.size()) return;
    Font& font = impl_->fonts[fi];
    if (index < 0 || static_cast<size_t>(index) >= font.dirty_flags.size()) return;
    font.dirty_flags[static_cast<size_t>(index)] = false;
}

float FontRenderer::line_height(FontHandle handle) const {
    if (!impl_ || handle == kInvalidFont) return 0.0f;
    const size_t fi = static_cast<size_t>(handle - 1);
    if (fi >= impl_->fonts.size()) return 0.0f;
    return impl_->fonts[fi].line_height();
}

float FontRenderer::ascent(FontHandle handle) const {
    if (!impl_ || handle == kInvalidFont) return 0.0f;
    const size_t fi = static_cast<size_t>(handle - 1);
    if (fi >= impl_->fonts.size()) return 0.0f;
    return impl_->fonts[fi].ascent_px;
}

// ---------------------------------------------------------------------------
// Phase 5: SDF font API
// ---------------------------------------------------------------------------
FontHandle FontRenderer::load_font_sdf(const char* path_or_family, float size_px, float spread) {
    if (!impl_ || !impl_->ready) return kInvalidFont;
    FontHandle h = load_font(path_or_family, size_px);
    if (h == kInvalidFont) return kInvalidFont;
    const size_t fi = static_cast<size_t>(h - 1);
    impl_->fonts[fi].sdf    = true;
    impl_->fonts[fi].spread = spread;
    spdlog::info("[Font] SDF mode enabled for handle {} (spread={})", h, spread);
    return h;
}

GlyphInfo FontRenderer::get_glyph_sdf(FontHandle handle, std::uint32_t cp) {
    if (!impl_ || handle == kInvalidFont) return {};
    const size_t fi = static_cast<size_t>(handle - 1);
    if (fi >= impl_->fonts.size()) return {};
    Font& font = impl_->fonts[fi];
    if (!font.sdf) return get_glyph(handle, cp);

    const auto it = font.cache.find(cp);
    if (it != font.cache.end()) return it->second;

    // Rasterize the glyph first (regular grayscale), then convert to SDF.
    GlyphInfo info = impl_->rasterize_sdf(font, cp);
    font.cache.emplace(cp, info);
    return info;
}

bool FontRenderer::is_sdf_font(FontHandle handle) const {
    if (!impl_ || handle == kInvalidFont) return false;
    const size_t fi = static_cast<size_t>(handle - 1);
    if (fi >= impl_->fonts.size()) return false;
    return impl_->fonts[fi].sdf;
}

}  // namespace sunset
