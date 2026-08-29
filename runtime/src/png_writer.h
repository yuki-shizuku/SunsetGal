// png_writer.h — tiny RGBA8 -> PNG exporter backed by WIC (no third-party deps).
#pragma once

#include <windows.h>
#include <wincodec.h>
#include "sunset/wrl_compat.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace sunset_runtime {

inline bool save_png_rgba(const std::wstring& path, int w, int h,
                          const std::vector<std::uint8_t>& rgba) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
        return false;
    }
    ComPtr<IWICStream> stream;
    if (FAILED(wic->CreateStream(&stream))) return false;
    if (FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;

    ComPtr<IWICBitmapEncoder> encoder;
    if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))) return false;
    if (FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) return false;

    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    if (FAILED(encoder->CreateNewFrame(&frame, &props))) return false;
    if (FAILED(frame->Initialize(props.Get()))) return false;
    if (FAILED(frame->SetSize(static_cast<UINT>(w), static_cast<UINT>(h)))) return false;

    WICPixelFormatGUID pf = GUID_WICPixelFormat32bppRGBA;
    if (FAILED(frame->SetPixelFormat(&pf))) return false;

    // SetPixelFormat is bidirectional: the encoder may replace `pf` with the
    // format it actually consumes (PNG typically picks 32bppBGRA). Normalize
    // our RGBA bytes to whatever it wants so channels don't get swapped.
    std::vector<std::uint8_t> converted;
    const std::uint8_t* data = rgba.data();
    if (IsEqualGUID(pf, GUID_WICPixelFormat32bppBGRA)) {
        converted = rgba;
        const size_t n = converted.size() / 4;
        for (size_t i = 0; i < n; ++i) {
            std::swap(converted[i * 4 + 0], converted[i * 4 + 2]);
        }
        data = converted.data();
    } else if (!IsEqualGUID(pf, GUID_WICPixelFormat32bppRGBA)) {
        return false;  // unsupported encoder pixel format
    }

    if (FAILED(frame->WritePixels(static_cast<UINT>(h), static_cast<UINT>(w) * 4,
                                  static_cast<UINT>(rgba.size()),
                                  const_cast<BYTE*>(data)))) {
        return false;
    }
    if (FAILED(frame->Commit())) return false;
    if (FAILED(encoder->Commit())) return false;
    return true;
}

}  // namespace sunset_runtime
