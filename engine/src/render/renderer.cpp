// renderer.cpp — Phase 2: real DirectX 12 implementation.
//
// Pipeline:
//   D3D12 device + swap chain (FLIP_DISCARD, 3 buffers)
//   Command queue / allocator / list pool (per-frame ring)
//   GPU-visible descriptor heap (SRV pool, linear allocator)
//   Root signature (CBV root descriptor + SRV table + static sampler)
//   Two PSOs (texture quad / alpha text quad), batched by (PSO, texture)
//   Dynamic vertex-buffer ring for batched quads
//   WIC image decode -> RGBA8 -> async upload queue
//   9-slice UI primitive, rotated quads, text quads via FontRenderer atlases

#include "sunset/render/renderer.h"
#include "sunset/font/font_renderer.h"

#include <windows.h>
#include <wincodec.h>

#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <dxgi1_5.h>  // IDXGIFactory5 / DXGI_FEATURE_PRESENT_ALLOW_TEARING
#include "sunset/wrl_compat.h"

#include "d3d12_helpers.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace sunset::dx;

namespace sunset {

// Per-batch draw classification: chooses the pipeline state (and shader).
enum class DrawType { None, Texture, Text, Sdf };

namespace {

constexpr int  kFrameCount       = 3;
constexpr int  kMaxQuadsPerFrame = 8192;
constexpr int  kMaxVertsPerFrame = kMaxQuadsPerFrame * 4;
constexpr int  kSrvHeapSize      = 1024;
constexpr int  kPostSrvSlot      = kSrvHeapSize - 1;  // reserved SRV slot for the saturation post target
constexpr UINT kCbRegionBytes    = 256;  // per-frame CB slot (aligned)

struct QuadVertex {
    float x, y;       // pixel coords (top-left origin)
    float u, v;       // UV
    float r, g, b, a; // color
};

// Shared HLSL: one VS, one texture PS, one alpha-text PS.
const char* kShaderSource = R"(
cbuffer FrameCB : register(b0) { float2 gViewport; };
Texture2D    gTex : register(t0);
SamplerState gSam : register(s0);

struct VSIn  { float2 pos : POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; };
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; };

VSOut vs_main(VSIn i) {
    VSOut o;
    o.pos = float4(i.pos.x / gViewport.x * 2.0 - 1.0,
                   1.0 - i.pos.y / gViewport.y * 2.0,
                   0.0, 1.0);
    o.uv  = i.uv;
    o.col = i.col;
    return o;
}

float4 ps_texture(VSOut i) : SV_Target {
    return i.col * gTex.Sample(gSam, i.uv);
}

float4 ps_text(VSOut i) : SV_Target {
    float a = gTex.Sample(gSam, i.uv).r * i.col.a;
    return float4(i.col.rgb, a);
}

// Phase 5 — SDF (Signed Distance Field) pixel shader.
// Smooth edges of SDF glyphs for crisp rendering at any scale.
float4 ps_sdf(VSOut i) : SV_Target {
    float d = gTex.Sample(gSam, i.uv).r;
    // Smoothstep around the edge (d=0.5 = 128/255).
    // Balanced transition range (0.35-0.65):
    // - Wide enough to prevent strokes from disappearing
    // - Narrow enough to keep text sharp and readable
    // Matches well with spread=4 pixels in glyph generation.
    float a = smoothstep(0.35f, 0.65f, d) * i.col.a;
    return float4(i.col.rgb, a);
}
)";

// Visual-filters post-process: a fullscreen-triangle pass that samples the
// offscreen scene and applies a small, PURELY COSMETIC stack
// (brightness / contrast / saturation / sepia / vignette / scanlines). It must
// never affect game logic — only how the art looks. When every knob is neutral
// the runtime skips this pass entirely (see begin_frame / end_frame gates).
// No vertex buffer needed — positions come from SV_VertexID; the UV is flipped
// so the captured image keeps the correct orientation.
const char* kPostShaderSource = R"(
Texture2D    gTex : register(t0);
SamplerState gSam : register(s0);
cbuffer PostCB : register(b0) {
    float gBrightness;
    float gContrast;
    float gSaturate;
    float gSepia;
    float gVignette;
    float gScanlines;
    float gHue;       // hue rotation in degrees (0 = no change)
    float gGrayscale; // extra desaturation amount 0..1
    float gInvert;    // colour-inversion amount 0..1
    float gResX;
    float gResY;
};

struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

VSOut vs_post(uint vid : SV_VertexID) {
    float2 p = float2(
        (vid == 1) ? 3.0f : -1.0f,
        (vid == 2) ? 3.0f : -1.0f);
    VSOut o;
    o.pos = float4(p, 0.0, 1.0);
    o.uv  = float2(p.x * 0.5f + 0.5f, 1.0f - (p.y * 0.5f + 0.5f));
    return o;
}

// Hue rotation about the (1,1,1) luminance axis (Rodrigues' formula). deg == 0
// returns the colour unchanged. Pure colour grade — no luminance change.
float3 hue_rotate(float3 col, float deg) {
    if (deg == 0.0f) return col;
    const float3 k = float3(0.57735026f, 0.57735026f, 0.57735026f); // 1/sqrt(3)
    float c = cos(radians(deg));
    float s = sin(radians(deg));
    return col * c + cross(k, col) * s + k * dot(k, col) * (1.0f - c);
}

float4 ps_post(VSOut i) : SV_Target {
    float4 c = gTex.Sample(gSam, i.uv);
    float3 rgb = c.rgb * gBrightness;
    // Contrast around mid-grey.
    rgb = (rgb - 0.5f) * gContrast + 0.5f;
    // Saturation (luminance-preserving lerp).
    float l = dot(rgb, float3(0.299f, 0.587f, 0.114f));
    rgb = lerp(float3(l, l, l), rgb, gSaturate);
    // Hue rotation (colour grade, about the luminance axis).
    rgb = hue_rotate(rgb, gHue);
    // Sepia tone (classic matrix), blended by amount.
    if (gSepia > 0.0f) {
        float3 sep = float3(
            dot(rgb, float3(0.393f, 0.769f, 0.189f)),
            dot(rgb, float3(0.349f, 0.686f, 0.168f)),
            dot(rgb, float3(0.272f, 0.534f, 0.131f)));
        rgb = lerp(rgb, sep, gSepia);
    }
    // Extra grayscale mix (on top of `saturate`), by amount.
    if (gGrayscale > 0.0f) {
        float lg = dot(rgb, float3(0.299f, 0.587f, 0.114f));
        rgb = lerp(rgb, float3(lg, lg, lg), gGrayscale);
    }
    // Vignette: radial darkening toward the corners.
    if (gVignette > 0.0f) {
        float2 d = i.uv - 0.5f;
        float dist = length(d) * 1.41421356f;   // 0 at centre, ~1 at corners
        float v = smoothstep(0.75f, 1.0f, dist);
        rgb *= (1.0f - gVignette * v);
    }
    // Scanlines: subtle horizontal banding, frequency tied to backbuffer height
    // so it reads consistently across resolutions.
    if (gScanlines > 0.0f) {
        float freq = max(gResY, 1.0f) * 0.5f * 3.14159265f;
        float s = 0.5f + 0.5f * sin(i.uv.y * freq);
        rgb *= (1.0f - gScanlines * 0.5f * (1.0f - s));
    }
    // Colour inversion (last, so the whole graded image inverts), by amount.
    if (gInvert > 0.0f) {
        rgb = lerp(rgb, 1.0f - rgb, gInvert);
    }
    return float4(saturate(rgb), c.a);
}
)";

bool compile_shader(const char* src, const char* entry, const char* target,
                    ComPtr<ID3DBlob>& out_blob) {
    ComPtr<ID3DBlob> err;
    HRESULT hr = D3DCompile(src, strlen(src), "sunset_hlsl", nullptr, nullptr,
                            entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3,
                            0, &out_blob, &err);
    if (FAILED(hr)) {
        spdlog::error("[Renderer] D3DCompile({}) failed: 0x{:08X}",
                      entry, static_cast<unsigned>(hr));
        if (err && err->GetBufferPointer()) {
            spdlog::error("[Renderer] {}", static_cast<const char*>(err->GetBufferPointer()));
        }
        return false;
    }
    return true;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

// Minimal UTF-8 -> UTF-32 decoder. Advances p; returns 0 on invalid input.
std::uint32_t decode_utf8(const char*& p) {
    const auto b0 = static_cast<std::uint8_t>(*p);
    if (b0 < 0x80) { ++p; return b0; }
    if ((b0 & 0xE0) == 0xC0) {
        const auto b1 = static_cast<std::uint8_t>(p[1]);
        if ((b1 & 0xC0) != 0x80) { ++p; return 0; }
        p += 2;
        return static_cast<std::uint32_t>(((b0 & 0x1F) << 6) | (b1 & 0x3F));
    }
    if ((b0 & 0xF0) == 0xE0) {
        const auto b1 = static_cast<std::uint8_t>(p[1]);
        const auto b2 = static_cast<std::uint8_t>(p[2]);
        if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) { ++p; return 0; }
        p += 3;
        return static_cast<std::uint32_t>(((b0 & 0x0F) << 12) | ((b1 & 0x3F) << 6) | (b2 & 0x3F));
    }
    if ((b0 & 0xF8) == 0xF0) {
        const auto b1 = static_cast<std::uint8_t>(p[1]);
        const auto b2 = static_cast<std::uint8_t>(p[2]);
        const auto b3 = static_cast<std::uint8_t>(p[3]);
        if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) { ++p; return 0; }
        p += 4;
        return static_cast<std::uint32_t>(((b0 & 0x07) << 18) | ((b1 & 0x3F) << 12) |
                                          ((b2 & 0x3F) << 6) | (b3 & 0x3F));
    }
    ++p;
    return 0;
}

