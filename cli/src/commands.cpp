#include "commands.h"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

#include <fmt/core.h>
#include <spdlog/spdlog.h>

#include "sunset/sunset.h"

namespace fs = std::filesystem;

namespace sunset::cli {

namespace {

// Narrow string (given code page) -> fs::path (wide internally). Windows
// std::filesystem assumes wide paths; constructing from a narrow string
// would use the ANSI code page, which corrupts UTF-8 string literals on a
// GBK console. Callers pick the code page that produced their bytes:
//   utf8_path() — /utf-8 compiled literals (e.g. SUNSET_TEMPLATES_DIR)
//   acp_path()  — argv / current_path() (system ANSI code page)
fs::path to_path(const std::string& s, UINT cp) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(cp, 0, s.data(),
                                      static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return fs::path(s);  // fall back to native conversion
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(cp, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return fs::path(w);
}

fs::path utf8_path(const std::string& s) { return to_path(s, CP_UTF8); }
fs::path acp_path(const std::string& s) { return to_path(s, CP_ACP); }

}  // namespace

void print_help(const std::string& prog) {
    fmt::print(
        "SunsetGal CLI (sunset-gal) — 2D Visual Novel engine toolchain\n"
        "\n"
        "Usage: {} <command> [args]\n"
        "\n"
        "Commands:\n"
        "  make|init <name>         Scaffold a new project from the default template.\n"
        "  package <project_dir>    Compile author .py -> game.pyd and assets -> assets.rpa.\n"
        "  build   <project_dir>    Deprecated: forwarded to 'package' (the legacy .vpk is gone).\n"
        "  run     <project_dir>    Launch run.exe with the project (forwards --font, --width,\n"
        "                           --height, --bg-color, --text-speed, --shot, --pause, ...).\n"
        "  info    <project_dir>    Print the project's manifest, archives, and entry-point status.\n"
        "  list    <project_dir>    List source files (assets / script / ui) with sizes.\n"
        "  clean   <project_dir>    Remove generated artifacts (game.pyd, game/, assets.rpa, assets.vpk).\n"
        "  check   <project_dir>    Validate the project: manifest structure, .py syntax, asset refs.\n"
        "  version                  Print engine + CLI version.\n"
        "  help                     Show this help.\n"
        "\n"
        "Examples:\n"
        "  {} make  my_novel\n"
        "  {} package my_novel\n"
        "  {} run   my_novel\n",
        prog, prog, prog, prog
    );
}

#ifndef SUNSET_CLI_VERSION
#  define SUNSET_CLI_VERSION "0.1.0"
#endif

int cmd_version(const Context& /*ctx*/, const std::vector<std::string>& /*args*/) {
    const auto v = sunset::engine_version();
    fmt::print("sunset-gal CLI " SUNSET_CLI_VERSION "  (engine {}.{}.{})\n",
               v.major, v.minor, v.patch);
    return 0;
}

namespace {

int copy_directory(const fs::path& src, const fs::path& dst) {
    std::error_code ec;
    fs::create_directories(dst, ec);
    if (ec) {
        spdlog::error("Failed to create {}: {}", dst.string(), ec.message());
        return 1;
    }
    for (auto it = fs::recursive_directory_iterator(src, ec);
         !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        const auto& entry = *it;
        const auto rel    = fs::relative(entry.path(), src, ec);
        if (ec) continue;
        const auto target = dst / rel;
        if (entry.is_directory(ec)) {
            fs::create_directories(target, ec);
        } else if (entry.is_regular_file(ec)) {
            if (target.parent_path().empty() == false) {
                fs::create_directories(target.parent_path(), ec);
            }
            fs::copy_file(entry.path(), target,
                          fs::copy_options::overwrite_existing, ec);
            if (ec) {
                spdlog::error("Copy failed {} -> {}: {}",
                              entry.path().string(), target.string(), ec.message());
                return 1;
            }
        }
    }
    if (ec) {
        spdlog::error("Iteration error: {}", ec.message());
        return 1;
    }
    return 0;
}

}  // namespace

int cmd_make(const Context& ctx, const std::vector<std::string>& args) {
    if (args.empty()) {
        fmt::print(stderr, "Usage: {} make <name>\n", ctx.program_name);
        return 1;
    }
    const std::string name    = args[0];
    // SUNSET_TEMPLATES_DIR is a UTF-8 literal; argv/name use the ANSI page.
    const fs::path    src_tpl = utf8_path(ctx.templates_dir) / "default_project";
    const fs::path    dst     = acp_path(ctx.cwd) / acp_path(name);

    std::error_code ec;
    if (fs::exists(dst, ec)) {
        spdlog::error("Target already exists: {}", dst.string());
        return 1;
    }
    if (!fs::exists(src_tpl, ec)) {
        spdlog::error("Template not found: {}", src_tpl.string());
        return 1;
    }

    spdlog::info("Scaffolding project '{}' from {}", name, src_tpl.string());
    if (copy_directory(src_tpl, dst) != 0) {
        spdlog::error("Scaffolding failed.");
        return 1;
    }

    // Bundle the engine runtime into the project root so the project is
    // directly launchable: double-click SunsetGal.exe (run.exe treats its
    // working directory as the project root) or `python run.py`.
    fs::path run_exe;
    {
        const fs::path exe_dir = acp_path(ctx.program_name).parent_path();
        for (const fs::path cand : {exe_dir / "run.exe",
                                    exe_dir / "Release" / "run.exe",
                                    exe_dir.parent_path() / "bin" / "run.exe",
                                    acp_path(ctx.cwd) / "build" / "bin" / "run.exe",
                                    acp_path(ctx.cwd) / "build" / "bin" / "Release" / "run.exe",
                                    acp_path(ctx.cwd) / "bin" / "run.exe"}) {
            std::error_code ec_exists;
            if (fs::exists(cand, ec_exists)) { run_exe = cand; break; }
        }
    }
    if (!run_exe.empty()) {
        const fs::path dst_exe = dst / "SunsetGal.exe";
        std::error_code ec_copy;
        fs::copy_file(run_exe, dst_exe, fs::copy_options::overwrite_existing, ec_copy);
        if (!ec_copy) {
            fmt::print("Bundled runtime: ./{}/SunsetGal.exe\n", name);
        } else {
            spdlog::warn("Could not bundle runtime into '{}': {}",
                         dst_exe.string(), ec_copy.message());
        }
    } else {
        spdlog::warn("run.exe not found; project has no bundled exe "
                     "(run.py will launch it once the engine is built).");
    }

    fmt::print("Created project at ./{}\n", name);
    fmt::print("Next:\n");
    fmt::print("  cd {}\n", name);
    fmt::print("  python run.py            # launch (or double-click SunsetGal.exe)\n");
    fmt::print("  sunset-gal package .     # compile .py -> game.pyd, assets -> assets.rpa\n");
    fmt::print("  sunset-gal run   .       # launch via CLI\n");
    return 0;
}

int cmd_run(const Context& ctx, const std::vector<std::string>& args) {
    if (args.empty()) {
        fmt::print(stderr,
                   "Usage: {} run <project_dir> [--font path.ttf] [--font-size px]\n"
                   "                            [--bg-color R,G,B] [--text-speed cps]\n"
                   "                            [--width W] [--height H] [--title T]\n"
                   "                            [--shot out.png] [--frames N]\n"
                   "                            [--novsync] [--loose] [--pause]\n"
                   "  Debug options:\n"
                   "    --debug            Show the live debug HUD (F3 toggles it at runtime).\n"
                   "    --log-level L      Set runtime log verbosity: trace|debug|info|warn|error.\n"
                   "    -v, --verbose      Alias for --log-level debug.\n"
                   "    --no-audio         Mute all audio (BGM/SFX/voice).\n"
                   "    --trace            Log every new script step to the console.\n",
                   ctx.program_name);
        return 1;
    }
    const fs::path project_dir = acp_path(args[0]);
    const fs::path exe_dir     = acp_path(ctx.program_name).parent_path();

    // Locate run.exe: next to the CLI, or under build/bin, or under bin/ (dev tree).
    fs::path run_exe;
    for (const fs::path cand : {exe_dir / "run.exe",
                                exe_dir / "Release" / "run.exe",
                                exe_dir.parent_path() / "bin" / "run.exe",
                                fs::current_path() / "build" / "bin" / "run.exe",
                                fs::current_path() / "build" / "bin" / "Release" / "run.exe",
                                fs::current_path() / "bin" / "run.exe"}) {
        std::error_code ec;
        if (fs::exists(cand, ec)) { run_exe = cand; break; }
    }
    if (run_exe.empty()) {
        spdlog::error("run.exe not found next to {}", ctx.program_name);
        return 1;
    }

    // Build the command line: pass through supported CLI args.
    std::string cmd = "\"" + run_exe.string() + "\" \"" + project_dir.string() + "\"";
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        // Forward known runtime flags.
        if (a == "--font" && i + 1 < args.size()) {
            cmd += " --font \"" + args[++i] + "\"";
        } else if (a == "--font-size" && i + 1 < args.size()) {
            cmd += " --font-size " + args[++i];
        } else if (a == "--bg-color" && i + 1 < args.size()) {
            cmd += " --bg-color " + args[++i];
        } else if (a == "--text-speed" && i + 1 < args.size()) {
            cmd += " --text-speed " + args[++i];
        } else if (a == "--width" && i + 1 < args.size()) {
            cmd += " --width " + args[++i];
        } else if (a == "--height" && i + 1 < args.size()) {
            cmd += " --height " + args[++i];
        } else if (a == "--title" && i + 1 < args.size()) {
            cmd += " --title \"" + args[++i] + "\"";
        } else if (a == "--shot" && i + 1 < args.size()) {
            cmd += " --shot \"" + args[++i] + "\"";
        } else if (a == "--frames" && i + 1 < args.size()) {
            cmd += " --frames " + args[++i];
        } else if (a == "--novsync" || a == "--loose" || a == "--pause") {
            cmd += " " + a;
        } else if (a == "--debug" || a == "--no-audio" || a == "--trace") {
            cmd += " " + a;
        } else if (a == "--log-level" && i + 1 < args.size()) {
            cmd += " --log-level " + args[++i];
        } else if (a == "-v" || a == "--verbose") {
            cmd += " -v";
        }
    }

