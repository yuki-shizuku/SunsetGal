#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace sunset {

using SoundHandle = std::uint64_t;
constexpr SoundHandle kInvalidSound = 0;
constexpr std::uint64_t sounds_max = 0x00FFFFFF;  // 16M in-memory sounds

enum class SoundType {
    BGM,
    Voice,
    SE,
};

class AudioEngine {
public:
    AudioEngine();
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    bool init();
    void shutdown();

    SoundHandle load(const std::string& path, SoundType type);
    // Phase 4: load a WAV (PCM 8/16-bit or IEEE float) from memory — used for
    // resources read out of a .vpk archive.
    SoundHandle load_mem(const void* wav_data, std::size_t size, SoundType type);
    void        release(SoundHandle h);

    void play(SoundHandle h, bool loop = false);
    void stop(SoundHandle h);
    void set_volume(SoundHandle h, float v);  // 0.0 .. 1.0

    // P2: true while the voice still has queued/playing buffers. Used by the
    // runtime to detect when a one-shot voice/SFX line has finished so it can
    // restore a ducked BGM. Looping BGM stays "playing" for its whole life.
    bool is_playing(SoundHandle h) const;

    // Freeze / resume EVERY currently-playing voice at once. Used to pause
    // all audio while the pause menu is open (standard visual-novel
    // behavior) and to resume exactly where it left off when the menu
    // closes. Voices are Stop()'d (NOT Flush'd) so their playback
    // position is preserved across the pause.
    void pause_all();
    void resume_all();

    // Phase 5: streaming audio (loads headers only, streams chunks from disk).
    // Returns kInvalidSound on failure. The file must remain accessible.
    SoundHandle load_stream(const std::string& path, SoundType type);
    void play_stream(SoundHandle h, bool loop = false);
    void stop_stream(SoundHandle h);
    bool stream_finished(SoundHandle h) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sunset
