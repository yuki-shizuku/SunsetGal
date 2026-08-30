// audio_engine.cpp — Phase 4: XAudio2 playback with a minimal RIFF/WAVE
// decoder (PCM 8/16-bit + IEEE float). Looping is supported for BGM.
// Phase 5: Streaming audio for large files via XAudio2 voice callbacks.

#include "sunset/audio/audio_engine.h"

#include <windows.h>
#include "sunset/wrl_compat.h"
#include "sunset/audio/mf_decoder.h"  // Phase C: MP3/FLAC/OGG -> PCM

#include <xaudio2.h>

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace sunset {

namespace {

// Parse a RIFF/WAVE buffer into a WAVEFORMATEX + PCM bytes.
bool decode_wav(const std::uint8_t* data, std::size_t size,
                WAVEFORMATEX& fmt, std::vector<std::uint8_t>& pcm) {
    if (!data || size < 12) return false;
    if (std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0) {
        return false;
    }
    bool have_fmt = false;
    std::size_t pos = 12;
    while (pos + 8 <= size) {
        const std::uint32_t chunk = *reinterpret_cast<const std::uint32_t*>(data + pos);
        const std::uint32_t csize = *reinterpret_cast<const std::uint32_t*>(data + pos + 4);
        if (pos + 8 + csize > size) return false;
        if (chunk == 0x20746D66u) {  // "fmt "
            const auto* f = reinterpret_cast<const WAVEFORMATEX*>(data + pos + 8);
            if (f->nChannels == 0 || f->nSamplesPerSec == 0 || f->nBlockAlign == 0) {
                return false;
            }
            fmt = *f;
            // WAVE_FORMAT_EXTENSIBLE: the real format lives in SubFormat.GUID.
            if (fmt.wFormatTag == WAVE_FORMAT_EXTENSIBLE && csize >= 40) {
                const auto* ext =
                    reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(data + pos + 8);
                fmt.wFormatTag = ext->SubFormat.Data1 & 0xFFFF;
                fmt.cbSize = 0;
            }
            if (fmt.wFormatTag != WAVE_FORMAT_PCM &&
                fmt.wFormatTag != WAVE_FORMAT_IEEE_FLOAT) {
                spdlog::warn("[Audio] unsupported WAV format tag {}",
                             fmt.wFormatTag);
                return false;
            }
            have_fmt = true;
        } else if (chunk == 0x61746164u) {  // "data"
            if (!have_fmt) return false;
            pcm.assign(data + pos + 8, data + pos + 8 + csize);
            return true;
        }
        pos += 8 + csize + (csize & 1u);  // chunks are word-aligned
    }
    return false;
}

// Parse only the WAV header (fmt chunk) from a stream, then seek to the
// data chunk and return the data offset and size.
struct WavStreamInfo {
    WAVEFORMATEX  fmt{};
    std::uint64_t data_offset = 0;
    std::uint64_t data_size   = 0;
    bool valid = false;
};

WavStreamInfo decode_wav_stream(std::ifstream& in) {
    WavStreamInfo info;
    char hdr[12]{};
    if (!in.read(hdr, 12) || std::memcmp(hdr, "RIFF", 4) != 0 ||
        std::memcmp(hdr + 8, "WAVE", 4) != 0) {
        return info;
    }
    bool have_fmt = false;
    while (in) {
        char chunk[8]{};
        if (!in.read(chunk, 8)) break;
        const std::uint32_t chunk_id = *reinterpret_cast<const std::uint32_t*>(chunk);
        const std::uint32_t csize = *reinterpret_cast<const std::uint32_t*>(chunk + 4);
        if (chunk_id == 0x20746D66u) {  // "fmt "
            char fmt_buf[sizeof(WAVEFORMATEXTENSIBLE)]{};
            const auto read_size = (std::min)(static_cast<std::uint32_t>(sizeof(fmt_buf)), csize);
            if (!in.read(fmt_buf, read_size)) break;
            std::memcpy(&info.fmt, fmt_buf, sizeof(WAVEFORMATEX));
            if (info.fmt.wFormatTag == WAVE_FORMAT_EXTENSIBLE && csize >= 40) {
                const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(fmt_buf);
                info.fmt.wFormatTag = ext->SubFormat.Data1 & 0xFFFF;
            }
            info.fmt.cbSize = 0;
            // Skip remaining fmt bytes.
            if (read_size < csize) in.seekg(csize - read_size, std::ios::cur);
            have_fmt = true;
        } else if (chunk_id == 0x61746164u) {  // "data"
            if (!have_fmt) return info;
            info.data_offset = static_cast<std::uint64_t>(in.tellg());
            info.data_size   = static_cast<std::uint64_t>(csize);
            info.valid = true;
            return info;
        } else {
            in.seekg(csize + (csize & 1u), std::ios::cur);  // word-aligned
        }
    }
    return info;
}

constexpr std::uint32_t kStreamBufferSize = 65536;  // 64KB per chunk

// Phase C: try the built-in WAV decoder first, then fall back to Media
// Foundation (MP3/FLAC/OGG/...). Authors can ship compressed audio with no
// script/runtime changes.
bool decode_any(const std::uint8_t* data, std::size_t size,
                WAVEFORMATEX& fmt, std::vector<std::uint8_t>& pcm) {
    if (decode_wav(data, size, fmt, pcm)) return true;
    return sunset::audio::decode_audio_via_mf(data, size, fmt, pcm);
}

}  // namespace

struct Sound {
    IXAudio2SourceVoice*     voice = nullptr;
    WAVEFORMATEX             fmt{};
    std::vector<std::uint8_t> pcm;  // kept alive for XAUDIO2_BUFFER
    SoundType                type = SoundType::SE;
    bool                     valid = false;
};

// Phase 5: Streaming sound state (for large audio files).
struct StreamingSound {
    IXAudio2SourceVoice*      voice = nullptr;
    std::ifstream             file;
    WAVEFORMATEX              fmt{};
    std::uint64_t             data_offset = 0;
    std::uint64_t             data_size   = 0;
    std::uint64_t             read_pos    = 0;
    std::vector<std::uint8_t> buffers[2];  // double-buffered
    int                       current_buffer = 0;
    bool                      looping = false;
    bool                      finished = false;
    bool                      valid = false;

    void fill_and_submit(int buf_idx) {
        if (finished || !voice) return;
        auto& buf = buffers[buf_idx];
        const auto remaining = data_size - read_pos;
        const auto to_read = (std::min)(static_cast<std::uint64_t>(buf.size()), remaining);
        if (to_read == 0) {
            if (looping) {
                read_pos = 0;
                file.seekg(static_cast<std::streamoff>(data_offset));
                fill_and_submit(buf_idx);
            } else {
                finished = true;
            }
            return;
        }
        file.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(to_read));
        const auto actual = file.gcount();
        if (actual <= 0) {
            if (looping) {
                read_pos = 0;
                file.seekg(static_cast<std::streamoff>(data_offset));
                fill_and_submit(buf_idx);
            } else {
                finished = true;
            }
            return;
        }
        read_pos += static_cast<std::uint64_t>(actual);
        XAUDIO2_BUFFER xbuf{};
        xbuf.AudioBytes = static_cast<UINT32>(actual);
        xbuf.pAudioData = buf.data();
        xbuf.Flags = (read_pos >= data_size) ? XAUDIO2_END_OF_STREAM : 0;
        voice->SubmitSourceBuffer(&xbuf);
    }
};