    spdlog::info("Launching: {}", cmd);
    return std::system(cmd.c_str());
}

// Locate a Python interpreter (lightweight tooling, allowed by the tech-stack
// policy in docs/TECH_STACK.md). Packaging only *compiles* author .py -> game.pyd
// (never executes project code), so a dev-host Python is sufficient.
std::string find_python() {
    if (const char* env = std::getenv("SG_PYTHON")) {
        if (*env) return env;
    }
    // The embedded runtime is CPython 3.10, so the packager MUST compile author
    // .py with a *matching* interpreter — the resulting .pyc bytecode magic must
    // agree with the runtime or zipimport fails with "bad magic number". Prefer
    // 3.10-pinned commands before falling back to a generic `python` (which may
    // be a different minor version and silently emit incompatible bytecode).
    for (const char* cand : {"py -3.10", "python3.10", "python310",
                             "python", "py", "python3"}) {
        const std::string test = std::string(cand) + " --version >nul 2>&1";
        if (std::system(test.c_str()) == 0) return cand;
    }
    return {};
}

// Locate the shared packager (engine repo's scripts/ dir). The CLI is deployed
// to <repo>/bin/, so ../scripts/package_project.py is the canonical location.
fs::path find_packager(const fs::path& exe_dir, const fs::path& cwd) {
    const std::vector<fs::path> cands = {
        exe_dir.parent_path() / "scripts" / "package_project.py",
        cwd / "scripts" / "package_project.py",
        exe_dir.parent_path().parent_path() / "scripts" / "package_project.py",
    };
    std::error_code ec;
    for (const auto& c : cands) {
        if (fs::exists(c, ec)) return c;
    }
    return {};
}

// Launch the shared Python packager via CreateProcessW (wide args) so CJK
// project/packager paths survive without any ANSI code-page conversion. The
// host console may be UTF-8 while the C runtime defaults to GBK; a narrow
// std::system() would mangle CJK paths, so we pass UTF-16 directly.
int launch_packager(const std::wstring& packager, const std::wstring& project,
                    const std::vector<std::wstring>& extra,
                    const std::string& python = "python") {
    // Honor the interpreter resolved by find_python() (which prefers a 3.10
    // build matching the embedded runtime) rather than hardcoding `python`,
    // which previously ignored SG_PYTHON and silently produced wrong-version
    // bytecode. `python` may contain a switch (e.g. "py -3.10").
    std::wstring pyw = utf8_path(python).wstring();
    std::wstring cmd = pyw + L" \"" + packager + L"\" \"" + project + L"\"";
    for (const auto& a : extra) cmd += L" " + a;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0,
                        nullptr, nullptr, &si, &pi)) {
        spdlog::error("Failed to launch python packager (error {}).",
                      GetLastError());
        return -1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD rc = 0;
    GetExitCodeProcess(pi.hProcess, &rc);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(rc);
}

