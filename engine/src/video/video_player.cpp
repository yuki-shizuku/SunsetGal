// video_player.cpp — Media Foundation video decoder implementation.
//
// Architecture:
//   IMFSourceReader opens the file and decodes native video frames (NV12).
//   A Video Processor MFT (VPM) converts NV12 → RGB32.
//   The RGB32 frame is copied into a caller-provided buffer as RGBA8.
//
// Lifetime: open_video() → read_frame()* → close_video().
// The MF runtime is started lazily (shared with the audio decoder).

#include "sunset/video/video_player.h"

#include <shlwapi.h>  // SHCreateMemStream

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include <spdlog/spdlog.h>

#include <cstring>

#include "sunset/wrl_compat.h"

using Microsoft::WRL::ComPtr;

namespace sunset {
namespace video {

namespace {

// ---- Global MF state (shared with audio decoder) -------------------------
bool g_mf_ready = false;

bool ensure_mf() {
    if (g_mf_ready) return true;
    HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(co) && co != RPC_E_CHANGED_MODE) {
        spdlog::warn("[Video/MF] CoInitializeEx failed: 0x{:08X}",
                     static_cast<unsigned>(co));
        return false;
    }
    HRESULT hr = MFStartup(MF_VERSION, 0);
    if (FAILED(hr)) {
        spdlog::warn("[Video/MF] MFStartup failed: 0x{:08X}",
                     static_cast<unsigned>(hr));
        return false;
    }
    g_mf_ready = true;
    return true;
}

// ---- Per-video state -----------------------------------------------------
ComPtr<IMFSourceReader>   g_reader;
int                       g_width  = 0;
int                       g_height = 0;
double                    g_fps    = 30.0;
double                    g_duration = 0.0;
bool                      g_eos    = false;  // end-of-stream reached

// NV12 → RGB32 colour-conversion helpers (used when VPM is unavailable).
// BT.601 coefficients (standard-definition video).
static inline std::uint8_t clamp_byte(int v) {
    return static_cast<std::uint8_t>((std::max)(0, (std::min)(255, v)));
}

static void nv12_to_rgba(const std::uint8_t* y_plane,
                         const std::uint8_t* uv_plane,
                         int stride_y, int stride_uv,
                         int w, int h,
                         std::uint8_t* rgba) {
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int Y  = y_plane[y * stride_y + x];
            const int uv_row = (y / 2) * stride_uv;
            const int uv_col = (x / 2) * 2;
            const int U  = uv_plane[uv_row + uv_col]     - 128;
            const int V  = uv_plane[uv_row + uv_col + 1] - 128;

            // BT.601 limited range → full range
            const int C = Y;
            const int r = C + 1.402f * V;
            const int g = C - 0.344f * U - 0.714f * V;
            const int b = C + 1.772f * U;

            std::uint8_t* p = rgba + (static_cast<size_t>(y) * w + x) * 4;
            p[0] = clamp_byte(r);
            p[1] = clamp_byte(g);
            p[2] = clamp_byte(b);
            p[3] = 255;
        }
    }
}

// Retry: try to set RGB32 output on the source reader directly.
// Some decoders support it (e.g. software H.264 decoder).
bool try_set_rgb32_on_reader(ComPtr<IMFSourceReader> reader, DWORD stream_idx) {
    ComPtr<IMFMediaType> rgb_type;
    if (FAILED(MFCreateMediaType(&rgb_type))) return false;
    rgb_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    rgb_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    MFSetAttributeSize(rgb_type.Get(), MF_MT_FRAME_SIZE, g_width, g_height);
    HRESULT hr = reader->SetCurrentMediaType(stream_idx, nullptr, rgb_type.Get());
    if (FAILED(hr)) return false;
    // Verify the type was accepted.
    ComPtr<IMFMediaType> actual;
    if (FAILED(reader->GetCurrentMediaType(stream_idx, &actual))) return false;
    GUID sub = GUID_NULL;
    actual->GetGUID(MF_MT_SUBTYPE, &sub);
    return sub == MFVideoFormat_RGB32;
}

}  // anonymous namespace

// =========================================================================
// Public API
// =========================================================================