// XAudio2 voice callback for streaming (Phase 5).
class StreamCallback : public IXAudio2VoiceCallback {
public:
    StreamCallback(StreamingSound* s) : sound_(s) {}
    void STDMETHODCALLTYPE OnBufferEnd(void* pBufferContext) override {
        if (!sound_) return;
        const int idx = sound_->current_buffer;
        sound_->fill_and_submit(idx);
        sound_->current_buffer = 1 - idx;
    }
    void STDMETHODCALLTYPE OnBufferStart(void*) override {}
    void STDMETHODCALLTYPE OnLoopEnd(void*) override {}
    void STDMETHODCALLTYPE OnStreamEnd() override {}
    void STDMETHODCALLTYPE OnVoiceProcessingPassEnd() override {}
    void STDMETHODCALLTYPE OnVoiceProcessingPassStart(UINT32) override {}
    void STDMETHODCALLTYPE OnVoiceError(void*, HRESULT) override {}
private:
    StreamingSound* sound_;
};

struct AudioEngine::Impl {
    ComPtr<IXAudio2>             xaudio;
    IXAudio2MasteringVoice*      mastering = nullptr;
    std::vector<Sound>           sounds;  // handle = index + 1
    // Phase 5: streaming sounds (stored separately, handle = index + 1 + max_sounds)
    std::vector<StreamingSound>  streams;
    std::vector<StreamCallback>  stream_callbacks;
    bool com_initialized = false;

    ~Impl() {
        for (auto& s : sounds) {
            if (s.voice) s.voice->DestroyVoice();
            s.voice = nullptr;
        }
        for (auto& s : streams) {
            if (s.voice) s.voice->Stop();
            if (s.voice) s.voice->DestroyVoice();
            s.voice = nullptr;
        }
        if (mastering) mastering->DestroyVoice();
        mastering = nullptr;
    }

