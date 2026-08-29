// sunset.h — umbrella include for the SunsetGal engine.
#pragma once

#include "sunset/core/application.h"
#include "sunset/core/window.h"
#include "sunset/render/renderer.h"
#include "sunset/audio/audio_engine.h"
#include "sunset/font/font_renderer.h"
#include "sunset/script/script_host.h"
#include "sunset/resource/vpk.h"

namespace sunset {

struct EngineVersion {
    int major;
    int minor;
    int patch;
};

inline constexpr EngineVersion kEngineVersion{0, 2, 0};

inline EngineVersion engine_version() {
    return kEngineVersion;
}

}  // namespace sunset
