#pragma once

#include <memory>
#include <string>

namespace sunset {

class Window;
class Renderer;
class AudioEngine;
class FontRenderer;
class ScriptHost;
class ResourceArchive;

struct ApplicationConfig {
    std::wstring title   = L"SunsetGal";
    int          width   = 1280;
    int          height  = 720;
    bool         vsync   = true;
    bool         fullscreen = false;  // open in borderless fullscreen (author-config)
    std::string  scriptPath;     // entry Python script (e.g. "script/main.py")
    std::string  archivePath;    // optional .vpk/.rpa archive; empty = loose files
    std::string  projectRoot;    // project working directory

    // Packaging model (see docs/ARCHITECTURE.md "Distribution model"):
    // when `scriptContainer` (a compiled `game.pyd` zipimport archive) is set,
    // the story is imported from `scriptModule` inside it instead of loading a
    // plaintext `script/main.py`. `mainPageModule` is the main-page module
    // (default "ui.main_page") imported when a packaged main page exists.
    std::string  scriptContainer;  // path to compiled game.pyd (empty = none)
    std::string  scriptModule    = "script.main";  // story entry module in the container
    std::string  mainPageModule  = "ui.main_page"; // main-page module in the container
};

class Application {
public:
    Application();
    ~Application();

    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;
    Application(Application&&) = delete;
    Application& operator=(Application&&) = delete;

    bool init(const ApplicationConfig& cfg);
    int  run();
    void shutdown();

    // Subsystems (valid after init()).
    Window&           window();
    Renderer&         renderer();
    AudioEngine&      audio();
    FontRenderer&     fonts();
    ScriptHost&       script();
    ResourceArchive&  resources();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sunset