    SoundHandle add(Sound&& s) {
        sounds.push_back(std::move(s));
        return static_cast<SoundHandle>(sounds.size());
    }

    Sound* get(SoundHandle h) {
        if (h == kInvalidSound || h > sounds.size()) return nullptr;
        return &sounds[static_cast<size_t>(h - 1)];
    }

    SoundHandle create_source(const std::uint8_t* wav, std::size_t size,
                              SoundType type) {
        WAVEFORMATEX fmt{};
        std::vector<std::uint8_t> pcm;
        if (!decode_any(wav, size, fmt, pcm)) {
            spdlog::warn("[Audio] decode failed ({} bytes)", size);
            return kInvalidSound;
        }
        Sound s;
        s.fmt = fmt;
        s.pcm = std::move(pcm);
        s.type = type;
        if (FAILED(xaudio->CreateSourceVoice(&s.voice, &s.fmt))) {
            spdlog::warn("[Audio] CreateSourceVoice failed");
            return kInvalidSound;
        }
        s.valid = true;
        return add(std::move(s));
    }
};

AudioEngine::AudioEngine() = default;
AudioEngine::~AudioEngine() { shutdown(); }

bool AudioEngine::init() {
    impl_ = std::make_unique<Impl>();
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
        spdlog::error("[Audio] CoInitializeEx failed: 0x{:08X}", static_cast<unsigned>(hr));
        return false;
    }
    impl_->com_initialized = (hr == S_OK);

    hr = XAudio2Create(&impl_->xaudio, 0, XAUDIO2_DEFAULT_PROCESSOR);
    if (FAILED(hr)) {
        spdlog::error("[Audio] XAudio2Create failed: 0x{:08X}", static_cast<unsigned>(hr));
        return false;
    }
    hr = impl_->xaudio->CreateMasteringVoice(&impl_->mastering);
    if (FAILED(hr)) {
        spdlog::error("[Audio] CreateMasteringVoice failed: 0x{:08X}", static_cast<unsigned>(hr));
        return false;
    }
    spdlog::info("[Audio] XAudio2 ready");
    return true;
}

void AudioEngine::shutdown() {
    if (!impl_) return;
    // ~Impl() destroys all voices + mastering voice.
    impl_.reset();
}

SoundHandle AudioEngine::load(const std::string& path, SoundType type) {
    if (!impl_ || !impl_->xaudio) return kInvalidSound;
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        spdlog::warn("[Audio] cannot open '{}'", path);
        return kInvalidSound;
    }
    std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
    const SoundHandle h = impl_->create_source(data.data(), data.size(), type);
    if (h != kInvalidSound) {
        spdlog::info("[Audio] loaded '{}' (handle {})", path, h);
    }
    return h;
}

SoundHandle AudioEngine::load_mem(const void* wav_data, std::size_t size, SoundType type) {
    if (!impl_ || !impl_->xaudio || !wav_data || size == 0) return kInvalidSound;
    return impl_->create_source(static_cast<const std::uint8_t*>(wav_data), size, type);
}

void AudioEngine::release(SoundHandle h) {
    if (!impl_) return;
    Sound* s = impl_->get(h);
    if (!s) return;
    if (s->voice) {
        s->voice->DestroyVoice();
        s->voice = nullptr;
    }
    s->valid = false;
}

void AudioEngine::play(SoundHandle h, bool loop) {
    if (!impl_) return;
    Sound* s = impl_->get(h);
    if (!s || !s->voice) return;
    s->voice->Stop();
    s->voice->FlushSourceBuffers();
    XAUDIO2_BUFFER buf{};
    buf.pAudioData = s->pcm.data();
    buf.AudioBytes = static_cast<UINT32>(s->pcm.size());
    buf.Flags      = XAUDIO2_END_OF_STREAM;
    buf.LoopCount  = loop ? XAUDIO2_LOOP_INFINITE : 0;
    if (FAILED(s->voice->SubmitSourceBuffer(&buf))) {
        spdlog::warn("[Audio] SubmitSourceBuffer failed (handle {})", h);
        return;
    }
    s->voice->Start();
}

void AudioEngine::stop(SoundHandle h) {
    if (!impl_) return;
    Sound* s = impl_->get(h);
    if (s && s->voice) s->voice->Stop();
}

void AudioEngine::set_volume(SoundHandle h, float v) {
    if (!impl_) return;
    Sound* s = impl_->get(h);
    if (s && s->voice) s->voice->SetVolume(v);
}