int cmd_package(const Context& ctx, const std::vector<std::string>& args) {
    if (args.empty()) {
        fmt::print(stderr,
                   "Usage: {} package <project_dir> [--zip name] [--method zip|cython]\n",
                   ctx.program_name);
        return 1;
    }
    const fs::path project_dir = acp_path(args[0]);
    if (!fs::is_directory(project_dir)) {
        spdlog::error("Not a project directory: {}", project_dir.string());
        return 1;
    }

    const std::string py = find_python();
    if (py.empty()) {
        spdlog::error("Python interpreter not found (needed to compile author .py "
                      "-> game.pyd). Install Python 3.10+ or set SG_PYTHON to its path.");
        return 1;
    }
    const fs::path packager = find_packager(acp_path(ctx.program_name).parent_path(),
                                            acp_path(ctx.cwd));
    if (packager.empty()) {
        spdlog::error("package_project.py not found (expected in the engine scripts/ dir).");
        return 1;
    }

    std::string method = "zip";
    std::vector<std::wstring> extra;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--zip" && i + 1 < args.size()) {
            extra.push_back(L"--zip \"" + acp_path(args[++i]).wstring() + L"\"");
        } else if (args[i] == "--method" && i + 1 < args.size()) {
            method = args[++i];
            extra.push_back(L"--method \"" + acp_path(method).wstring() + L"\"");
        }
    }
    spdlog::info("Packaging project (method={}, assets -> assets.rpa)", method);
    const int rc = launch_packager(packager.wstring(), project_dir.wstring(), extra, py);
    if (rc != 0) {
        spdlog::error("Packaging failed (packager exit code {}).", rc);
        return rc;
    }
    fmt::print("Packaged: {} -> {} + assets.rpa\n", project_dir.string(),
               method == "cython" ? "game/ (real .pyd)" : "game.pyd");
    fmt::print("Next: sunset-gal run {}\n", project_dir.string());
    return 0;
}