bool create_default_texture(ID3D12Device* dev, int w, int h, bool r8,
                            ID3D12Resource** out_res) {
    DXGI_FORMAT fmt = r8 ? DXGI_FORMAT_R8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    D3D12_RESOURCE_DESC desc = tex2d_desc(fmt, static_cast<UINT64>(w), static_cast<UINT>(h));
    D3D12_HEAP_PROPERTIES heap = heap_default();
    const HRESULT hr = dev->CreateCommittedResource(
        &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr, IID_PPV_ARGS(out_res));
    if (FAILED(hr)) {
        spdlog::error("[Renderer] CreateCommittedResource failed: 0x{:08X} ({}x{} fmt={})",
                      static_cast<unsigned>(hr), w, h,
                      r8 ? "R8" : "RGBA8");
    }
    return SUCCEEDED(hr);
}

}  // namespace

// ---------------------------------------------------------------------------
// Color
// ---------------------------------------------------------------------------
Color Color::hex(std::uint32_t argb) {
    return {static_cast<float>((argb >> 16) & 0xFF) / 255.0f,
            static_cast<float>((argb >> 8) & 0xFF) / 255.0f,
            static_cast<float>(argb & 0xFF) / 255.0f,
            static_cast<float>((argb >> 24) & 0xFF) / 255.0f};
}
const Color Color::kWhite{1.0f, 1.0f, 1.0f, 1.0f};
const Color Color::kBlack{0.0f, 0.0f, 0.0f, 1.0f};
const Color Color::kClear{0.0f, 0.0f, 0.0f, 0.0f};

// ---------------------------------------------------------------------------
// Impl
// ---------------------------------------------------------------------------
struct GpuTexture {
    ComPtr<ID3D12Resource> res;
    int                    w     = 0;
    int                    h     = 0;
    bool                   r8    = false;
    bool                   valid = false;
    D3D12_RESOURCE_STATES   state = D3D12_RESOURCE_STATE_COPY_DEST;
};

struct PendingUpload {
    ComPtr<ID3D12Resource> upload;
    int                    slot = 0;
    UINT                   row_pitch = 0;
};

struct Renderer::Impl {
    // ---- D3D12 core -------------------------------------------------------
    ComPtr<ID3D12Device>              device;
    ComPtr<IDXGIFactory4>             factory;
    ComPtr<IDXGISwapChain3>           swapchain;
    ComPtr<ID3D12CommandQueue>        queue;
    ComPtr<ID3D12CommandAllocator>    allocators[kFrameCount];
    ComPtr<ID3D12GraphicsCommandList> lists[kFrameCount];
    ComPtr<ID3D12Fence>               fence;
    HANDLE                            fence_event = nullptr;
    UINT64                            fence_values[kFrameCount] = {};
    UINT64                            fence_value  = 0;
    bool                              tearing_ok  = false;

    // ---- Descriptors ------------------------------------------------------
    ComPtr<ID3D12DescriptorHeap> rtv_heap;
    ComPtr<ID3D12DescriptorHeap> srv_heap;
    UINT   rtv_inc = 0;
    UINT   srv_inc = 0;
    D3D12_CPU_DESCRIPTOR_HANDLE  rtv_handles[kFrameCount]{};
    ComPtr<ID3D12Resource>       back_buffers[kFrameCount];

    // ---- Pipeline ---------------------------------------------------------
    ComPtr<ID3D12RootSignature>  root_sig;
    ComPtr<ID3D12PipelineState>  pso_texture;
    ComPtr<ID3D12PipelineState>  pso_text;
    ComPtr<ID3D12PipelineState>  pso_sdf;   // Phase 5: SDF font rendering

    // ---- Visual-filters post-process (cosmetic fullscreen stack) ----------
    VisualFilters                filters_;        // brightness/contrast/saturate/sepia/vignette/scanlines
    ComPtr<ID3D12Resource>       post_tex;          // offscreen scene target
    D3D12_CPU_DESCRIPTOR_HANDLE  post_rtv{};        // its RTV (own 1-slot heap)
    ComPtr<ID3D12DescriptorHeap> post_rtv_heap;
    int                          post_srv_slot = kPostSrvSlot;  // reserved SRV slot
    ComPtr<ID3D12RootSignature>  post_root_sig;
    ComPtr<ID3D12PipelineState>  pso_post;
    ComPtr<ID3D12Resource>       post_cb;           // saturation factor CB (root CBV)
    float*                       post_cb_map = nullptr;
    D3D12_RESOURCE_STATES        post_state = D3D12_RESOURCE_STATE_RENDER_TARGET;

    // ---- Per-frame CB + dynamic VB ----------------------------------------
    ComPtr<ID3D12Resource> cb;
    ComPtr<ID3D12Resource> vb;
    float*                 cb_map = nullptr;   // kFrameCount * kCbRegionBytes
    QuadVertex*            vb_map = nullptr;   // kFrameCount * kMaxVertsPerFrame

    // ---- WIC --------------------------------------------------------------
    ComPtr<IWICImagingFactory> wic;
    bool com_initialized = false;

    // ---- State ------------------------------------------------------------
    HWND   hwnd   = nullptr;
    int    width  = 0;
    int    height = 0;
    bool   vsync  = true;
    bool   ready  = false;
    bool   in_frame = false;
    Color  clear_color{0.02f, 0.03f, 0.06f, 1.0f};
    std::string resource_root;
    TextureHandle white_texture = kInvalidTexture;

    // ---- Textures ---------------------------------------------------------
    std::vector<GpuTexture>        textures;   // slot 0 reserved (invalid)
    std::vector<int>               free_texture_slots;
    std::vector<ComPtr<ID3D12Resource>> frame_uploads[kFrameCount];
    std::vector<std::vector<TextureHandle>> font_atlases;  // [font-1][atlas idx]

    // ---- Font service (attached by Application) ---------------------------
    FontRenderer* fonts = nullptr;

    // ---- Draw batching ----------------------------------------------------
    DrawType     current_type    = DrawType::None;
    TextureHandle current_texture = kInvalidTexture;
    int          vert_start      = 0;
    int          vert_count      = 0;
    UINT         frame           = 0;
    std::vector<PendingUpload> pending_uploads;

    // ---- Helpers ----------------------------------------------------------
    UINT back_index() const { return swapchain->GetCurrentBackBufferIndex(); }

    void wait_for_gpu() {
        UINT64 val = ++fence_value;
        queue->Signal(fence.Get(), val);
        if (fence->GetCompletedValue() < val) {
            fence->SetEventOnCompletion(val, fence_event);
            WaitForSingleObject(fence_event, INFINITE);
        }
    }

    void wait_frame(UINT idx) {
        const UINT64 val = fence_values[idx];
        if (val == 0 || fence->GetCompletedValue() >= val) return;
        fence->SetEventOnCompletion(val, fence_event);
        WaitForSingleObject(fence_event, INFINITE);
    }

    D3D12_CPU_DESCRIPTOR_HANDLE srv_cpu(int slot) const {
        return {srv_heap->GetCPUDescriptorHandleForHeapStart().ptr + slot * srv_inc};
    }
    D3D12_GPU_DESCRIPTOR_HANDLE srv_gpu(int slot) const {
        return {srv_heap->GetGPUDescriptorHandleForHeapStart().ptr + slot * srv_inc};
    }

    bool resize_buffers(int w, int h) {
        for (UINT i = 0; i < kFrameCount; ++i) back_buffers[i].Reset();
        DXGI_SWAP_CHAIN_DESC1 desc{};
        swapchain->GetDesc1(&desc);
        HRESULT hr = swapchain->ResizeBuffers(kFrameCount,
                                              static_cast<UINT>(w), static_cast<UINT>(h),
                                              desc.Format, desc.Flags);
        if (FAILED(hr)) {
            spdlog::error("[Renderer] ResizeBuffers failed: 0x{:08X}", static_cast<unsigned>(hr));
            return false;
        }
        width  = w;
        height = h;
        D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        for (UINT i = 0; i < kFrameCount; ++i) {
            if (FAILED(swapchain->GetBuffer(i, IID_PPV_ARGS(&back_buffers[i])))) {
                spdlog::error("[Renderer] GetBuffer({}) failed", i);
                return false;
            }
            device->CreateRenderTargetView(back_buffers[i].Get(), nullptr, rtv);
            rtv_handles[i] = rtv;
            rtv.ptr += rtv_inc;
        }
        return true;
    }

    // ---- Batching ---------------------------------------------------------
    void push_quad(DrawType type, TextureHandle tex,
                   float x0, float y0, float x1, float y1,
                   float u0, float v0, float u1, float v1, const Color& c);
    void push_quad_vertex(DrawType type, TextureHandle tex,
                          float x, float y, float u, float v, const Color& c);
    void flush_batch();

    // ---- Saturation post-process -----------------------------------------
    // Creates (or recreates on resize) the offscreen target used by the
    // saturation pass. The texture is created WITH ALLOW_RENDER_TARGET (the
    // shared tex2d_desc uses FLAG_NONE, which would make CreateCommittedResource
    // fail under an RT initial state). The SRV is written into a reserved slot
    // of the shared shader-visible heap; the RTV lives in its own 1-slot heap.
    void create_post_target(int w, int h);
    // Recomputes the saturation factor (1 + v/128) into the post CB.
    void update_post_cb();

    // ---- Uploads / textures (defined below the Impl struct) ---------------
    std::vector<ComPtr<ID3D12Resource>> process_pending_uploads(ID3D12GraphicsCommandList* cl);
    void submit_immediate();
    TextureHandle alloc_texture_slot(int w, int h, bool r8);
    void queue_upload(TextureHandle tex, const std::uint8_t* data, int h, int row_pitch);
    void ensure_font_atlas(FontHandle font);
    TextureHandle font_atlas_handle(FontHandle font, int atlas_idx);
    void draw_text_impl(FontHandle font, const char* text, float x, float y,
                        float size, const Color& c, float max_width);
    void draw_text_sdf_impl(FontHandle font, const char* text, float x, float y,
                            float size, const Color& c, float max_width);
};

Renderer::Renderer() = default;
Renderer::~Renderer() { shutdown(); }

