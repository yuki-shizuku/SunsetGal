// mf_decoder.h — Media Foundation audio decoder (Phase C).
//
// Decodes an in-memory audio blob (any Media Foundation-supported
// container/codec: MP3, FLAC, OGG/Vorbis, AAC, M4A, WAV, ...) into raw
// interleaved PCM. Windows-only, zero third-party dependency.
//
// Used by the engine's load()/load_mem() so authors can ship compressed audio
// (smaller assets, streaming-friendly) without changing any script/runtime API.

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include <windows.h>
#include <mmeapi.h>  // WAVEFORMATEX

namespace sunset {
namespace audio {

// Decode `data`/`size` (a full encoded audio file in memory) to PCM.
// Returns true on success; fills `fmt` (PCM or IEEE_FLOAT) and `pcm`.
// On failure `pcm` is left empty and false is returned.
bool decode_audio_via_mf(const std::uint8_t* data, std::size_t size,
                         WAVEFORMATEX& fmt, std::vector<std::uint8_t>& pcm);

}  // namespace audio
}  // namespace sunset
