// persist.cpp — Phase 10 save / load + settings storage (engine-side).
//
// See persist.h. The JSON readers below are intentionally tiny and
// dependency-free (they only need to parse the files *we* write), mirroring
// the runtime host's own helpers so the on-disk format is identical.

#include "sunset/persist.h"
#include "sunset/script/script_host.h"
#include "sunset/wrl_compat.h"

#include <windows.h>
#include <wincodec.h>

#include <ctime>
#include <cstdlib>
#include <cstdio>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <chrono>

#include <spdlog/spdlog.h>

#include <filesystem>
#include <string>
#include <vector>
#include <algorithm>

// Windows / WIC headers for the save-slot PNG thumbnail encoder
// (encode_png / save_slot_thumbnail). NOMINMAX is defined by the build flags.
#include <windows.h>
#include <wincodec.h>
// Windows SDK 10.0.26100.0+ removed the original <wrl/client.h>; the engine
// ships a minimal ComPtr in sunset/wrl_compat.h (matches font_renderer et al.).
#include "sunset/wrl_compat.h"
using Microsoft::WRL::ComPtr;

namespace fs = std::filesystem;

namespace sunset {
namespace {

// Extracts the "[ ... ]" array (balanced brackets) for `key`.
std::string json_array_value(const std::string& json, const std::string& key) {
    const std::string pat = "\"" + key + "\"";
    auto pos = json.find(pat);
    if (pos == std::string::npos) return {};
    pos = json.find('[', pos);
    if (pos == std::string::npos) return {};
    int depth = 0;
    for (size_t i = pos; i < json.size(); ++i) {
        if (json[i] == '[') ++depth;
        else if (json[i] == ']') {
            --depth;
            if (depth == 0) return json.substr(pos, i - pos + 1);
        }
    }
    return {};
}

int json_int_value(const std::string& json, const std::string& key, int default_val) {
    const std::string pat = "\"" + key + "\"";
    auto pos = json.find(pat);
    if (pos == std::string::npos) return default_val;
    pos = json.find(':', pos);
    if (pos == std::string::npos) return default_val;
    pos = json.find_first_of("0123456789-", pos);
    if (pos == std::string::npos) return default_val;
    char* end = nullptr;
    const long val = std::strtol(json.c_str() + pos, &end, 10);
    if (end == json.c_str() + pos) return default_val;
    return static_cast<int>(val);
}

float json_float_value(const std::string& json, const std::string& key, float default_val) {
    const std::string pat = "\"" + key + "\"";
    auto pos = json.find(pat);
    if (pos == std::string::npos) return default_val;
    pos = json.find(':', pos);
    if (pos == std::string::npos) return default_val;
    pos = json.find_first_of("0123456789.-", pos);
    if (pos == std::string::npos) return default_val;
    char* end = nullptr;
    const double val = std::strtod(json.c_str() + pos, &end);
    if (end == json.c_str() + pos) return default_val;
    return static_cast<float>(val);
}

// Quoted-string reader for *our own* settings files (mirrors json_float_value).
std::string json_string_value(const std::string& json, const std::string& key,
                              const std::string& default_val) {
    const std::string pat = "\"" + key + "\"";
    auto pos = json.find(pat);
    if (pos == std::string::npos) return default_val;
    pos = json.find(':', pos);
    if (pos == std::string::npos) return default_val;
    pos = json.find('"', pos);
    if (pos == std::string::npos) return default_val;
    pos += 1;  // skip the opening quote
    std::string out;
    const size_t n = json.size();
    for (size_t i = pos; i < n; ++i) {
        if (json[i] == '\\') {
            if (i + 1 < n) out += json[i + 1];
            ++i;
            continue;
        }
        if (json[i] == '"') break;
        out += json[i];
    }
    return out.empty() ? default_val : out;
}

std::vector<int> json_int_array(const std::string& json, const std::string& key) {
    std::vector<int> out;
    std::string arr = json_array_value(json, key);
    if (arr.empty()) return out;
    const size_t s = arr.find('[');
    const size_t e = arr.find(']', s);
    if (s == std::string::npos || e == std::string::npos) return out;
    std::string body = arr.substr(s + 1, e - s - 1);
    std::stringstream ss(body);
    std::string tok;
    while (std::getline(ss, tok, ',')) {
        const auto b = tok.find_first_not_of(" \t\r\n");
        if (b == std::string::npos) continue;
        const auto en = tok.find_last_not_of(" \t\r\n");
        tok = tok.substr(b, en - b + 1);
        try { out.push_back(std::stoi(tok)); } catch (...) {}
    }
    return out;
}

// Escape a string for safe inclusion inside a JSON "value".
std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:   out += c;
        }
    }
    return out;
}