// ---------------------------------------------------------------------------
// Saturation post-process implementation
// ---------------------------------------------------------------------------
void Renderer::Impl::create_post_target(int w, int h) {
    if (!device) return;
    post_tex.Reset();
    if (!post_rtv_heap) {
        D3D12_DESCRIPTOR_HEAP_DESC dh{};
        dh.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        dh.NumDescriptors = 1;
        dh.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        if (FAILED(device->CreateDescriptorHeap(&dh, IID_PPV_ARGS(&post_rtv_heap)))) {
            spdlog::error("[Renderer] post RTV heap creation failed");
            return;
        }
        post_rtv = post_rtv_heap->GetCPUDescriptorHandleForHeapStart();
    }
    // Offscreen target must allow RENDER_TARGET (tex2d_desc uses FLAG_NONE,
    // which makes CreateCommittedResource fail under an RT initial state).
    D3D12_RESOURCE_DESC td{};
    td.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width            = static_cast<UINT64>(w);
    td.Height           = static_cast<UINT>(h);
    td.DepthOrArraySize = 1;
    td.MipLevels        = 1;
    td.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc       = {1, 0};
    td.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    td.Flags            = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_HEAP_PROPERTIES hp = heap_default();
    if (FAILED(device->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &td,
            D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
            IID_PPV_ARGS(&post_tex)))) {
        spdlog::error("[Renderer] post target creation failed");
        return;
    }
    device->CreateRenderTargetView(post_tex.Get(), nullptr, post_rtv);
    D3D12_SHADER_RESOURCE_VIEW_DESC srvd{};
    srvd.Format                  = DXGI_FORMAT_R8G8B8A8_UNORM;
    srvd.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvd.Texture2D.MipLevels     = 1;
    device->CreateShaderResourceView(post_tex.Get(), &srvd, srv_cpu(post_srv_slot));
    post_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
}

void Renderer::Impl::update_post_cb() {
    if (!post_cb_map) return;
    // Mirror the active VisualFilters into the 256-byte PostCB (8 floats used).
    post_cb_map[0] = filters_.brightness;
    post_cb_map[1] = filters_.contrast;
    post_cb_map[2] = filters_.saturate;
    post_cb_map[3] = filters_.sepia;
    post_cb_map[4] = filters_.vignette;
    post_cb_map[5] = filters_.scanlines;
    post_cb_map[6] = filters_.hue;
    post_cb_map[7] = filters_.grayscale;
    post_cb_map[8] = filters_.invert;
    post_cb_map[9] = static_cast<float>(width);
    post_cb_map[10] = static_cast<float>(height);
}

// ---------------------------------------------------------------------------
// Batching implementation
// ---------------------------------------------------------------------------
void Renderer::Impl::push_quad(DrawType type, TextureHandle tex,
                               float x0, float y0, float x1, float y1,
                               float u0, float v0, float u1, float v1,
                               const Color& c) {
    if (tex == kInvalidTexture) {
        spdlog::warn("[Render] push_quad: kInvalidTexture, skipping");
        return;
    }
    spdlog::debug("[Render] push_quad: type={} tex={} rect=({:.1f},{:.1f})-({:.1f},{:.1f}) color=({:.2f},{:.2f},{:.2f},{:.2f})",
                  static_cast<int>(type), tex, x0, y0, x1, y1, c.r, c.g, c.b, c.a);
    if ((current_type != type || current_texture != tex) && vert_count > 0) {
        flush_batch();
    }
    if (vert_count == 0) {
        current_type    = type;
        current_texture = tex;
    }
    if (vert_start + vert_count + 6 > kMaxVertsPerFrame) {
        spdlog::warn("[Renderer] vertex pool exhausted; dropping quads");
        return;
    }
    // Two triangles (TRIANGLELIST): 0,1,2 / 2,1,3 — 6 vertices per quad.
    QuadVertex* dst = vb_map + (static_cast<UINT64>(frame) * kMaxVertsPerFrame +
                                vert_start + vert_count);
    const QuadVertex verts[6] = {
        {x0, y0, u0, v0, c.r, c.g, c.b, c.a},
        {x1, y0, u1, v0, c.r, c.g, c.b, c.a},
        {x0, y1, u0, v1, c.r, c.g, c.b, c.a},
        {x0, y1, u0, v1, c.r, c.g, c.b, c.a},
        {x1, y0, u1, v0, c.r, c.g, c.b, c.a},
        {x1, y1, u1, v1, c.r, c.g, c.b, c.a},
    };
    std::memcpy(dst, verts, sizeof(verts));
    vert_count += 6;
}

void Renderer::Impl::push_quad_vertex(DrawType type, TextureHandle tex,
                                      float x, float y, float u, float v,
                                      const Color& c) {
    if (tex == kInvalidTexture) return;
    if ((current_type != type || current_texture != tex) && vert_count > 0) {
        flush_batch();
    }
    if (vert_count == 0) {
        current_type    = type;
        current_texture = tex;
    }
    if (vert_start + vert_count + 1 > kMaxVertsPerFrame) {
        spdlog::warn("[Renderer] vertex pool exhausted; dropping quads");
        return;
    }
    QuadVertex* dst = vb_map + (static_cast<UINT64>(frame) * kMaxVertsPerFrame +
                                vert_start + vert_count);
    *dst = {x, y, u, v, c.r, c.g, c.b, c.a};
    ++vert_count;
}

void Renderer::Impl::flush_batch() {
    if (vert_count == 0) return;
    spdlog::debug("[Render] flush_batch: type={} tex={} vert_count={}",
                  static_cast<int>(current_type), current_texture, vert_count);
    ID3D12GraphicsCommandList* cl = lists[frame].Get();
    ID3D12PipelineState* pso = pso_texture.Get();
    if (current_type == DrawType::Text) pso = pso_text.Get();
    else if (current_type == DrawType::Sdf) {
        pso = pso_sdf.Get() ? pso_sdf.Get() : pso_text.Get();  // fallback
    }
    cl->SetPipelineState(pso);
    cl->SetDescriptorHeaps(1, srv_heap.GetAddressOf());
    cl->SetGraphicsRootDescriptorTable(1, srv_gpu(static_cast<int>(current_texture) - 1));

    const UINT64 base_vert = static_cast<UINT64>(frame) * kMaxVertsPerFrame + vert_start;
    D3D12_VERTEX_BUFFER_VIEW vbv{};
    vbv.BufferLocation = vb->GetGPUVirtualAddress() + base_vert * sizeof(QuadVertex);
    vbv.SizeInBytes    = static_cast<UINT>(vert_count) * sizeof(QuadVertex);
    vbv.StrideInBytes  = sizeof(QuadVertex);
    cl->IASetVertexBuffers(0, 1, &vbv);
    cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cl->DrawInstanced(static_cast<UINT>(vert_count), 1, 0, 0);

    vert_start += vert_count;
    vert_count  = 0;
}

// ---------------------------------------------------------------------------
// Upload pipeline (Impl members)
// ---------------------------------------------------------------------------

// Executes every queued upload on `cl`, transitioning textures to SRV state.
// Returns the upload buffers so the caller controls their lifetime.
std::vector<ComPtr<ID3D12Resource>>
Renderer::Impl::process_pending_uploads(ID3D12GraphicsCommandList* cl) {
    std::vector<ComPtr<ID3D12Resource>> out;
    out.reserve(pending_uploads.size());
    for (auto& u : pending_uploads) {
        GpuTexture& t = textures[u.slot];
        if (!t.valid || !u.upload) continue;
        if (t.state != D3D12_RESOURCE_STATE_COPY_DEST) {
            D3D12_RESOURCE_BARRIER b = transition(
                t.res.Get(), t.state, D3D12_RESOURCE_STATE_COPY_DEST);
            cl->ResourceBarrier(1, &b);
            t.state = D3D12_RESOURCE_STATE_COPY_DEST;
        }
        D3D12_TEXTURE_COPY_LOCATION src{};
        src.pResource = u.upload.Get();
        src.Type      = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint.Offset = 0;
        src.PlacedFootprint.Footprint.Width   = static_cast<UINT>(t.w);
        src.PlacedFootprint.Footprint.Height  = static_cast<UINT>(t.h);
        src.PlacedFootprint.Footprint.Depth   = 1;
        src.PlacedFootprint.Footprint.RowPitch = u.row_pitch;
        src.PlacedFootprint.Footprint.Format  = t.r8 ? DXGI_FORMAT_R8_UNORM
                                                     : DXGI_FORMAT_R8G8B8A8_UNORM;
        D3D12_TEXTURE_COPY_LOCATION dst{};
        dst.pResource        = t.res.Get();
        dst.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst.SubresourceIndex = 0;
        cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        if (t.state != D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) {
            D3D12_RESOURCE_BARRIER b = transition(
                t.res.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            cl->ResourceBarrier(1, &b);
            t.state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        }
        out.push_back(u.upload);
    }
    pending_uploads.clear();
    return out;
}

// Runs the pending uploads on a fresh command list and waits (init-time path).
void Renderer::Impl::submit_immediate() {
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    if (FAILED(device->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))) ||
        FAILED(device->CreateCommandList(
            0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr,
            IID_PPV_ARGS(&list)))) {
        spdlog::error("[Renderer] immediate submit: list creation failed");
        return;
    }
    auto ups = process_pending_uploads(list.Get());
    list->Close();
    ID3D12CommandList* cmd_lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, cmd_lists);
    wait_for_gpu();
    (void)ups;
}

void Renderer::set_fonts(FontRenderer* fonts) {
    if (impl_) impl_->fonts = fonts;
}

void Renderer::set_resource_root(const char* root_dir) {
    if (!impl_) return;
    impl_->resource_root = root_dir ? root_dir : "";
}

