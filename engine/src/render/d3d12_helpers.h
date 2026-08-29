// d3d12_helpers.h — minimal replacements for the CD3DX12 helpers.
//
// Recent Windows SDKs no longer ship d3dx12.h (moved to the DirectX-Headers
// GitHub package). This internal header covers exactly the helpers the engine
// uses, so we keep zero third-party headers in the tree.

#pragma once

#include <d3d12.h>

namespace sunset::dx {

inline D3D12_HEAP_PROPERTIES heap_upload() {
    D3D12_HEAP_PROPERTIES h{};
    h.Type                 = D3D12_HEAP_TYPE_UPLOAD;
    h.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    h.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    return h;
}

inline D3D12_HEAP_PROPERTIES heap_default() {
    D3D12_HEAP_PROPERTIES h{};
    h.Type                 = D3D12_HEAP_TYPE_DEFAULT;
    h.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    h.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    return h;
}

inline D3D12_HEAP_PROPERTIES heap_readback() {
    D3D12_HEAP_PROPERTIES h{};
    h.Type                 = D3D12_HEAP_TYPE_READBACK;
    h.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    h.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    return h;
}

inline D3D12_RESOURCE_DESC buffer_desc(UINT64 size) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Alignment          = 0;
    d.Width              = size;
    d.Height             = 1;
    d.DepthOrArraySize   = 1;
    d.MipLevels          = 1;
    d.Format             = DXGI_FORMAT_UNKNOWN;
    d.SampleDesc         = {1, 0};
    d.Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags              = D3D12_RESOURCE_FLAG_NONE;
    return d;
}

inline D3D12_RESOURCE_DESC tex2d_desc(DXGI_FORMAT fmt, UINT64 width, UINT height,
                                      UINT mips = 1, UINT depth = 1) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Alignment          = 0;
    d.Width              = width;
    d.Height             = height;
    d.DepthOrArraySize   = static_cast<UINT16>(depth);
    d.MipLevels          = static_cast<UINT16>(mips);
    d.Format             = fmt;
    d.SampleDesc         = {1, 0};
    d.Layout             = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    d.Flags              = D3D12_RESOURCE_FLAG_NONE;
    return d;
}

inline D3D12_RESOURCE_BARRIER transition(ID3D12Resource* res,
                                         D3D12_RESOURCE_STATES before,
                                         D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Flags                  = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.Transition.pResource   = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter  = after;
    return b;
}

inline D3D12_RASTERIZER_DESC rasterizer_default() {
    D3D12_RASTERIZER_DESC r{};
    r.FillMode              = D3D12_FILL_MODE_SOLID;
    r.CullMode              = D3D12_CULL_MODE_NONE;
    r.FrontCounterClockwise = FALSE;
    r.DepthBias             = 0;
    r.DepthBiasClamp        = 0.0f;
    r.SlopeScaledDepthBias  = 0.0f;
    r.DepthClipEnable       = TRUE;
    r.MultisampleEnable     = FALSE;
    r.AntialiasedLineEnable = FALSE;
    r.ForcedSampleCount     = 0;
    r.ConservativeRaster    = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;
    return r;
}

inline D3D12_BLEND_DESC blend_alpha() {
    D3D12_BLEND_DESC b{};
    b.AlphaToCoverageEnable  = FALSE;
    b.IndependentBlendEnable = FALSE;
    for (UINT i = 0; i < 8; ++i) {
        b.RenderTarget[i].BlendEnable           = TRUE;
        b.RenderTarget[i].SrcBlend              = D3D12_BLEND_SRC_ALPHA;
        b.RenderTarget[i].DestBlend             = D3D12_BLEND_INV_SRC_ALPHA;
        b.RenderTarget[i].BlendOp               = D3D12_BLEND_OP_ADD;
        b.RenderTarget[i].SrcBlendAlpha         = D3D12_BLEND_ONE;
        b.RenderTarget[i].DestBlendAlpha        = D3D12_BLEND_INV_SRC_ALPHA;
        b.RenderTarget[i].BlendOpAlpha          = D3D12_BLEND_OP_ADD;
        b.RenderTarget[i].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    }
    return b;
}

}  // namespace sunset::dx