// Local timestamp (YYYY-MM-DD HH:MM:SS) used as a slot label.
std::string current_time_string() {
    std::time_t t = std::time(nullptr);
    char buf[64];
    std::tm lt;
#if defined(_WIN32)
    localtime_s(&lt, &t);
#else
    localtime_r(&t, &lt);
#endif
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &lt);
    return std::string(buf);
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

}  // namespace

// --- public API -------------------------------------------------------------

fs::path slot_path(const fs::path& root, int slot) {
    return root / "save" / ("slot_" + std::to_string(slot) + ".json");
}

bool slot_exists(const fs::path& root, int slot) {
    return fs::exists(slot_path(root, slot));
}

int newest_slot(const fs::path& root) {
    int best = 0;
    for (int i = 1; i <= 9; ++i) {
        if (slot_exists(root, i)) best = i;
    }
    return best;
}

Settings load_settings(const fs::path& root) {
    Settings s;
    const fs::path p = root / "save" / "settings.json";
    if (!fs::exists(p)) return s;
    const std::string j = read_file(p);
    s.master_volume = json_float_value(j, "master_volume", s.master_volume);
    s.text_speed    = json_float_value(j, "text_speed",    s.text_speed);
    s.font_scale     = json_float_value(j, "font_scale",     s.font_scale);
    s.skip_mode      = json_int_value(j, "skip_mode",       s.skip_mode);
    s.lang          = json_string_value(j, "lang",          s.lang);
    s.fullscreen    = json_int_value(j, "fullscreen", 0) != 0;
    s.fx_vignette  = json_int_value(j, "fx_vignette",  0) != 0;
    s.fx_sepia     = json_int_value(j, "fx_sepia",     0) != 0;
    s.fx_scanlines = json_int_value(j, "fx_scanlines", 0) != 0;
    s.fx_hue       = json_int_value(j, "fx_hue",      0) != 0;
    s.fx_grayscale = json_int_value(j, "fx_grayscale", 0) != 0;
    s.fx_invert    = json_int_value(j, "fx_invert",   0) != 0;
    if (s.master_volume < 0.0f || s.master_volume > 1.0f) s.master_volume = 1.0f;
    if (s.font_scale    < 0.5f || s.font_scale    > 3.0f) s.font_scale    = 1.0f;
    if (s.skip_mode < 0 || s.skip_mode > 1) s.skip_mode = 0;
    return s;
}

void save_settings(const fs::path& root, const Settings& s) {
    fs::create_directories(root / "save");
    std::ostringstream oss;
    oss << "{\n";
    oss << "  \"master_volume\": " << s.master_volume << ",\n";
    oss << "  \"text_speed\": "    << s.text_speed    << ",\n";
    oss << "  \"font_scale\": "     << s.font_scale     << ",\n";
    oss << "  \"skip_mode\": "      << s.skip_mode      << ",\n";
    oss << "  \"fullscreen\": "     << (s.fullscreen ? 1 : 0) << ",\n";
    oss << "  \"fx_vignette\": "  << (s.fx_vignette  ? 1 : 0) << ",\n";
    oss << "  \"fx_sepia\": "     << (s.fx_sepia     ? 1 : 0) << ",\n";
    oss << "  \"fx_scanlines\": " << (s.fx_scanlines ? 1 : 0) << ",\n";
    oss << "  \"fx_hue\": "       << (s.fx_hue       ? 1 : 0) << ",\n";
    oss << "  \"fx_grayscale\": " << (s.fx_grayscale ? 1 : 0) << ",\n";
    oss << "  \"fx_invert\": "    << (s.fx_invert    ? 1 : 0) << ",\n";
    oss << "  \"lang\": \""         << json_escape(s.lang) << "\"\n";
    oss << "}\n";
    const fs::path p = root / "save" / "settings.json";
    std::ofstream out(p, std::ios::binary);
    out << oss.str();
    spdlog::info("[Settings] saved -> {}", p.string());
}