// ---------------------------------------------------------------------------
// Texture helpers (Impl members)
// ---------------------------------------------------------------------------
TextureHandle Renderer::Impl::alloc_texture_slot(int w, int h, bool r8) {
    GpuTexture t;
    if (!create_default_texture(device.Get(), w, h, r8, &t.res)) {
        spdlog::error("[Renderer] texture allocation failed ({}x{})", w, h);
        return kInvalidTexture;
    }
    t.w = w;
    t.h = h;
    t.r8 = r8;
    t.valid = true;
    t.state = D3D12_RESOURCE_STATE_COPY_DEST;

    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = r8 ? DXGI_FORMAT_R8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;

    int slot;
    if (!free_texture_slots.empty()) {
        slot = free_texture_slots.back();
        free_texture_slots.pop_back();
    } else {
        slot = static_cast<int>(textures.size());
        if (slot >= kSrvHeapSize) {
            spdlog::error("[Renderer] SRV heap exhausted ({} textures)", kSrvHeapSize);
            return kInvalidTexture;
        }
        textures.emplace_back();
    }
    device->CreateShaderResourceView(t.res.Get(), &srv, srv_cpu(slot));
    textures[slot] = std::move(t);
    return static_cast<TextureHandle>(slot + 1);  // 0 = invalid
}

void Renderer::Impl::queue_upload(TextureHandle tex,
                                  const std::uint8_t* data, int h, int row_pitch) {
    const int slot = static_cast<int>(tex) - 1;
    if (slot < 0 || slot >= static_cast<int>(textures.size())) return;
    const GpuTexture& t = textures[slot];
    if (!t.valid || !data) return;

    const UINT64 bytes = static_cast<UINT64>(row_pitch) * h;
    D3D12_RESOURCE_DESC ud = buffer_desc(bytes);
    D3D12_HEAP_PROPERTIES hp = heap_upload();
    ComPtr<ID3D12Resource> upload;
    if (FAILED(device->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &ud, D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr, IID_PPV_ARGS(&upload)))) {
        spdlog::error("[Renderer] upload buffer allocation failed");
        return;
    }
    void* p = nullptr;
    upload->Map(0, nullptr, &p);
    const auto* src = data;
    auto* dst = static_cast<std::uint8_t*>(p);
    for (int y = 0; y < h; ++y) {
        std::memcpy(dst, src, static_cast<size_t>(row_pitch));
        src += row_pitch;
        dst += row_pitch;
    }
    upload->Unmap(0, nullptr);
    pending_uploads.push_back({upload, slot, static_cast<UINT>(row_pitch)});
}

TextureHandle Renderer::load_texture(const char* path) {
    if (!impl_ || !impl_->ready || !path) return kInvalidTexture;
    auto& d = *impl_;

    std::string full = path;
    const bool absolute =
        full.size() >= 2 && ((full[1] == ':' && ((full[0] & ~0x20) >= 'A' && (full[0] & ~0x20) <= 'Z')) ||
                             full[0] == '/' || full[0] == '\\');
    if (!absolute && !d.resource_root.empty()) {
        full = d.resource_root + "/" + full;
    }

    std::wstring wpath = utf8_to_wide(full);
    ComPtr<IWICBitmapDecoder> decoder;
    HRESULT hr = d.wic->CreateDecoderFromFilename(
        wpath.c_str(), nullptr, GENERIC_READ,
        WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr)) {
        spdlog::error("[Renderer] WIC decode failed for '{}': 0x{:08X}",
                      full, static_cast<unsigned>(hr));
        return kInvalidTexture;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) return kInvalidTexture;

    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    if (w == 0 || h == 0 || w > 8192 || h > 8192) return kInvalidTexture;

    ComPtr<IWICFormatConverter> conv;
    if (FAILED(d.wic->CreateFormatConverter(&conv))) return kInvalidTexture;
    hr = conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
                          WICBitmapDitherTypeNone, nullptr, 0.0,
                          WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) return kInvalidTexture;

    std::vector<std::uint8_t> px(static_cast<size_t>(w) * h * 4);
    if (FAILED(conv->CopyPixels(nullptr, w * 4,
                                static_cast<UINT>(px.size()), px.data()))) {
        return kInvalidTexture;
    }

    TextureHandle tex = d.alloc_texture_slot(static_cast<int>(w), static_cast<int>(h), false);
    if (tex == kInvalidTexture) return kInvalidTexture;
    d.queue_upload(tex, px.data(), static_cast<int>(h), static_cast<int>(w * 4));

    if (d.in_frame) {
        auto ups = d.process_pending_uploads(d.lists[d.frame].Get());
        for (auto& u : ups) d.frame_uploads[d.frame].push_back(u);
    } else {
        d.submit_immediate();
    }
    spdlog::debug("[Renderer] loaded texture '{}' {}x{} (handle {})", full, w, h, tex);
    return tex;
}

TextureHandle Renderer::load_texture_mem(const void* data, std::size_t size) {
    if (!impl_ || !impl_->ready || !data || size == 0) return kInvalidTexture;
    auto& d = *impl_;

    ComPtr<IStream> stream;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) {
        spdlog::error("[Renderer] CreateStreamOnHGlobal failed");
        return kInvalidTexture;
    }
    ULONG written = 0;
    if (FAILED(stream->Write(data, static_cast<ULONG>(size), &written))) {
        return kInvalidTexture;
    }
    LARGE_INTEGER zero{};
    stream->Seek(zero, STREAM_SEEK_SET, nullptr);

    ComPtr<IWICBitmapDecoder> decoder;
    HRESULT hr = d.wic->CreateDecoderFromStream(
        stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr)) {
        spdlog::error("[Renderer] WIC stream decode failed: 0x{:08X}",
                      static_cast<unsigned>(hr));
        return kInvalidTexture;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) return kInvalidTexture;

    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    if (w == 0 || h == 0 || w > 8192 || h > 8192) return kInvalidTexture;

    ComPtr<IWICFormatConverter> conv;
    if (FAILED(d.wic->CreateFormatConverter(&conv))) return kInvalidTexture;
    hr = conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
                          WICBitmapDitherTypeNone, nullptr, 0.0,
                          WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) return kInvalidTexture;

    std::vector<std::uint8_t> px(static_cast<size_t>(w) * h * 4);
    if (FAILED(conv->CopyPixels(nullptr, w * 4,
                                static_cast<UINT>(px.size()), px.data()))) {
        return kInvalidTexture;
    }

    TextureHandle tex = d.alloc_texture_slot(static_cast<int>(w), static_cast<int>(h), false);
    if (tex == kInvalidTexture) return kInvalidTexture;
    d.queue_upload(tex, px.data(), static_cast<int>(h), static_cast<int>(w * 4));

    if (d.in_frame) {
        auto ups = d.process_pending_uploads(d.lists[d.frame].Get());
        for (auto& u : ups) d.frame_uploads[d.frame].push_back(u);
    } else {
        d.submit_immediate();
    }
    spdlog::debug("[Renderer] loaded texture from memory {}x{} (handle {})", w, h, tex);
    return tex;
}

TextureHandle Renderer::create_texture_rgba(int w, int h, const std::uint8_t* rgba) {
    if (!impl_ || !impl_->ready || !rgba || w <= 0 || h <= 0) return kInvalidTexture;
    auto& d = *impl_;
    TextureHandle tex = d.alloc_texture_slot(w, h, false);
    if (tex == kInvalidTexture) return kInvalidTexture;
    d.queue_upload(tex, rgba, h, w * 4);
    if (d.in_frame) {
        auto ups = d.process_pending_uploads(d.lists[d.frame].Get());
        for (auto& u : ups) d.frame_uploads[d.frame].push_back(u);
    } else {
        d.submit_immediate();
    }
    return tex;
}

void Renderer::update_texture_rgba(TextureHandle tex, const std::uint8_t* rgba) {
    if (!impl_ || !impl_->ready || !rgba || tex == kInvalidTexture) return;
    auto& d = *impl_;
    const int slot = static_cast<int>(tex) - 1;
    if (slot < 0 || slot >= static_cast<int>(d.textures.size())) return;
    auto& t = d.textures[slot];
    if (!t.valid || t.r8) return;  // only RGBA textures can be updated
    d.queue_upload(tex, rgba, t.h, t.w * 4);
    if (d.in_frame) {
        auto ups = d.process_pending_uploads(d.lists[d.frame].Get());
        for (auto& u : ups) d.frame_uploads[d.frame].push_back(u);
    } else {
        d.submit_immediate();
    }
}

void Renderer::texture_size(TextureHandle tex, int& out_w, int& out_h) const {
    out_w = out_h = 0;
    if (!impl_) return;
    const int slot = static_cast<int>(tex) - 1;
    if (slot < 0 || slot >= static_cast<int>(impl_->textures.size())) return;
    const auto& t = impl_->textures[slot];
    if (!t.valid) return;
    out_w = t.w;
    out_h = t.h;
}

void Renderer::release_texture(TextureHandle tex) {
    if (!impl_) return;
    auto& d = *impl_;
    const int slot = static_cast<int>(tex) - 1;
    if (slot < 0 || slot >= static_cast<int>(d.textures.size())) return;
    GpuTexture& t = d.textures[slot];
    if (!t.valid) return;
    t.res.Reset();
    t.valid = false;
    d.free_texture_slots.push_back(slot);
}

// ---------------------------------------------------------------------------
// Fonts (Impl members)
// ---------------------------------------------------------------------------
FontHandle Renderer::load_font(const char* path_or_family, float size_px) {
    if (!impl_ || !impl_->fonts) return kInvalidFont;
    return impl_->fonts->load_font(path_or_family, size_px);
}

FontHandle Renderer::load_font_sdf(const char* path_or_family, float size_px, float spread) {
    if (!impl_ || !impl_->fonts) return kInvalidFont;
    return impl_->fonts->load_font_sdf(path_or_family, size_px, spread);
}