// ---------------------------------------------------------------------------
// info / list / clean
// ---------------------------------------------------------------------------

namespace {

// Minimal "key": "value" reader (replicates runtime's parser shape so we don't
// have to link a third-party JSON lib). Returns "" for missing keys; trims
// surrounding quotes on string values.
std::string read_manifest_field(const std::string& json, const std::string& key) {
    const std::string pat = "\"" + key + "\"";
    const auto pos = json.find(pat);
    if (pos == std::string::npos) return {};
    auto colon = json.find(':', pos);
    if (colon == std::string::npos) return {};
    auto i = colon + 1;
    while (i < json.size() && (json[i] == ' ' || json[i] == '\t')) ++i;
    if (i >= json.size()) return {};
    if (json[i] == '"') {
        const auto end = json.find('"', i + 1);
        if (end == std::string::npos) return {};
        return json.substr(i + 1, end - i - 1);
    }
    // Object: walk to the matching closing brace so nested blocks survive.
    if (json[i] == '{') {
        int depth = 0;
        size_t end = i;
        for (size_t k = i; k < json.size(); ++k) {
            if (json[k] == '{') ++depth;
            else if (json[k] == '}') { --depth; if (depth == 0) { end = k; break; } }
        }
        return json.substr(i, end - i + 1);
    }
    const auto end = json.find_first_of(",\n}", i);
    return json.substr(i, end - i);
}

bool exists_file(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}
bool exists_dir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}

// Count slots present under the project's slot dir (slot_1.json .. slot_9.json).
int count_save_slots(const fs::path& project_dir) {
    int n = 0;
    for (int i = 1; i <= 9; ++i) {
        if (exists_file(project_dir / ("slot_" + std::to_string(i) + ".json"))) ++n;
    }
    return n;
}

void human_size(std::uintmax_t bytes, char* out, size_t out_sz) {
    if (bytes < 1024) {
        std::snprintf(out, out_sz, "%ju B", bytes);
    } else if (bytes < 1024 * 1024) {
        std::snprintf(out, out_sz, "%.1f KB", bytes / 1024.0);
    } else if (bytes < 1024ull * 1024 * 1024) {
        std::snprintf(out, out_sz, "%.1f MB", bytes / (1024.0 * 1024));
    } else {
        std::snprintf(out, out_sz, "%.2f GB", bytes / (1024.0 * 1024 * 1024));
    }
}

}  // namespace

