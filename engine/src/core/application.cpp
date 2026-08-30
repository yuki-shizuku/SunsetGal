#include "sunset/core/application.h"
#include "sunset/core/window.h"
#include "sunset/render/renderer.h"
#include "sunset/audio/audio_engine.h"
#include "sunset/font/font_renderer.h"
#include "sunset/script/script_host.h"
#include "sunset/resource/vpk.h"
#include "sunset/sunset.h"

#include <spdlog/spdlog.h>

namespace sunset {

namespace {

// Narrow a wide string lossily (log messages only).
std::string narrow(const std::wstring& w) {
    std::string out;
    out.reserve(w.size());
    for (wchar_t c : w) {
        out.push_back(static_cast<char>(c > 0x7F ? '?' : c));
    }
    return out;
}

}  // namespace

struct Application::Impl {
    ApplicationConfig           cfg;
    std::unique_ptr<Window>           window;
    std::unique_ptr<Renderer>         renderer;
    std::unique_ptr<AudioEngine>      audio;
    std::unique_ptr<FontRenderer>     fonts;
    std::unique_ptr<ScriptHost>       script;
    std::unique_ptr<ResourceArchive>  resources;
    bool initialized = false;
};

Application::Application()  = default;
Application::~Application() { shutdown(); }

bool Application::init(const ApplicationConfig& cfg) {
    impl_ = std::make_unique<Impl>();
    impl_->cfg = cfg;

    spdlog::info("SunsetGal {}.{}.{} initializing", engine_version().major,
               engine_version().minor, engine_version().patch);
    spdlog::info("  title    : {}", narrow(cfg.title));
    spdlog::info("  size     : {}x{}", cfg.width, cfg.height);
    spdlog::info("  vsync    : {}", cfg.vsync);
    spdlog::info("  fullscreen: {}", cfg.fullscreen);
    spdlog::info("  project  : {}", cfg.projectRoot);
    spdlog::info("  script   : {}", cfg.scriptPath);
    spdlog::info("  archive  : {}", cfg.archivePath);
    if (!cfg.scriptContainer.empty()) {
        spdlog::info("  package  : {} (module '{}')", cfg.scriptContainer,
                     cfg.scriptModule);
    }

    // ---- Window (Phase 1 — real Win32) ------------------------------------
    impl_->window = std::make_unique<Window>();
    if (!impl_->window->create(cfg.title, cfg.width, cfg.height, cfg.fullscreen)) {
        spdlog::critical("Failed to create Win32 window");
        return false;
    }

    // ---- Renderer (Phase 2 — stub for now) --------------------------------
    // Initialize at the window's *device* size (after DPI scaling in
    // Window::create) so the swap chain matches the client area from frame 0.
    // At 96 DPI this equals cfg.width/height; on HiDPI it is the scaled size.
    impl_->renderer = std::make_unique<Renderer>();
    if (!impl_->renderer->init(impl_->window->native_handle(),
                               impl_->window->width(), impl_->window->height(),
                               cfg.vsync)) {
        spdlog::warn("Renderer init returned false; continuing with stub");
    }

    // ---- Audio (Phase 4) --------------------------------------------------
    impl_->audio = std::make_unique<AudioEngine>();
    impl_->audio->init();

    // ---- Fonts (Phase 2 — real DirectWrite) ------------------------------
    impl_->fonts = std::make_unique<FontRenderer>();
    impl_->fonts->init();
    impl_->renderer->set_fonts(impl_->fonts.get());

    // ---- Resources (Phase 4) ---------------------------------------------
    impl_->resources = std::make_unique<ResourceArchive>();
    if (!cfg.archivePath.empty()) {
        impl_->resources->open(cfg.archivePath);
    } else {
        impl_->resources->set_root(cfg.projectRoot);
    }
    impl_->renderer->set_resource_root(cfg.projectRoot.c_str());

    // ---- Scripting (Phase 3) ---------------------------------------------
    impl_->script = std::make_unique<ScriptHost>();
    impl_->script->init();
    if (!cfg.scriptContainer.empty()) {
        // Packaging model: import the story from a compiled game.pyd container.
        if (!impl_->script->load_from_package(cfg.scriptContainer,
                                              cfg.scriptModule)) {
            spdlog::warn("[Script] failed to load package '{}' (module '{}')",
                         cfg.scriptContainer, cfg.scriptModule);
        }
    } else if (!cfg.scriptPath.empty()) {
        impl_->script->load_file(cfg.scriptPath);
    }

    impl_->window->show();
    impl_->initialized = true;
    spdlog::info("SunsetGal ready");
    return true;
}

int Application::run() {
    if (!impl_ || !impl_->initialized) return -1;
    spdlog::info("Entering main loop");

    while (!impl_->window->should_close()) {
        impl_->window->poll_events();

        // Surface resize detection (Phase 2): keep the swap chain in sync.
        const int ww = impl_->window->width();
        const int wh = impl_->window->height();
        if (ww != impl_->renderer->width() || wh != impl_->renderer->height()) {
            impl_->renderer->resize(ww, wh);
        }

        impl_->script->tick(1.0 / 60.0);
        impl_->renderer->begin_frame();
        impl_->renderer->end_frame();
    }
    spdlog::info("Main loop exited");
    return 0;
}

void Application::shutdown() {
    if (!impl_) return;
    if (impl_->script)     impl_->script->shutdown();
    if (impl_->resources)  impl_->resources->close();
    if (impl_->fonts)      impl_->fonts->shutdown();
    if (impl_->audio)      impl_->audio->shutdown();
    if (impl_->renderer)   impl_->renderer->shutdown();
    if (impl_->window)     impl_->window->destroy();
    impl_.reset();
}

Window&          Application::window()    { return *impl_->window;    }
Renderer&        Application::renderer()  { return *impl_->renderer;  }
AudioEngine&     Application::audio()     { return *impl_->audio;     }
FontRenderer&    Application::fonts()     { return *impl_->fonts;     }
ScriptHost&      Application::script()    { return *impl_->script;    }
ResourceArchive& Application::resources() { return *impl_->resources; }

}  // namespace sunset