// Make sure every atlas of `font` has a GPU texture and is up to date.
void Renderer::Impl::ensure_font_atlas(FontHandle font) {
    if (!fonts || font == kInvalidFont) return;
    const size_t fi = static_cast<size_t>(font - 1);
    if (font_atlases.size() <= fi) font_atlases.resize(fi + 1);
    auto& atlases = font_atlases[fi];

    const int count = fonts->atlas_count(font);
    if (static_cast<int>(atlases.size()) < count) atlases.resize(count, kInvalidTexture);

    bool queued = false;
    for (int i = 0; i < count; ++i) {
        int w = 0, h = 0;
        bool dirty = false;
        const std::uint8_t* px = fonts->atlas_pixels(font, i, w, h, dirty);
        if (!px) continue;

        TextureHandle htex = atlases[static_cast<size_t>(i)];
        if (htex == kInvalidTexture) {
            htex = alloc_texture_slot(w, h, true);
            atlases[static_cast<size_t>(i)] = htex;
            queue_upload(htex, px, h, w);
            dirty = true;
        } else if (dirty) {
            queue_upload(htex, px, h, w);
        }
        if (dirty) fonts->mark_atlas_uploaded(font, i);
        queued = true;
    }
    if (queued) {
        auto ups = process_pending_uploads(lists[frame].Get());
        for (auto& u : ups) frame_uploads[frame].push_back(u);
    }
}

TextureHandle Renderer::Impl::font_atlas_handle(FontHandle font, int atlas_idx) {
    const size_t fi = static_cast<size_t>(font - 1);
    if (fi >= font_atlases.size()) return kInvalidTexture;
    if (atlas_idx < 0 || static_cast<size_t>(atlas_idx) >= font_atlases[fi].size()) {
        return kInvalidTexture;
    }
    return font_atlases[fi][static_cast<size_t>(atlas_idx)];
}

void Renderer::Impl::draw_text_impl(FontHandle font, const char* text,
                                    float x, float y, float size,
                                    const Color& c, float max_width) {
    if (!fonts || !text || font == kInvalidFont) return;

    spdlog::debug("[Render] draw_text_impl: font={} text='{}' size={} max_width={}",
                  font, text, size, max_width);
    spdlog::debug("[Render]   is_sdf={} line_h={:.2f} scale={:.4f} ascent={:.2f}",
                 fonts->is_sdf_font(font), fonts->line_height(font),
                 (size > 0.0f) ? size / fonts->line_height(font) : 1.0f,
                 fonts->ascent(font) * ((size > 0.0f) ? size / fonts->line_height(font) : 1.0f));

    // Check if the font is SDF (Phase 5) — if so, use SDF rendering path.
    const bool is_sdf = fonts->is_sdf_font(font);
    const DrawType dt = is_sdf ? DrawType::Sdf : DrawType::Text;

    // Pass 1: eagerly rasterize every glyph so the atlas (and its GPU texture)
    // is fully populated before we upload it — otherwise text lags a frame.
    {
        const char* q = text;
        while (*q) {
            if (*q == '\n' || *q == '\r') {
                if (*q == '\r' && q[1] == '\n') ++q;
                ++q;
                continue;
            }
            const std::uint32_t cp = decode_utf8(q);
            if (cp != 0) {
                if (is_sdf) fonts->get_glyph_sdf(font, cp);
                else        fonts->get_glyph(font, cp);
            }
        }
    }
    ensure_font_atlas(font);

    const float line_h = fonts->line_height(font);
    const float scale  = (size > 0.0f) ? size / line_h : 1.0f;
    const float ascent = fonts->ascent(font) * scale;

    float pen_x = x;
    float pen_y = y + ascent;  // baseline of the current line

    const char* p = text;
    while (*p) {
        if (*p == '\n' || *p == '\r') {
            if (*p == '\r' && p[1] == '\n') ++p;
            ++p;
            pen_x = x;
            pen_y += line_h * scale;
            continue;
        }
        const std::uint32_t cp = decode_utf8(p);
        if (cp == 0) continue;

        const GlyphInfo g = is_sdf ? fonts->get_glyph_sdf(font, cp)
                                   : fonts->get_glyph(font, cp);
        if (!g.valid) continue;

        if (max_width > 0.0f && (pen_x - x) + g.advance * scale > max_width &&
            (pen_x - x) > 0.01f) {
            pen_x = x;
            pen_y += line_h * scale;
        }

        const float gw = static_cast<float>(g.width) * scale;
        const float gh = static_cast<float>(g.height) * scale;
        const float gx = pen_x + static_cast<float>(g.bearing_x) * scale;
        const float gy = pen_y + static_cast<float>(g.bearing_y) * scale;
        const TextureHandle atex = font_atlas_handle(font, g.atlas);
        spdlog::debug("[Render]   glyph U+{:04X} at={} atlas={} atex={} gx={:.1f} gy={:.1f} gw={:.1f} gh={:.1f} valid={}",
                      cp, g.atlas, g.atlas, atex, gx, gy, gw, gh, g.valid);
        if (atex != kInvalidTexture) {
            push_quad(dt, atex,
                      gx, gy, gx + gw, gy + gh,
                      g.u0, g.v0, g.u1, g.v1, c);
        } else {
            spdlog::warn("[Render]   glyph U+{:04X} SKIPPED: atlas texture invalid", cp);
        }
        pen_x += static_cast<float>(g.advance) * scale;
    }
}