// Phase G2: player read flags (steps actually seen; skip-mode state).
std::vector<int> load_read_flags(const fs::path& root) {
    const fs::path p = root / "save" / "read_flags.json";
    if (!fs::exists(p)) return {};
    const std::string j = read_file(p);
    std::vector<int> out = json_int_array(j, "steps");
    // Sanitize: keep strictly positive, unique, sorted.
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    out.erase(std::remove_if(out.begin(), out.end(),
                             [](int s) { return s <= 0; }),
              out.end());
    return out;
}

void save_read_flags(const fs::path& root, const std::vector<int>& steps) {
    fs::create_directories(root / "save");
    std::vector<int> v = steps;
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
    std::ostringstream oss;
    oss << "{\n  \"steps\": [";
    for (size_t i = 0; i < v.size(); ++i) oss << (i ? ", " : "") << v[i];
    oss << "]\n}\n";
    const fs::path p = root / "save" / "read_flags.json";
    std::ofstream out(p, std::ios::binary);
    out << oss.str();
}

bool save_slot(const fs::path& root, int slot, const ScriptHost& script,
               const std::string& bg, const std::string& ch) {
    fs::create_directories(root / "save");
    const int step = script.step_index();
    const auto& choices = script.choice_path();
    std::ostringstream oss;
    oss << "{\n";
    oss << "  \"script\": \""   << json_escape(script.script_path()) << "\",\n";
    oss << "  \"step\": "       << step << ",\n";
    oss << "  \"choices\": [";
    for (size_t i = 0; i < choices.size(); ++i) {
        oss << (i ? ", " : "") << choices[i];
    }
    oss << "],\n";
    // Phase B2: persist the call/return stack as a flat [resume_step, n, c...]
    // sequence so load can rebuild it after replay_to().
    oss << "  \"call_stack\": [";
    {
        const auto& cs = script.call_stack();
        bool first_frame = true;
        for (const auto& f : cs) {
            if (!first_frame) oss << ", ";
            first_frame = false;
            oss << f.resume_step << ", " << static_cast<int>(f.resume_choices.size());
            for (int c : f.resume_choices) oss << ", " << c;
        }
    }
    oss << "],\n";
    oss << "  \"bg\": \""      << json_escape(bg) << "\",\n";
    oss << "  \"ch\": \""      << json_escape(ch) << "\",\n";
    oss << "  \"speaker\": \"" << json_escape(script.speaker()) << "\",\n";
    oss << "  \"line\": \""    << json_escape(script.line()) << "\",\n";
    oss << "  \"time\": \""    << current_time_string() << "\"\n";
    oss << "}\n";
    std::ofstream out(slot_path(root, slot), std::ios::binary);
    if (!out) return false;
    out << oss.str();
    spdlog::info("[Save] slot {} written (step {}, {} choices)", slot, step, choices.size());
    return true;
}

bool load_slot(const fs::path& root, int slot, ScriptHost& script) {
    if (!slot_exists(root, slot)) return false;
    const std::string j = read_file(slot_path(root, slot));
    const int step = json_int_value(j, "step", 0);
    const auto choices = json_int_array(j, "choices");
    if (step <= 0) return false;
    spdlog::info("[Load] slot {} -> replay to step {} ({} choices)", slot, step, choices.size());
    const bool ok = script.replay_to(step, choices);
    // Phase B2: rebuild the call/return stack from the saved flat sequence so a
    // save taken inside a subroutine resumes with a correct return address.
    const auto flat = json_int_array(j, "call_stack");
    std::vector<CallFrame> frames;
    size_t i = 0;
    while (i + 1 < flat.size()) {
        CallFrame f;
        f.resume_step = flat[i++];
        int n = flat[i++];
        if (n < 0) n = 0;
        for (int k = 0; k < n && i < flat.size(); ++k) f.resume_choices.push_back(flat[i++]);
        frames.push_back(f);
    }
    script.set_call_stack(frames);
    return ok;
}