int cmd_info(const Context& /*ctx*/, const std::vector<std::string>& args) {
    if (args.empty()) {
        fmt::print(stderr, "Usage: sunset-gal info <project_dir>\n");
        return 1;
    }
    const fs::path project_dir = acp_path(args[0]);
    if (!exists_dir(project_dir)) {
        spdlog::error("Not a project directory: {}", project_dir.string());
        return 1;
    }

    fmt::print("SunsetGal project: {}\n", project_dir.string());
    fmt::print("{}\n", std::string(60, '-'));

    const fs::path manifest_path = project_dir / "sg_project.json";
    if (!exists_file(manifest_path)) {
        fmt::print("  sg_project.json : (missing — runtime will use defaults)\n");
    } else {
        const std::string manifest = [&]() {
            std::ifstream in(manifest_path);
            std::stringstream ss; ss << in.rdbuf();
            return ss.str();
        }();
        const std::string name    = read_manifest_field(manifest, "name");
        const std::string version = read_manifest_field(manifest, "version");
        const std::string engine  = read_manifest_field(manifest, "engine");
        const std::string entry   = read_manifest_field(manifest, "entry");
        const std::string font    = read_manifest_field(manifest, "font");
        const std::string size    = read_manifest_field(manifest, "font_size");
        const std::string ts      = read_manifest_field(manifest, "text_speed");
        const std::string aa      = read_manifest_field(manifest, "auto_advance");
        const std::string win     = read_manifest_field(manifest, "window");
        fmt::print("  manifest        : {} ({} bytes)\n", manifest_path.string(),
                   fs::file_size(manifest_path));
        if (!name.empty())    fmt::print("  name            : {}\n", name);
        if (!version.empty()) fmt::print("  version         : {}\n", version);
        if (!engine.empty())  fmt::print("  engine target   : {}\n", engine);
        if (!entry.empty()) {
            const bool ok = exists_file(project_dir / entry);
            fmt::print("  entry           : {}{}\n", entry,
                       ok ? "" : "  [MISSING]");
        }
        if (!font.empty()) {
            const bool ok = exists_file(project_dir / font);
            fmt::print("  font            : {}{}\n", font,
                       ok ? "" : "  [MISSING]");
        }
        if (!size.empty())  fmt::print("  font_size       : {} px\n", size);
        if (!ts.empty())    fmt::print("  text_speed      : {} cps\n", ts);
        if (!aa.empty())    fmt::print("  auto_advance    : {} s\n", aa);
        if (!win.empty())   fmt::print("  window          : {}\n", win);
    }

    // Resource archive
    const fs::path rpa = project_dir / "assets.rpa";
    const fs::path vpk = project_dir / "assets.vpk";
    if (exists_file(rpa)) {
        char sz[32]; human_size(fs::file_size(rpa), sz, sizeof(sz));
        fmt::print("  resource archive: assets.rpa ({})\n", sz);
    } else if (exists_file(vpk)) {
        char sz[32]; human_size(fs::file_size(vpk), sz, sizeof(sz));
        fmt::print("  resource archive: assets.vpk ({}) [legacy]\n", sz);
    } else if (exists_dir(project_dir / "assets")) {
        fmt::print("  resource archive: loose files (assets/)\n");
    } else {
        fmt::print("  resource archive: (none — add an assets/ dir or run `package`)\n");
    }

    // Compiled script container
    const fs::path pyd = project_dir / "game.pyd";
    const fs::path pyd_dir = project_dir / "game";
    if (exists_file(pyd)) {
        char sz[32]; human_size(fs::file_size(pyd), sz, sizeof(sz));
        fmt::print("  script container: game.pyd ({})\n", sz);
    } else if (exists_dir(pyd_dir)) {
        int n = 0; std::error_code ec;
        for (auto it = fs::recursive_directory_iterator(pyd_dir, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (it->is_regular_file(ec)) ++n;
        }
        fmt::print("  script container: game/ ({} files, cython)\n", n);
    } else {
        fmt::print("  script container: (plaintext .py — pack with `package`)\n");
    }

    // Save slots
    const int slots = count_save_slots(project_dir);
    fmt::print("  save slots      : {} / 9\n", slots);

    fmt::print("Next:\n");
    fmt::print("  sunset-gal package {}  # compile + pack\n", project_dir.string());
    fmt::print("  sunset-gal run    {}  # launch\n", project_dir.string());
    return 0;
}

int cmd_list(const Context& /*ctx*/, const std::vector<std::string>& args) {
    if (args.empty()) {
        fmt::print(stderr, "Usage: sunset-gal list <project_dir>\n");
        return 1;
    }
    const fs::path project_dir = acp_path(args[0]);
    if (!exists_dir(project_dir)) {
        spdlog::error("Not a project directory: {}", project_dir.string());
        return 1;
    }

    const std::vector<fs::path> roots = {"assets", "script", "ui"};
    std::uintmax_t total_bytes = 0;
    int total_files = 0;
    for (const fs::path& root : roots) {
        const fs::path dir = project_dir / root;
        fmt::print("{}:/\n", root.string());
        if (!exists_dir(dir)) {
            fmt::print("  (absent)\n");
            continue;
        }
        std::error_code ec;
        for (auto it = fs::recursive_directory_iterator(dir, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (!it->is_regular_file(ec)) continue;
            const auto rel = fs::relative(it->path(), dir, ec);
            const auto sz  = it->file_size(ec);
            total_bytes += sz; ++total_files;
            char human[32]; human_size(sz, human, sizeof(human));
            fmt::print("  {:<60}  {}\n", rel.generic_string(), human);
        }
    }
    char total_h[32]; human_size(total_bytes, total_h, sizeof(total_h));
    fmt::print("\n{} files, {}\n", total_files, total_h);
    return 0;
}

int cmd_clean(const Context& /*ctx*/, const std::vector<std::string>& args) {
    if (args.empty()) {
        fmt::print(stderr, "Usage: sunset-gal clean <project_dir>\n");
        return 1;
    }
    const fs::path project_dir = acp_path(args[0]);
    if (!exists_dir(project_dir)) {
        spdlog::error("Not a project directory: {}", project_dir.string());
        return 1;
    }

    // Generated artifacts only — never touch author sources (assets/, script/,
    // ui/, sg_project.json, run.py, …).
    const std::vector<fs::path> artifacts = {
        project_dir / "game.pyd",
        project_dir / "game",
        project_dir / "assets.rpa",
        project_dir / "assets.vpk",
    };
    int removed = 0;
    for (const auto& a : artifacts) {
        std::error_code ec_exists;
        if (!fs::exists(a, ec_exists)) continue;
        // remove_all returns the number of entries removed, not the byte count;
        // measure the size up front so the report is accurate.
        const std::uintmax_t bytes = fs::file_size(a, ec_exists);
        std::error_code ec_remove;
        fs::remove_all(a, ec_remove);
        if (ec_remove) {
            spdlog::warn("Could not remove {}: {}", a.string(), ec_remove.message());
            continue;
        }
        char sz[32]; human_size(bytes, sz, sizeof(sz));
        fmt::print("  removed: {} ({})\n", a.string(), sz);
        ++removed;
    }
    if (removed == 0) fmt::print("Nothing to clean (no generated artifacts).\n");
    else fmt::print("Cleaned {} artifact(s) from {}\n", removed, project_dir.string());
    return 0;
}

// ---------------------------------------------------------------------------
// check — static validation of an author project.
// ---------------------------------------------------------------------------
int cmd_check(const Context& ctx, const std::vector<std::string>& args) {
    if (args.empty()) {
        fmt::print(stderr, "Usage: sunset-gal check <project_dir>\n");
        return 1;
    }
    const fs::path project_dir = acp_path(args[0]);
    if (!exists_dir(project_dir)) {
        spdlog::error("Not a project directory: {}", project_dir.string());
        return 1;
    }
    const std::string py = find_python();
    if (py.empty()) {
        spdlog::error("Python interpreter not found (needed for .py syntax checks). "
                      "Install Python 3.10+ or set SG_PYTHON to its path.");
        return 1;
    }
    const fs::path checker = find_packager(acp_path(ctx.program_name).parent_path(),
                                           acp_path(ctx.cwd));
    if (checker.empty()) {
        spdlog::error("check_project.py not found (expected in the engine scripts/ dir).");
        return 1;
    }
    // check_project.py lives next to the packager; swap the filename.
    const fs::path checker_py = checker.parent_path() / "check_project.py";
    if (!exists_file(checker_py)) {
        spdlog::error("{} not found.", checker_py.string());
        return 1;
    }
    spdlog::info("Checking project '{}' (manifest, .py syntax, asset refs)...",
                 project_dir.string());
    const int rc = launch_packager(checker_py.wstring(), project_dir.wstring(), {}, py);
    if (rc == 0)
        fmt::print("Check OK: {} passed all checks.\n", project_dir.string());
    else
        fmt::print("Check FAILED: {} has problems (see above).\n",
                   project_dir.string());
    return rc;
}

}  // namespace sunset::cli