// ---------------------------------------------------------------------------
// init / shutdown
// ---------------------------------------------------------------------------
bool Renderer::init(void* hwnd, int w, int h, bool vsync) {
    impl_ = std::make_unique<Impl>();
    auto& d = *impl_;
    d.hwnd   = static_cast<HWND>(hwnd);
    d.width  = w;
    d.height = h;
    d.vsync  = vsync;
    d.textures.emplace_back();  // slot 0 = invalid

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
        spdlog::error("[Renderer] CoInitializeEx failed: 0x{:08X}", static_cast<unsigned>(hr));
        return false;
    }
    d.com_initialized = (hr == S_OK);

    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d.wic)))) {
        spdlog::error("[Renderer] WIC factory creation failed");
        return false;
    }

    // ---- Device -----------------------------------------------------------
    hr = D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&d.device));
    if (FAILED(hr)) {
        spdlog::error("[Renderer] D3D12CreateDevice failed: 0x{:08X}", static_cast<unsigned>(hr));
        return false;
    }

    // ---- Factory + swap chain --------------------------------------------
    hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&d.factory));
    if (FAILED(hr)) {
        spdlog::error("[Renderer] CreateDXGIFactory2 failed: 0x{:08X}", static_cast<unsigned>(hr));
        return false;
    }

    BOOL allow_tearing = FALSE;
    {
        ComPtr<IDXGIFactory5> factory5;
        if (SUCCEEDED(d.factory.As(&factory5)) &&
            SUCCEEDED(factory5->CheckFeatureSupport(
                DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow_tearing,
                sizeof(allow_tearing)))) {
            d.tearing_ok = (allow_tearing == TRUE);
        }
    }

    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type  = D3D12_COMMAND_LIST_TYPE_DIRECT;
    qd.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    if (FAILED(d.device->CreateCommandQueue(&qd, IID_PPV_ARGS(&d.queue)))) {
        spdlog::error("[Renderer] CreateCommandQueue failed");
        return false;
    }

    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width       = static_cast<UINT>(w);
    sd.Height      = static_cast<UINT>(h);
    sd.Format      = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.Stereo      = FALSE;
    sd.SampleDesc  = {1, 0};
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = kFrameCount;
    sd.Scaling     = DXGI_SCALING_STRETCH;
    sd.SwapEffect  = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode   = DXGI_ALPHA_MODE_UNSPECIFIED;
    sd.Flags       = d.tearing_ok ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

    ComPtr<IDXGISwapChain1> sc1;
    hr = d.factory->CreateSwapChainForHwnd(d.queue.Get(), d.hwnd, &sd, nullptr, nullptr, &sc1);
    if (FAILED(hr)) {
        spdlog::error("[Renderer] CreateSwapChainForHwnd failed: 0x{:08X}", static_cast<unsigned>(hr));
        return false;
    }
    sc1.As(&d.swapchain);
    d.factory->MakeWindowAssociation(d.hwnd, DXGI_MWA_NO_ALT_ENTER);

    // ---- Fence ------------------------------------------------------------
    d.fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!d.fence_event) {
        spdlog::error("[Renderer] CreateEvent failed");
        return false;
    }
    if (FAILED(d.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&d.fence)))) {
        spdlog::error("[Renderer] CreateFence failed");
        return false;
    }

    // ---- Allocators / command lists ---------------------------------------
    for (UINT i = 0; i < kFrameCount; ++i) {
        if (FAILED(d.device->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&d.allocators[i])))) {
            spdlog::error("[Renderer] CreateCommandAllocator({}) failed", i);
            return false;
        }
        if (FAILED(d.device->CreateCommandList(
                0, D3D12_COMMAND_LIST_TYPE_DIRECT, d.allocators[i].Get(),
                nullptr, IID_PPV_ARGS(&d.lists[i])))) {
            spdlog::error("[Renderer] CreateCommandList({}) failed", i);
            return false;
        }
        d.lists[i]->Close();
    }

    // ---- Descriptor heaps -------------------------------------------------
    D3D12_DESCRIPTOR_HEAP_DESC rtv_desc{};
    rtv_desc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtv_desc.NumDescriptors = kFrameCount;
    if (FAILED(d.device->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&d.rtv_heap)))) {
        spdlog::error("[Renderer] RTV heap creation failed");
        return false;
    }
    d.rtv_inc = d.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    D3D12_DESCRIPTOR_HEAP_DESC srv_desc{};
    srv_desc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srv_desc.NumDescriptors = kSrvHeapSize;
    srv_desc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(d.device->CreateDescriptorHeap(&srv_desc, IID_PPV_ARGS(&d.srv_heap)))) {
        spdlog::error("[Renderer] SRV heap creation failed");
        return false;
    }
    d.srv_inc = d.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    // ---- Root signature ---------------------------------------------------
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[0].Descriptor.ShaderRegister = 0;
    params[0].Descriptor.RegisterSpace  = 0;
    params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_VERTEX;

    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors                    = 1;
    range.BaseShaderRegister                = 0;
    range.RegisterSpace                     = 0;
    range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    params[1].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable.NumDescriptorRanges = 1;
    params[1].DescriptorTable.pDescriptorRanges  = &range;
    params[1].ShaderVisibility          = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter         = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU       = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressV       = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressW       = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxAnisotropy  = 1;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    sampler.MaxLOD         = D3D12_FLOAT32_MAX;
    sampler.ShaderRegister = 0;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_ROOT_SIGNATURE_DESC rs_desc{};
    rs_desc.NumParameters     = 2;
    rs_desc.pParameters       = params;
    rs_desc.NumStaticSamplers = 1;
    rs_desc.pStaticSamplers   = &sampler;
    rs_desc.Flags             = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

    ComPtr<ID3DBlob> rs_blob, rs_err;
    hr = D3D12SerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &rs_blob, &rs_err);
    if (FAILED(hr)) {
        spdlog::error("[Renderer] SerializeRootSignature failed: 0x{:08X}", static_cast<unsigned>(hr));
        return false;
    }
    if (FAILED(d.device->CreateRootSignature(
            0, rs_blob->GetBufferPointer(), rs_blob->GetBufferSize(),
            IID_PPV_ARGS(&d.root_sig)))) {
        spdlog::error("[Renderer] CreateRootSignature failed");
        return false;
    }

    // ---- Shaders + PSOs ---------------------------------------------------
    ComPtr<ID3DBlob> vs, ps_tex, ps_text;
    if (!compile_shader(kShaderSource, "vs_main", "vs_5_0", vs) ||
        !compile_shader(kShaderSource, "ps_texture", "ps_5_0", ps_tex) ||
        !compile_shader(kShaderSource, "ps_text", "ps_5_0", ps_text)) {
        return false;
    }

    D3D12_INPUT_ELEMENT_DESC layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    };

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature        = d.root_sig.Get();
    pso.VS                    = {vs->GetBufferPointer(), vs->GetBufferSize()};
    pso.PS                    = {ps_tex->GetBufferPointer(), ps_tex->GetBufferSize()};
    pso.InputLayout           = {layout, 3};
    pso.RasterizerState       = rasterizer_default();
    pso.BlendState            = blend_alpha();
    pso.SampleMask            = UINT_MAX;
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets      = 1;
    pso.RTVFormats[0]         = DXGI_FORMAT_R8G8B8A8_UNORM;
    pso.SampleDesc            = {1, 0};

    if (FAILED(d.device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&d.pso_texture)))) {
        spdlog::error("[Renderer] PSO (texture) creation failed");
        return false;
    }
    pso.PS = {ps_text->GetBufferPointer(), ps_text->GetBufferSize()};
    if (FAILED(d.device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&d.pso_text)))) {
        spdlog::error("[Renderer] PSO (text) creation failed");
        return false;
    }

    // Compile the SDF pixel shader and create the SDF PSO (Phase 5).
    ComPtr<ID3DBlob> ps_sdf;
    if (compile_shader(kShaderSource, "ps_sdf", "ps_5_0", ps_sdf)) {
        pso.PS = {ps_sdf->GetBufferPointer(), ps_sdf->GetBufferSize()};
        if (FAILED(d.device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&d.pso_sdf)))) {
            spdlog::warn("[Renderer] PSO (SDF) creation failed; SDF text disabled");
        }
    }

    // ---- Per-frame CB + dynamic VB ----------------------------------------
    D3D12_HEAP_PROPERTIES up_heap = heap_upload();

    D3D12_RESOURCE_DESC cb_desc = buffer_desc(kCbRegionBytes * kFrameCount);
    if (FAILED(d.device->CreateCommittedResource(
            &up_heap, D3D12_HEAP_FLAG_NONE, &cb_desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&d.cb)))) {
        spdlog::error("[Renderer] CB allocation failed");
        return false;
    }
    d.cb->Map(0, nullptr, reinterpret_cast<void**>(&d.cb_map));

    const UINT64 vb_bytes = static_cast<UINT64>(kMaxVertsPerFrame) * sizeof(QuadVertex);
    D3D12_RESOURCE_DESC vb_desc = buffer_desc(vb_bytes * kFrameCount);
    if (FAILED(d.device->CreateCommittedResource(
            &up_heap, D3D12_HEAP_FLAG_NONE, &vb_desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&d.vb)))) {
        spdlog::error("[Renderer] VB allocation failed");
        return false;
    }
    d.vb->Map(0, nullptr, reinterpret_cast<void**>(&d.vb_map));

    // ---- Saturation post-process pipeline --------------------------------
    {
        ComPtr<ID3DBlob> pvs, pps;
        if (!compile_shader(kPostShaderSource, "vs_post", "vs_5_0", pvs) ||
            !compile_shader(kPostShaderSource, "ps_post", "ps_5_0", pps)) {
            spdlog::error("[Renderer] saturation shader compile failed");
        } else {
            D3D12_ROOT_PARAMETER pparam[2]{};
            pparam[0].ParameterType               = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            pparam[0].DescriptorTable.NumDescriptorRanges = 1;
            D3D12_DESCRIPTOR_RANGE prange{};
            prange.RangeType                 = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            prange.NumDescriptors            = 1;
            prange.BaseShaderRegister        = 0;
            prange.RegisterSpace             = 0;
            prange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
            pparam[0].DescriptorTable.pDescriptorRanges = &prange;
            pparam[0].ShaderVisibility       = D3D12_SHADER_VISIBILITY_PIXEL;

            pparam[1].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            pparam[1].Descriptor.ShaderRegister = 0;
            pparam[1].Descriptor.RegisterSpace  = 0;
            pparam[1].ShaderVisibility           = D3D12_SHADER_VISIBILITY_PIXEL;

            D3D12_STATIC_SAMPLER_DESC psamp{};
            psamp.Filter         = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
            psamp.AddressU       = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            psamp.AddressV       = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            psamp.AddressW       = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            psamp.MaxAnisotropy  = 1;
            psamp.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
            psamp.MaxLOD         = D3D12_FLOAT32_MAX;
            psamp.ShaderRegister = 0;
            psamp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

            D3D12_ROOT_SIGNATURE_DESC prs{};
            prs.NumParameters     = 2;
            prs.pParameters       = pparam;
            prs.NumStaticSamplers = 1;
            prs.pStaticSamplers   = &psamp;
            prs.Flags             = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

            ComPtr<ID3DBlob> rs_blob2, rs_err2;
            HRESULT phr = D3D12SerializeRootSignature(&prs, D3D_ROOT_SIGNATURE_VERSION_1,
                                                     &rs_blob2, &rs_err2);
            if (FAILED(phr)) {
                spdlog::error("[Renderer] saturation root signature serialize failed: 0x{:08X}",
                              static_cast<unsigned>(phr));
            } else if (FAILED(d.device->CreateRootSignature(
                    0, rs_blob->GetBufferPointer(), rs_blob->GetBufferSize(),
                    IID_PPV_ARGS(&d.post_root_sig)))) {
                spdlog::error("[Renderer] saturation root signature creation failed");
            } else {
                D3D12_BLEND_DESC ob{};
                ob.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
                D3D12_GRAPHICS_PIPELINE_STATE_DESC ppso{};
                ppso.pRootSignature        = d.post_root_sig.Get();
                ppso.VS                    = {pvs->GetBufferPointer(), pvs->GetBufferSize()};
                ppso.PS                    = {pps->GetBufferPointer(), pps->GetBufferSize()};
                ppso.InputLayout           = {nullptr, 0};
                ppso.RasterizerState       = rasterizer_default();
                ppso.BlendState            = ob;
                ppso.SampleMask            = UINT_MAX;
                ppso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
                ppso.NumRenderTargets      = 1;
                ppso.RTVFormats[0]         = DXGI_FORMAT_R8G8B8A8_UNORM;
                ppso.SampleDesc            = {1, 0};
                if (FAILED(d.device->CreateGraphicsPipelineState(
                        &ppso, IID_PPV_ARGS(&d.pso_post)))) {
                    spdlog::error("[Renderer] saturation PSO creation failed");
                }
            }
        }
        // Dedicated CB (root CBV) carrying the saturation factor.
        D3D12_RESOURCE_DESC cb_desc2 = buffer_desc(256);
        if (FAILED(d.device->CreateCommittedResource(
                &up_heap, D3D12_HEAP_FLAG_NONE, &cb_desc2,
                D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&d.post_cb)))) {
            spdlog::error("[Renderer] post CB allocation failed");
        } else {
            d.post_cb->Map(0, nullptr, reinterpret_cast<void**>(&d.post_cb_map));
        }
    }

    // ---- Back buffers -----------------------------------------------------
    if (!d.resize_buffers(w, h)) return false;
    d.create_post_target(w, h);
    d.update_post_cb();   // neutral filters -> identity (scene presented untouched)

    // ---- 1x1 white texture for solid-color rects --------------------------
    d.white_texture = d.alloc_texture_slot(1, 1, false);
    if (d.white_texture != kInvalidTexture) {
        static const std::uint8_t white_px[4] = {255, 255, 255, 255};
        d.queue_upload(d.white_texture, white_px, 1, 4);
        d.submit_immediate();
    }

    spdlog::info("[Renderer] DX12 ready: {}x{} vsync={} frames={}", w, h, vsync, kFrameCount);
    d.ready = true;
    return true;
}

void Renderer::shutdown() {
    if (!impl_) return;
    auto& d = *impl_;
    if (d.ready) d.wait_for_gpu();
    if (d.cb_map) { d.cb->Unmap(0, nullptr); d.cb_map = nullptr; }
    if (d.vb_map) { d.vb->Unmap(0, nullptr); d.vb_map = nullptr; }
    if (d.fence_event) { CloseHandle(d.fence_event); d.fence_event = nullptr; }
    if (d.com_initialized) CoUninitialize();
    impl_.reset();
}