bool AudioEngine::is_playing(SoundHandle h) const {
    if (!impl_) return false;
    const Sound* s = impl_->get(h);
    if (!s || !s->voice) return false;
    XAUDIO2_VOICE_STATE st{};
    s->voice->GetState(&st);
    // BuffersQueued > 0 means audio is still queued/rendering. A one-shot that
    // has fully played drains to 0; a looping BGM keeps >= 1.
    return st.BuffersQueued > 0;
}

// ---------------------------------------------------------------------------
// Phase 5: streaming audio
// ---------------------------------------------------------------------------
SoundHandle AudioEngine::load_stream(const std::string& path, SoundType type) {
    if (!impl_ || !impl_->xaudio) return kInvalidSound;
    auto& d = *impl_;

    auto file = std::ifstream(path, std::ios::binary);
    if (!file) {
        spdlog::warn("[Audio] stream: cannot open '{}'", path);
        return kInvalidSound;
    }

    WavStreamInfo info = decode_wav_stream(file);
    if (!info.valid) {
        spdlog::warn("[Audio] stream: WAV header decode failed '{}'", path);
        return kInvalidSound;
    }

    StreamingSound ss;
    ss.fmt = info.fmt;
    ss.data_offset = info.data_offset;
    ss.data_size = info.data_size;
    ss.read_pos = 0;
    ss.looping = false;
    ss.finished = false;
    ss.valid = true;
    ss.current_buffer = 0;
    ss.buffers[0].resize(kStreamBufferSize);
    ss.buffers[1].resize(kStreamBufferSize);

    // Create the stream callback.
    const size_t si = d.streams.size();
    d.stream_callbacks.emplace_back(&ss);
    d.streams.push_back(std::move(ss));

    // Create the source voice with the callback.
    StreamingSound& sref = d.streams[si];
    if (FAILED(d.xaudio->CreateSourceVoice(&sref.voice, &sref.fmt,
                                           0, XAUDIO2_DEFAULT_FREQ_RATIO,
                                           &d.stream_callbacks[si], nullptr, nullptr))) {
        spdlog::warn("[Audio] stream: CreateSourceVoice failed for '{}'", path);
        d.streams.pop_back();
        d.stream_callbacks.pop_back();
        return kInvalidSound;
    }

    // Move the file handle into the streaming sound.
    sref.file = std::move(file);
    sref.file.seekg(static_cast<std::streamoff>(sref.data_offset));

    const SoundHandle h = static_cast<SoundHandle>(sounds_max + 1 + si);
    spdlog::info("[Audio] stream loaded '{}' (handle {})", path, h);
    return h;
}

void AudioEngine::play_stream(SoundHandle h, bool loop) {
    if (!impl_ || h == kInvalidSound) return;
    const size_t si = static_cast<size_t>(h - sounds_max - 1);
    if (si >= impl_->streams.size()) return;
    auto& s = impl_->streams[si];
    if (!s.valid || !s.voice) return;

    s.voice->Stop();
    s.voice->FlushSourceBuffers();
    s.read_pos = 0;
    s.looping = loop;
    s.finished = false;
    s.current_buffer = 0;
    s.file.clear();
    s.file.seekg(static_cast<std::streamoff>(s.data_offset));

    // Submit the first two buffers.
    s.fill_and_submit(0);
    s.fill_and_submit(1);
    s.voice->Start();
}

void AudioEngine::stop_stream(SoundHandle h) {
    if (!impl_ || h == kInvalidSound) return;
    const size_t si = static_cast<size_t>(h - sounds_max - 1);
    if (si >= impl_->streams.size()) return;
    auto& s = impl_->streams[si];
    if (s.voice) s.voice->Stop();
}

bool AudioEngine::stream_finished(SoundHandle h) const {
    if (!impl_ || h == kInvalidSound) return true;
    const size_t si = static_cast<size_t>(h - sounds_max - 1);
    if (si >= impl_->streams.size()) return true;
    return impl_->streams[si].finished;
}

void AudioEngine::pause_all() {
    if (!impl_) return;
    // Stop() (without FlushSourceBuffers) pauses each voice at its current
    // playback position; Start() later resumes from exactly there.
    for (auto& s : impl_->sounds) {
        if (s.voice) s.voice->Stop();
    }
    for (auto& s : impl_->streams) {
        if (s.voice) s.voice->Stop();
    }
}

void AudioEngine::resume_all() {
    if (!impl_) return;
    // Resume every voice that still has a submitted buffer queued (i.e.
    // was actually playing before pause_all()). Voices that had already
    // finished are silent no-ops.
    for (auto& s : impl_->sounds) {
        if (s.voice) s.voice->Start();
    }
    for (auto& s : impl_->streams) {
        if (s.voice) s.voice->Start();
    }
}

}  // namespace sunset