bool open_video(const std::string& path, VideoInfo& info) {
    close_video();
    if (!ensure_mf()) return false;

    // Create the source reader from the file URL.
    std::wstring wpath(path.begin(), path.end());
    ComPtr<IMFSourceReader> reader;
    HRESULT hr = MFCreateSourceReaderFromURL(wpath.c_str(), nullptr, &reader);
    if (FAILED(hr) || !reader) {
        spdlog::warn("[Video] MFCreateSourceReaderFromURL failed: 0x{:08X}",
                     static_cast<unsigned>(hr));
        return false;
    }

    // Select the first video stream.
    hr = reader->SetStreamSelection(
        static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    hr = reader->SetStreamSelection(
        static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), TRUE);

    // Get the native media type to find frame dimensions.
    ComPtr<IMFMediaType> native_type;
    hr = reader->GetNativeMediaType(
        static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, &native_type);
    if (FAILED(hr) || !native_type) {
        spdlog::warn("[Video] failed to get native media type");
        return false;
    }

    // Read frame dimensions.
    UINT32 w = 0, h = 0;
    if (FAILED(MFGetAttributeSize(native_type.Get(), MF_MT_FRAME_SIZE, &w, &h)) ||
        w == 0 || h == 0) {
        spdlog::warn("[Video] could not read frame size");
        return false;
    }
    g_width  = static_cast<int>(w);
    g_height = static_cast<int>(h);

    // Read frame rate.
    UINT32 num = 0, den = 0;
    if (SUCCEEDED(MFGetAttributeRatio(native_type.Get(), MF_MT_FRAME_RATE,
                                       &num, &den)) && num > 0 && den > 0) {
        g_fps = static_cast<double>(num) / static_cast<double>(den);
    } else {
        g_fps = 30.0;
    }

    // Read duration (if available).
    PROPVARIANT var;
    PropVariantInit(&var);
    if (SUCCEEDED(reader->GetPresentationAttribute(
            static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE),
            MF_PD_DURATION, &var)) && var.vt == VT_UI8) {
        g_duration = static_cast<double>(var.uhVal.QuadPart) / 10000000.0;
    } else {
        g_duration = 0.0;
    }
    PropVariantClear(&var);

    // Try to set RGB32 output directly on the source reader.
    if (try_set_rgb32_on_reader(reader,
            static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM))) {
        // Direct RGB32 output — no VPM needed.
        spdlog::debug("[Video] source reader provides RGB32 directly");
    } else {
        // Fall back: keep native NV12 and use software NV12→RGB32 conversion.
        // (Hardware VPM via MFCreateVideoProcessor is not available in the
        // current Windows SDK, so we always use the software path.)
        reader->SetStreamSelection(
            static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), FALSE);
        reader->SetStreamSelection(
            static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        reader->SetStreamSelection(
            static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), TRUE);
        spdlog::debug("[Video] using software NV12→RGB32 conversion");
    }

    g_reader = reader;
    g_eos    = false;

    info.width    = g_width;
    info.height   = g_height;
    info.fps      = g_fps;
    info.duration = g_duration;

    spdlog::info("[Video] opened: {}x{} @ {:.2f} fps (duration {:.1f}s)",
                 g_width, g_height, g_fps, g_duration);
    return true;
}

bool read_frame(std::vector<std::uint8_t>& rgba) {
    if (!g_reader || g_eos) return false;

    DWORD stream_flags = 0;
    ComPtr<IMFSample> sample;
    HRESULT hr = g_reader->ReadSample(
        static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
        0, nullptr, &stream_flags, nullptr, &sample);

    if (FAILED(hr)) {
        spdlog::warn("[Video] ReadSample failed: 0x{:08X}",
                     static_cast<unsigned>(hr));
        g_eos = true;
        return false;
    }

    if (stream_flags & MF_SOURCE_READERF_ENDOFSTREAM) {
        g_eos = true;
        return false;
    }

    if (!sample) {
        // No frame available yet (e.g. decoder still buffering) — skip.
        return false;
    }

    // Get the sample's media type if changed (e.g. format change).
    // We ignore format changes for simplicity.

    // Get the frame data.
    ComPtr<IMFMediaBuffer> buf;
    if (FAILED(sample->ConvertToContiguousBuffer(&buf))) {
        return false;
    }

    BYTE* src_data = nullptr;
    DWORD max_len = 0;
    DWORD cur_len = 0;
    if (FAILED(buf->Lock(&src_data, &max_len, &cur_len)) || !src_data) {
        return false;
    }

    const size_t rgba_size = static_cast<size_t>(g_width) * g_height * 4;
    rgba.resize(rgba_size);

    // Software NV12→RGB32 conversion (VPM hardware path is not available
    // in the current Windows SDK, so we always use the software path).
    // NV12 layout: Y plane (w * h bytes), then UV plane (w/2 * h/2 * 2 bytes).
    // The buffer may have stride padding.  For simplicity, assume tight
    // packing (no stride padding).
    const int stride_y  = g_width;
    const int stride_uv = g_width;  // UV plane row stride = width (not width/2)
    const std::uint8_t* y_plane  = src_data;
    const std::uint8_t* uv_plane = src_data + static_cast<size_t>(g_width) * g_height;
    nv12_to_rgba(y_plane, uv_plane, stride_y, stride_uv,
                 g_width, g_height, rgba.data());

    buf->Unlock();

    // Get the sample time for frame pacing.
    // (Caller is responsible for timing.)
    return true;
}

void close_video() {
    g_reader.Reset();
    g_width  = 0;
    g_height = 0;
    g_fps    = 30.0;
    g_duration = 0.0;
    g_eos    = false;
}

bool is_open() {
    return g_reader != nullptr;
}

}  // namespace video
}  // namespace sunset