// ---------------------------------------------------------------------------
// Frame control
// ---------------------------------------------------------------------------
void Renderer::begin_frame() {
    if (!impl_ || !impl_->ready) return;
    auto& d = *impl_;
    d.frame = d.back_index();
    d.wait_frame(d.frame);
    d.frame_uploads[d.frame].clear();  // previous pass of this frame is done

    if (FAILED(d.allocators[d.frame]->Reset())) {
        spdlog::error("[Renderer] allocator reset failed");
        return;
    }
    if (FAILED(d.lists[d.frame]->Reset(d.allocators[d.frame].Get(), nullptr))) {
        spdlog::error("[Renderer] command list reset failed");
        return;
    }

    auto* cl = d.lists[d.frame].Get();
    cl->SetGraphicsRootSignature(d.root_sig.Get());
    cl->SetGraphicsRootConstantBufferView(
        0, d.cb->GetGPUVirtualAddress() + d.frame * kCbRegionBytes);
    auto* cb_data = reinterpret_cast<float*>(d.cb_map + d.frame * (kCbRegionBytes / 4));
    cb_data[0] = static_cast<float>(d.width);
    cb_data[1] = static_cast<float>(d.height);

    // Execute uploads queued since the last begin_frame.
    auto ups = d.process_pending_uploads(cl);
    for (auto& u : ups) d.frame_uploads[d.frame].push_back(u);

    D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(d.width),
                      static_cast<float>(d.height), 0.0f, 1.0f};
    D3D12_RECT scissor{0, 0, d.width, d.height};
    cl->RSSetViewports(1, &vp);
    cl->RSSetScissorRects(1, &scissor);

    D3D12_CPU_DESCRIPTOR_HANDLE rtv;
    if (d.filters_.active() && d.post_tex && d.pso_post && d.post_root_sig) {
        // Render the scene into the offscreen post target; the saturation
        // pass runs in end_frame() right before presenting.
        if (d.post_state != D3D12_RESOURCE_STATE_RENDER_TARGET) {
            D3D12_RESOURCE_BARRIER b = transition(d.post_tex.Get(), d.post_state,
                                                  D3D12_RESOURCE_STATE_RENDER_TARGET);
            cl->ResourceBarrier(1, &b);
            d.post_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
        }
        rtv = d.post_rtv;
    } else {
        D3D12_RESOURCE_BARRIER barrier = transition(
            d.back_buffers[d.frame].Get(),
            D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        cl->ResourceBarrier(1, &barrier);
        rtv = d.rtv_handles[d.frame];
    }
    cl->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    const float cc[4] = {d.clear_color.r, d.clear_color.g,
                         d.clear_color.b, d.clear_color.a};
    cl->ClearRenderTargetView(rtv, cc, 0, nullptr);

    d.current_type    = DrawType::None;
    d.current_texture = kInvalidTexture;
    d.vert_start      = 0;
    d.vert_count      = 0;
    d.in_frame        = true;
}