// P2: slot management (delete / metadata / auto-rotation).
bool delete_slot(const fs::path& root, int slot) {
    if (slot <= 0) return false;
    bool removed = false;
    const fs::path jp = slot_path(root, slot);
    if (fs::exists(jp)) { std::error_code ec; fs::remove(jp, ec); removed = true; }
    const fs::path pp = root / "save" / ("slot_" + std::to_string(slot) + ".png");
    if (fs::exists(pp)) { std::error_code ec; fs::remove(pp, ec); removed = true; }
    if (removed)
        spdlog::info("[Save] deleted slot {}", slot);
    return !fs::exists(jp) && !fs::exists(pp);
}

SlotMeta slot_meta(const fs::path& root, int slot) {
    SlotMeta m;
    const fs::path jp = slot_path(root, slot);
    m.exists = fs::exists(jp);
    if (!m.exists) return m;
    std::error_code ec;
    const auto t = fs::last_write_time(jp, ec);
    if (!ec) {
        const auto sys = std::chrono::clock_cast<std::chrono::system_clock>(t);
        m.mtime_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            sys.time_since_epoch()).count();
    }
    const std::string j = read_file(jp);
    m.time = json_string_value(j, "time", "");
    return m;
}

int oldest_slot(const fs::path& root, int total) {
    int best = 0;
    long long oldest = 0;
    for (int i = 1; i <= total; ++i) {
        const SlotMeta m = slot_meta(root, i);
        if (!m.exists) continue;
        if (best == 0 || m.mtime_ms < oldest) {
            oldest = m.mtime_ms;
            best = i;
        }
    }
    return best;
}

int choose_quick_slot(const fs::path& root, int total) {
    // Prefer the lowest-numbered empty slot so the first few quick-saves fill
    // the grid top-to-bottom; once every slot is occupied, recycle the oldest.
    for (int i = 1; i <= total; ++i)
        if (!slot_exists(root, i)) return i;
    const int old = oldest_slot(root, total);
    return old > 0 ? old : 1;
}

// ---- slot thumbnails --------------------------------------------------------

