// mf_decoder.cpp — Media Foundation audio decoder (Phase C).
//
// Synchronous, single-threaded decode: read the whole encoded file from an
// in-memory byte stream via IMFSourceReader and copy each decoded PCM buffer
// into a flat vector. No callbacks, no async — safe to call from the engine
// load path.

#include "sunset/audio/mf_decoder.h"

#include <shlwapi.h>  // SHCreateMemStream

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include <spdlog/spdlog.h>

#include <cstring>

#include "sunset/wrl_compat.h"

using Microsoft::WRL::ComPtr;

namespace sunset {
namespace audio {

namespace {

bool g_mf_ready = false;

bool ensure_mf() {
    if (g_mf_ready) return true;
    // MF + the source reader need COM on the calling thread.
    HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(co) && co != RPC_E_CHANGED_MODE) {
        spdlog::warn("[Audio/MF] CoInitializeEx failed: 0x{:08X}",
                     static_cast<unsigned>(co));
        return false;
    }
    // MFSTARTUP_NOSFX is unavailable in some SDK headers (it only disabled the
    // long-deprecated MF sound-effects subsystem); the default 0 startup is
    // equivalent for audio decode.
    HRESULT hr = MFStartup(MF_VERSION, 0);
    if (FAILED(hr)) {
        spdlog::warn("[Audio/MF] MFStartup failed: 0x{:08X}",
                     static_cast<unsigned>(hr));
        return false;
    }
    g_mf_ready = true;
    return true;
}

// Build a WAVEFORMATEX from an IMFMediaType's audio attributes.
bool fill_fmt_from_media_type(IMFMediaType* mt, WAVEFORMATEX& fmt) {
    GUID subtype = GUID_NULL;
    if (FAILED(mt->GetGUID(MF_MT_SUBTYPE, &subtype))) return false;

    const UINT32 ch  = MFGetAttributeUINT32(mt, MF_MT_AUDIO_NUM_CHANNELS, 0);
    const UINT32 sr  = MFGetAttributeUINT32(mt, MF_MT_AUDIO_SAMPLES_PER_SECOND, 0);
    const UINT32 bps = MFGetAttributeUINT32(mt, MF_MT_AUDIO_BITS_PER_SAMPLE, 0);
    UINT32 block_align =
        MFGetAttributeUINT32(mt, MF_MT_AUDIO_BLOCK_ALIGNMENT, 0);
    UINT32 avg_bps =
        MFGetAttributeUINT32(mt, MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 0);
    if (ch == 0 || sr == 0 || bps == 0) return false;

    fmt.wFormatTag =
        (subtype == MFAudioFormat_Float) ? WAVE_FORMAT_IEEE_FLOAT
                                         : WAVE_FORMAT_PCM;
    fmt.nChannels        = static_cast<WORD>(ch);
    fmt.nSamplesPerSec   = sr;
    fmt.wBitsPerSample   = static_cast<WORD>(bps);
    fmt.nBlockAlign       = static_cast<WORD>(
        block_align ? block_align : (ch * bps / 8));
    fmt.nAvgBytesPerSec  = avg_bps ? avg_bps
                                   : static_cast<UINT32>(sr) * fmt.nBlockAlign;
    fmt.cbSize = 0;
    return true;
}

}  // namespace

// Map a container's leading bytes to a file extension so the MF source
// resolver (which keys off the extension) picks the right demuxer/decoder.
// MF cannot reliably sniff OGG/FLAC from a bare in-memory stream, so we spill
// the bytes to a uniquely-named temp file with the correct extension.
LPCWSTR detect_ext(const std::uint8_t* d, std::size_t n) {
    if (n >= 4) {
        if (std::memcmp(d, "OggS", 4) == 0) return L".ogg";
        if (std::memcmp(d, "fLaC", 4) == 0) return L".flac";
        if (std::memcmp(d, "ID3", 3) == 0) return L".mp3";
    }
    if (n >= 12 && std::memcmp(d, "RIFF", 4) == 0 &&
        std::memcmp(d + 8, "WAVE", 4) == 0) {
        return L".wav";
    }
    // MP3 frame sync: 11 set bits (0xFF Ex).
    if (n >= 2 && d[0] == 0xFF && (d[1] & 0xE0) == 0xE0) return L".mp3";
    return nullptr;
}

std::wstring make_temp_path(LPCWSTR ext) {
    WCHAR dir[MAX_PATH] = {0};
    GetTempPathW(MAX_PATH, dir);
    GUID g;
    CoCreateGuid(&g);
    wchar_t guid_buf[40] = {0};
    StringFromGUID2(g, guid_buf, 40);
    std::wstring s = guid_buf;
    for (wchar_t& c : s)
        if (c == L'{' || c == L'}' || c == L'-') c = L'_';
    return std::wstring(dir) + L"sgmf_" + s + ext;
}

bool decode_audio_via_mf(const std::uint8_t* data, std::size_t size,
                         WAVEFORMATEX& fmt, std::vector<std::uint8_t>& pcm) {
    pcm.clear();
    std::memset(&fmt, 0, sizeof(fmt));
    if (!data || size == 0) return false;
    if (!ensure_mf()) return false;

    LPCWSTR ext = detect_ext(data, size);
    if (!ext) {
        spdlog::warn("[Audio/MF] unrecognized audio container");
        return false;
    }

    // Spill to a temp file so MF's extension-driven resolver selects the
    // correct demuxer/decoder (handles MP3/FLAC/OGG reliably).
    const std::wstring path = make_temp_path(ext);
    {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            spdlog::warn("[Audio/MF] could not create temp file");
            return false;
        }
        DWORD written = 0;
        if (!WriteFile(h, data, static_cast<DWORD>(size), &written, nullptr) ||
            written != size) {
            CloseHandle(h);
            DeleteFileW(path.c_str());
            spdlog::warn("[Audio/MF] temp file write failed");
            return false;
        }
        CloseHandle(h);
    }