void Renderer::end_frame() {
    if (!impl_ || !impl_->ready) return;
    auto& d = *impl_;
    d.flush_batch();

    auto* cl = d.lists[d.frame].Get();

    if (d.filters_.active() && d.post_tex && d.pso_post && d.post_root_sig) {
        // Apply saturation: sample the offscreen scene into the back buffer.
        D3D12_RESOURCE_BARRIER b0 = transition(d.back_buffers[d.frame].Get(),
            D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        cl->ResourceBarrier(1, &b0);

        if (d.post_state != D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) {
            D3D12_RESOURCE_BARRIER b1 = transition(d.post_tex.Get(), d.post_state,
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            cl->ResourceBarrier(1, &b1);
            d.post_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        }

        cl->SetGraphicsRootSignature(d.post_root_sig.Get());
        cl->SetDescriptorHeaps(1, d.srv_heap.GetAddressOf());
        cl->SetGraphicsRootDescriptorTable(0, d.srv_gpu(d.post_srv_slot));
        cl->SetGraphicsRootConstantBufferView(1, d.post_cb->GetGPUVirtualAddress());

        D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(d.width),
                          static_cast<float>(d.height), 0.0f, 1.0f};
        D3D12_RECT sc{0, 0, d.width, d.height};
        cl->RSSetViewports(1, &vp);
        cl->RSSetScissorRects(1, &sc);
        cl->OMSetRenderTargets(1, &d.rtv_handles[d.frame], FALSE, nullptr);
        const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        cl->ClearRenderTargetView(d.rtv_handles[d.frame], black, 0, nullptr);
        cl->SetPipelineState(d.pso_post.Get());
        cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cl->DrawInstanced(3, 1, 0, 0);   // fullscreen triangle

        D3D12_RESOURCE_BARRIER b2 = transition(d.back_buffers[d.frame].Get(),
            D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        cl->ResourceBarrier(1, &b2);
    } else {
        D3D12_RESOURCE_BARRIER barrier = transition(
            d.back_buffers[d.frame].Get(),
            D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        cl->ResourceBarrier(1, &barrier);
    }

    if (FAILED(cl->Close())) {
        spdlog::error("[Renderer] command list close failed");
        return;
    }

    ID3D12CommandList* lists[] = {cl};
    d.queue->ExecuteCommandLists(1, lists);

    const UINT sync  = d.vsync ? 1 : 0;
    const UINT flags = (sync || !d.tearing_ok) ? 0 : DXGI_PRESENT_ALLOW_TEARING;
    d.swapchain->Present(sync, flags);

    ++d.fence_value;
    d.queue->Signal(d.fence.Get(), d.fence_value);
    d.fence_values[d.frame] = d.fence_value;
    d.in_frame = false;
}

void Renderer::resize(int width, int height) {
    if (!impl_ || !impl_->ready) return;
    auto& d = *impl_;
    if (width <= 0 || height <= 0) return;
    if (width == d.width && height == d.height) return;
    if (d.in_frame) {
        d.width  = width;
        d.height = height;
        return;
    }
    d.wait_for_gpu();
    if (!d.resize_buffers(width, height)) return;
    d.create_post_target(width, height);  // keep the offscreen target in sync
    spdlog::info("[Renderer] resized to {}x{}", width, height);
}

int  Renderer::width()  const { return impl_ ? impl_->width  : 0; }
int  Renderer::height() const { return impl_ ? impl_->height : 0; }
void Renderer::set_clear_color(const Color& c) {
    if (impl_) impl_->clear_color = c;
}

void Renderer::set_grayscale(int8_t v) {
    if (!impl_) return;
    impl_->filters_.saturate = 1.0f + static_cast<float>(v) / 128.0f;
    impl_->update_post_cb();
}

int8_t Renderer::grayscale() const {
    if (!impl_) return 0;
    return static_cast<int8_t>((impl_->filters_.saturate - 1.0f) * 128.0f);
}

void Renderer::set_visual_filters(const VisualFilters& vf) {
    if (!impl_) return;
    impl_->filters_ = vf;
    impl_->update_post_cb();
}

VisualFilters Renderer::visual_filters() const {
    return impl_ ? impl_->filters_ : VisualFilters{};
}

bool Renderer::capture_frame(std::vector<std::uint8_t>& out_rgba) {
    if (!impl_ || !impl_->ready) return false;
    auto& d = *impl_;
    d.wait_for_gpu();

    ComPtr<ID3D12Resource> src = d.back_buffers[d.frame];
    if (!src) return false;
    D3D12_RESOURCE_DESC desc = src->GetDesc();

    const UINT64 pitch = (static_cast<UINT64>(desc.Width) * 4 + 255) & ~UINT64(255);
    const UINT64 bytes = pitch * desc.Height;

    D3D12_RESOURCE_DESC rb_desc = buffer_desc(bytes);
    D3D12_HEAP_PROPERTIES rb_heap = heap_readback();
    ComPtr<ID3D12Resource> readback;
    if (FAILED(d.device->CreateCommittedResource(
            &rb_heap, D3D12_HEAP_FLAG_NONE, &rb_desc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) {
        return false;
    }

    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    if (FAILED(d.device->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))) ||
        FAILED(d.device->CreateCommandList(
            0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr,
            IID_PPV_ARGS(&list)))) {
        return false;
    }

    D3D12_RESOURCE_BARRIER b1 = transition(
        src.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->ResourceBarrier(1, &b1);

    D3D12_TEXTURE_COPY_LOCATION dst{};
    dst.pResource        = readback.Get();
    dst.Type             = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint.Offset = 0;
    dst.PlacedFootprint.Footprint.Width   = static_cast<UINT>(desc.Width);
    dst.PlacedFootprint.Footprint.Height  = desc.Height;
    dst.PlacedFootprint.Footprint.Depth   = 1;
    dst.PlacedFootprint.Footprint.RowPitch = static_cast<UINT>(pitch);
    dst.PlacedFootprint.Footprint.Format  = DXGI_FORMAT_R8G8B8A8_UNORM;

    D3D12_TEXTURE_COPY_LOCATION src_loc{};
    src_loc.pResource        = src.Get();
    src_loc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src_loc.SubresourceIndex = 0;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src_loc, nullptr);

    D3D12_RESOURCE_BARRIER b2 = transition(
        src.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
    list->ResourceBarrier(1, &b2);

    list->Close();
    ID3D12CommandList* lists[] = {list.Get()};
    d.queue->ExecuteCommandLists(1, lists);
    d.wait_for_gpu();

    void* p = nullptr;
    if (FAILED(readback->Map(0, nullptr, &p))) return false;
    out_rgba.resize(static_cast<size_t>(desc.Width) * desc.Height * 4);
    const auto* src_row = static_cast<const std::uint8_t*>(p);
    auto* dst_row = out_rgba.data();
    const UINT64 line = static_cast<UINT64>(desc.Width) * 4;
    for (UINT y = 0; y < desc.Height; ++y) {
        std::memcpy(dst_row, src_row, static_cast<size_t>(line));
        src_row += pitch;
        dst_row += line;
    }
    readback->Unmap(0, nullptr);
    return true;
}

// ---------------------------------------------------------------------------
// Draw API
// ---------------------------------------------------------------------------
void Renderer::draw_rect(float x, float y, float w, float h, const Color& c) {
    if (!impl_ || !impl_->ready || w <= 0.0f || h <= 0.0f) return;
    if (impl_->white_texture == kInvalidTexture) return;
    impl_->push_quad(DrawType::Texture, impl_->white_texture,
                     x, y, x + w, y + h, 0.0f, 0.0f, 1.0f, 1.0f, c);
}

void Renderer::draw_texture(TextureHandle tex, float x, float y, float w, float h) {
    draw_texture(tex, x, y, w, h, Color::kWhite);
}

void Renderer::draw_texture(TextureHandle tex, float x, float y, float w, float h,
                            const Color& tint) {
    if (!impl_ || !impl_->ready) return;
    if (w <= 0.0f || h <= 0.0f) {
        int tw = 0, th = 0;
        texture_size(tex, tw, th);
        if (tw <= 0 || th <= 0) return;
        if (w <= 0.0f) w = static_cast<float>(tw);
        if (h <= 0.0f) h = static_cast<float>(th);
    }
    impl_->push_quad(DrawType::Texture, tex,
                     x, y, x + w, y + h, 0.0f, 0.0f, 1.0f, 1.0f, tint);
}

void Renderer::draw_texture_rot(TextureHandle tex, float x, float y, float w, float h,
                                float angle_deg, const Color& tint) {
    if (!impl_ || !impl_->ready || tex == kInvalidTexture) return;
    if (w <= 0.0f || h <= 0.0f) {
        int tw = 0, th = 0;
        texture_size(tex, tw, th);
        if (tw <= 0 || th <= 0) return;
        if (w <= 0.0f) w = static_cast<float>(tw);
        if (h <= 0.0f) h = static_cast<float>(th);
    }
    const float cx  = x + w * 0.5f;
    const float cy  = y + h * 0.5f;
    const float rad = angle_deg * 3.14159265f / 180.0f;
    const float cos_a = std::cos(rad);
    const float sin_a = std::sin(rad);
    const float hw = w * 0.5f;
    const float hh = h * 0.5f;

    struct P { float px, py, u, v; };
    const P corners[4] = {
        {-hw, -hh, 0.0f, 0.0f},
        { hw, -hh, 1.0f, 0.0f},
        {-hw,  hh, 0.0f, 1.0f},
        { hw,  hh, 1.0f, 1.0f},
    };
    const int order[6] = {0, 1, 2, 2, 1, 3};
    auto& d = *impl_;
    for (int i = 0; i < 6; ++i) {
        const P& cpt = corners[order[i]];
        const float rx = cpt.px * cos_a - cpt.py * sin_a;
        const float ry = cpt.px * sin_a + cpt.py * cos_a;
        d.push_quad_vertex(DrawType::Texture, tex,
                           cx + rx, cy + ry, cpt.u, cpt.v, tint);
    }
}

void Renderer::draw_nine_slice(TextureHandle tex, float x, float y, float w, float h,
                               const NineSlice& ns, const Color& tint) {
    if (!impl_ || !impl_->ready || tex == kInvalidTexture) return;
    int tw = 0, th = 0;
    texture_size(tex, tw, th);
    if (tw <= 0 || th <= 0) return;

    const float l  = static_cast<float>(std::min(ns.left,   tw));
    const float t  = static_cast<float>(std::min(ns.top,    th));
    const float r  = static_cast<float>(std::min(ns.right,  tw));
    const float b  = static_cast<float>(std::min(ns.bottom, th));
    const float iw = static_cast<float>(tw);
    const float ih = static_cast<float>(th);

    const float src_x[3] = {0.0f, l, iw - r};
    const float src_y[3] = {0.0f, t, ih - b};
    const float dst_x[3] = {x, x + l, x + w - r};
    const float dst_y[3] = {y, y + t, y + h - b};

    for (int gy = 0; gy < 3; ++gy) {
        for (int gx = 0; gx < 3; ++gx) {
            const float sx0 = src_x[gx], sy0 = src_y[gy];
            const float sx1 = src_x[gx + 1], sy1 = src_y[gy + 1];
            if (sx1 <= sx0 || sy1 <= sy0) continue;
            const float dx0 = dst_x[gx], dy0 = dst_y[gy];
            const float dx1 = dst_x[gx + 1], dy1 = dst_y[gy + 1];
            if (dx1 <= dx0 || dy1 <= dy0) continue;
            impl_->push_quad(DrawType::Texture, tex,
                             dx0, dy0, dx1, dy1,
                             sx0 / iw, sy0 / ih, sx1 / iw, sy1 / ih, tint);
        }
    }
}

void Renderer::draw_text(FontHandle font, const char* text, float x, float y) {
    draw_text(font, text, x, y, 0.0f, Color::kWhite);
}

void Renderer::draw_text(FontHandle font, const char* text, float x, float y,
                         float size, const Color& c) {
    if (!impl_ || !impl_->ready || !text) return;
    impl_->draw_text_impl(font, text, x, y, size, c, 0.0f);
}

void Renderer::draw_text_box(FontHandle font, const char* text, float x, float y,
                             float max_width, float size, const Color& c) {
    if (!impl_ || !impl_->ready || !text) return;
    impl_->draw_text_impl(font, text, x, y, size, c, max_width);
}

// ---------------------------------------------------------------------------
// Phase 5: SDF text drawing
// ---------------------------------------------------------------------------
void Renderer::Impl::draw_text_sdf_impl(FontHandle font, const char* text,
                                        float x, float y, float size,
                                        const Color& c, float max_width) {
    if (!fonts || !text || font == kInvalidFont) return;

    // Eagerly rasterize every glyph.
    {
        const char* q = text;
        while (*q) {
            if (*q == '\n' || *q == '\r') {
                if (*q == '\r' && q[1] == '\n') ++q;
                ++q;
                continue;
            }
            const std::uint32_t cp = decode_utf8(q);
            if (cp != 0) fonts->get_glyph_sdf(font, cp);
        }
    }
    ensure_font_atlas(font);

    const float line_h = fonts->line_height(font);
    const float scale  = (size > 0.0f) ? size / line_h : 1.0f;
    const float ascent = fonts->ascent(font) * scale;

    float pen_x = x;
    float pen_y = y + ascent;

    const char* p = text;
    while (*p) {
        if (*p == '\n' || *p == '\r') {
            if (*p == '\r' && p[1] == '\n') ++p;
            ++p;
            pen_x = x;
            pen_y += line_h * scale;
            continue;
        }
        const std::uint32_t cp = decode_utf8(p);
        if (cp == 0) continue;

        const GlyphInfo g = fonts->get_glyph_sdf(font, cp);
        if (!g.valid) continue;

        if (max_width > 0.0f && (pen_x - x) + g.advance * scale > max_width &&
            (pen_x - x) > 0.01f) {
            pen_x = x;
            pen_y += line_h * scale;
        }

        const float gw = static_cast<float>(g.width) * scale;
        const float gh = static_cast<float>(g.height) * scale;
        const float gx = pen_x + static_cast<float>(g.bearing_x) * scale;
        const float gy = pen_y + static_cast<float>(g.bearing_y) * scale;
        const TextureHandle atex = font_atlas_handle(font, g.atlas);
        if (atex != kInvalidTexture) {
            push_quad(DrawType::Sdf, atex,
                      gx, gy, gx + gw, gy + gh,
                      g.u0, g.v0, g.u1, g.v1, c);
        }
        pen_x += static_cast<float>(g.advance) * scale;
    }
}



void Renderer::draw_text_sdf(FontHandle font, const char* text, float x, float y,
                             float size, const Color& c) {
    if (!impl_ || !impl_->ready || !text) return;
    impl_->draw_text_sdf_impl(font, text, x, y, size, c, 0.0f);
}

void Renderer::draw_text_sdf_box(FontHandle font, const char* text, float x, float y,
                                 float max_width, float size, const Color& c) {
    if (!impl_ || !impl_->ready || !text) return;
    impl_->draw_text_sdf_impl(font, text, x, y, size, c, max_width);
}

float Renderer::text_width(FontHandle font, const char* text, float size) const {
    if (!impl_ || !impl_->fonts || !text || font == kInvalidFont) return 0.0f;
    auto& d = *impl_;
    const float line_h = d.fonts->line_height(font);
    const float scale  = (size > 0.0f) ? size / line_h : 1.0f;
    float max_w = 0.0f;
    float cur_w = 0.0f;
    const char* p = text;
    while (*p) {
        if (*p == '\n' || *p == '\r') {
            if (*p == '\r' && p[1] == '\n') ++p;
            ++p;
            max_w = std::max(max_w, cur_w);
            cur_w = 0.0f;
            continue;
        }
        const std::uint32_t cp = decode_utf8(p);
        if (cp == 0) continue;
        const GlyphInfo g = d.fonts->get_glyph(font, cp);
        if (!g.valid) continue;
        cur_w += static_cast<float>(g.advance) * scale;
    }
    return std::max(max_w, cur_w);
}

float Renderer::text_height(FontHandle font, const char* text, float max_width,
                            float size) const {
    if (!impl_ || !impl_->fonts || !text || font == kInvalidFont) return 0.0f;
    auto& d = *impl_;
    const float line_h = d.fonts->line_height(font);
    const float scale  = (size > 0.0f) ? size / line_h : 1.0f;
    float lines = 1.0f;
    float cur_w = 0.0f;
    const char* p = text;
    while (*p) {
        if (*p == '\n' || *p == '\r') {
            if (*p == '\r' && p[1] == '\n') ++p;
            ++p;
            ++lines;
            cur_w = 0.0f;
            continue;
        }
        const std::uint32_t cp = decode_utf8(p);
        if (cp == 0) continue;
        const GlyphInfo g = d.fonts->get_glyph(font, cp);
        if (!g.valid) continue;
        if (max_width > 0.0f && cur_w + g.advance * scale > max_width && cur_w > 0.01f) {
            ++lines;
            cur_w = 0.0f;
        }
        cur_w += static_cast<float>(g.advance) * scale;
    }
    return lines * line_h * scale;
}

}  // namespace sunset