void downscale_rgba(const std::uint8_t* src, int sw, int sh,
                    std::uint8_t* dst, int dw, int dh) {
    if (!src || !dst || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    // Box filter: each destination pixel averages the source pixels covered
    // by its footprint [x0,x1) x [y0,y1). Exact for integer ratios, a fair
    // average otherwise — good enough for 720p -> 480x270 thumbnails.
    const double xr = static_cast<double>(sw) / dw;
    const double yr = static_cast<double>(sh) / dh;
    for (int dy = 0; dy < dh; ++dy) {
        const int iy0 = std::max(0, static_cast<int>(std::floor(dy * yr)));
        const int iy1 = std::min(sh, static_cast<int>(std::ceil((dy + 1) * yr)));
        for (int dx = 0; dx < dw; ++dx) {
            const int ix0 = std::max(0, static_cast<int>(std::floor(dx * xr)));
            const int ix1 = std::min(sw, static_cast<int>(std::ceil((dx + 1) * xr)));
            double r = 0.0, g = 0.0, b = 0.0, a = 0.0;
            for (int sy = iy0; sy < iy1; ++sy) {
                const std::uint8_t* row = src + static_cast<size_t>(sy) * sw * 4;
                for (int sx = ix0; sx < ix1; ++sx) {
                    const std::uint8_t* p = row + static_cast<size_t>(sx) * 4;
                    r += p[0]; g += p[1]; b += p[2]; a += p[3];
                }
            }
            const double n = static_cast<double>(iy1 - iy0) * (ix1 - ix0);
            std::uint8_t* o = dst + (static_cast<size_t>(dy) * dw + dx) * 4;
            o[0] = static_cast<std::uint8_t>(r / n + 0.5);
            o[1] = static_cast<std::uint8_t>(g / n + 0.5);
            o[2] = static_cast<std::uint8_t>(b / n + 0.5);
            o[3] = static_cast<std::uint8_t>(a / n + 0.5);
        }
    }
}

bool encode_png(const std::uint8_t* rgba, int w, int h,
                std::vector<std::uint8_t>& out) {
    if (!rgba || w <= 0 || h <= 0) return false;
    // The runtime's rendering thread may already be in MTA (renderer.cpp
    // initializes COM with COINIT_MULTITHREADED); asking for STA then fails
    // with RPC_E_CHANGED_MODE. Retry with the thread's existing mode — WIC
    // works from either apartment (the imaging factory is agile).
    HRESULT hr_co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (hr_co == RPC_E_CHANGED_MODE)
        hr_co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr_co)) return false;

    bool ok = false;
    {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICBitmapEncoder>  encoder;
        ComPtr<IStream>            stream;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                       CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) &&
            SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr,
                                             &encoder)) &&
            SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) {
            ComPtr<IWICBitmapFrameEncode> frame;
            ComPtr<IPropertyBag2>         props;
            if (SUCCEEDED(encoder->CreateNewFrame(&frame, &props)) &&
                SUCCEEDED(frame->Initialize(props.Get()))) {
                WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppRGBA;
                ok = SUCCEEDED(frame->SetSize(w, h)) &&
                     SUCCEEDED(frame->SetPixelFormat(&fmt));
                // SetPixelFormat is bidirectional: the encoder may replace
                // `fmt` with the format it actually consumes (PNG usually
                // picks 32bppBGRA). Normalize our RGBA bytes to match so
                // channels don't swap in the file.
                std::vector<std::uint8_t> swapped;
                const std::uint8_t* data = rgba;
                if (ok) {
                    if (IsEqualGUID(fmt, GUID_WICPixelFormat32bppBGRA)) {
                        swapped.assign(rgba, rgba + static_cast<size_t>(w) * h * 4);
                        for (size_t i = 0; i + 3 < swapped.size(); i += 4)
                            std::swap(swapped[i], swapped[i + 2]);
                        data = swapped.data();
                    } else if (!IsEqualGUID(fmt, GUID_WICPixelFormat32bppRGBA)) {
                        ok = false;  // unsupported encoder pixel format
                    }
                }
                ok = ok &&
                     SUCCEEDED(frame->WritePixels(
                         h, static_cast<UINT>(w) * 4,
                         static_cast<UINT>(w) * static_cast<UINT>(h) * 4,
                         const_cast<BYTE*>(data))) &&
                     SUCCEEDED(frame->Commit()) &&
                     SUCCEEDED(encoder->Commit());
            }
        }
        if (ok) {
            // Rewind the in-memory stream and copy the PNG bytes out.
            STATSTG st{};
            LARGE_INTEGER zero{};
            if (SUCCEEDED(stream->Stat(&st, STATFLAG_NONAME)) &&
                st.cbSize.QuadPart > 0 &&
                SUCCEEDED(stream->Seek(zero, STREAM_SEEK_SET, nullptr))) {
                out.resize(static_cast<size_t>(st.cbSize.QuadPart));
                ULONG read = 0;
                ok = SUCCEEDED(stream->Read(
                    out.data(), static_cast<ULONG>(out.size()), &read));
                if (ok) out.resize(read);
            }
        }
    }
    if (hr_co == S_OK) CoUninitialize();  // only uninit if WE initialized it
    return ok && !out.empty();
}

bool save_slot_thumbnail(const fs::path& root, int slot,
                         const std::uint8_t* rgba, int w, int h) {
    if (!rgba || w <= 0 || h <= 0 || slot <= 0) return false;
    std::vector<std::uint8_t> thumb(
        static_cast<size_t>(kThumbWidth) * kThumbHeight * 4);
    downscale_rgba(rgba, w, h, thumb.data(), kThumbWidth, kThumbHeight);
    std::vector<std::uint8_t> png;
    if (!encode_png(thumb.data(), kThumbWidth, kThumbHeight, png)) return false;
    fs::create_directories(root / "save");
    std::ofstream out(root / "save" / ("slot_" + std::to_string(slot) + ".png"),
                      std::ios::binary);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(png.data()),
              static_cast<std::streamsize>(png.size()));
    return static_cast<bool>(out);
}

}  // namespace sunset