    const auto cleanup = [&] { DeleteFileW(path.c_str()); };

    ComPtr<IMFSourceReader> reader;
    HRESULT hr = MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader);
    if (FAILED(hr) || !reader) {
        spdlog::warn("[Audio/MF] MFCreateSourceReaderFromURL failed: 0x{:08X}",
                     static_cast<unsigned>(hr));
        cleanup();
        return false;
    }

    const DWORD audio_stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);

    // Force an uncompressed PCM output type. Best-effort: some decoders only
    // offer float — fall through to whatever the source reader picks.
    ComPtr<IMFMediaType> out;
    if (SUCCEEDED(MFCreateMediaType(&out)) && out) {
        out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        out->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        reader->SetCurrentMediaType(audio_stream, nullptr, out.Get());
    }

    ComPtr<IMFMediaType> curr;
    if (FAILED(reader->GetCurrentMediaType(audio_stream, &curr)) || !curr) {
        spdlog::warn("[Audio/MF] failed to read output media type");
        cleanup();
        return false;
    }
    if (!fill_fmt_from_media_type(curr.Get(), fmt)) {
        spdlog::warn("[Audio/MF] could not build WAVEFORMATEX");
        cleanup();
        return false;
    }

    // Pull samples until end-of-stream.
    pcm.reserve(size > 1 ? static_cast<size_t>(size) : 65536);
    bool ok = true;
    for (;;) {
        DWORD stream_flags = 0;
        ComPtr<IMFSample> sample;
        hr = reader->ReadSample(audio_stream, 0, nullptr, &stream_flags, nullptr,
                                &sample);
        if (FAILED(hr)) {
            spdlog::warn("[Audio/MF] ReadSample failed: 0x{:08X}",
                         static_cast<unsigned>(hr));
            ok = false;
            break;
        }
        if (stream_flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (!sample) continue;

        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(sample->ConvertToContiguousBuffer(&buf)) || !buf) continue;
        BYTE* p = nullptr;
        DWORD max_len = 0;
        DWORD cur_len = 0;
        if (SUCCEEDED(buf->Lock(&p, &max_len, &cur_len)) && p && cur_len > 0) {
            pcm.insert(pcm.end(), p, p + cur_len);
        }
        buf->Unlock();
    }

    if (ok && pcm.empty()) {
        spdlog::warn("[Audio/MF] decode produced no PCM data");
        ok = false;
    }
    if (ok) {
        spdlog::info("[Audio/MF] decoded {} bytes PCM ({}ch, {}Hz, {}bit)",
                     static_cast<unsigned>(pcm.size()), fmt.nChannels,
                     fmt.nSamplesPerSec, fmt.wBitsPerSample);
    }
    cleanup();
    return ok;
}

}  // namespace audio
}  // namespace sunset
