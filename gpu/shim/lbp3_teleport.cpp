// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: LittleBigPlanet 3 teleport for testing (F86, see lbp3_teleport.h).

#include "lbp3_teleport.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <SDL3/SDL.h>
#include "../lbp3gpu.h"
#include "lbp3_freecam.h"
#include "lbp3_overlay.h"

namespace Lbp3Teleport {
namespace {

struct Pos {
    float x = 0, y = 0, z = 0;
};
using LevelSlots = std::map<std::string, Pos>;

std::mutex mutex;
Info info;                                    // last report (under mutex)
std::map<std::string, LevelSlots> slots;      // level key -> slot name -> position (under mutex)
bool slots_loaded = false;
std::deque<Lbp3TeleportRequest> requests;     // for the runtime (under mutex)

// LBP3_TELEPORT / LBP3_TELEPORT_LEVEL / LBP3_TELEPORT_DELAY / LBP3_TELEPORT_LOG(_EVERY)
std::string env_target, env_level;
double env_delay = 3.0, log_every = 2.0;
bool env_read = false, env_done = false, log_on = false;
Uint64 controllable_since = 0, last_log = 0;
std::string controllable_level;

std::string Lower(std::string s) {
    for (char& c : s) {
        c = (char)std::tolower((unsigned char)c);
    }
    return s;
}

std::filesystem::path FilePath() {
    const char* data = std::getenv("LBP3_DATA_DIR");
    std::filesystem::path base = data && *data ? std::filesystem::path(data) : std::filesystem::current_path();
    return base / "teleport.json";
}

// ---- teleport.json: {"levels": {"<level>": {"<slot>": [x, y, z], ...}, ...}} (written by Save) ----
struct Parser {
    const char* p;
    const char* end;
    void Skip() {
        while (p < end && std::isspace((unsigned char)*p)) {
            ++p;
        }
    }
    bool Eat(char c) {
        Skip();
        if (p < end && *p == c) {
            ++p;
            return true;
        }
        return false;
    }
    bool String(std::string& out) {
        Skip();
        if (p >= end || *p != '"') {
            return false;
        }
        ++p;
        out.clear();
        while (p < end && *p != '"') {
            if (*p == '\\' && p + 1 < end) {
                ++p;
                const char c = *p++;
                out += c == 'n' ? '\n' : c == 't' ? '\t' : c;
                continue;
            }
            out += *p++;
        }
        if (p >= end) {
            return false;
        }
        ++p;
        return true;
    }
    bool Number(float& out) {
        Skip();
        char* e = nullptr;
        out = std::strtof(p, &e);
        if (e == p) {
            return false;
        }
        p = e;
        return true;
    }
    bool Value() { // skips any value (unknown keys)
        Skip();
        if (p >= end) {
            return false;
        }
        if (*p == '"') {
            std::string s;
            return String(s);
        }
        if (*p == '{' || *p == '[') {
            const char close = *p == '{' ? '}' : ']';
            ++p;
            if (Eat(close)) {
                return true;
            }
            do {
                if (close == '}') {
                    std::string k;
                    if (!String(k) || !Eat(':')) {
                        return false;
                    }
                }
                if (!Value()) {
                    return false;
                }
            } while (Eat(','));
            return Eat(close);
        }
        while (p < end && !std::strchr(",]} \t\r\n", *p)) {
            ++p;
        }
        return true;
    }
};

void LoadFile() {
    if (slots_loaded) {
        return;
    }
    slots_loaded = true;
    const auto path = FilePath();
    FILE* f = std::fopen(path.string().c_str(), "rb");
    if (!f) {
        return;
    }
    std::string text;
    char buf[4096];
    for (size_t n; (n = std::fread(buf, 1, sizeof(buf), f)) > 0;) {
        text.append(buf, n);
    }
    std::fclose(f);
    Parser ps{text.data(), text.data() + text.size()};
    bool ok = ps.Eat('{');
    while (ok && !ps.Eat('}')) {
        std::string key;
        ok = ps.String(key) && ps.Eat(':');
        if (!ok) {
            break;
        }
        if (key != "levels") {
            ok = ps.Value();
        } else if ((ok = ps.Eat('{'))) {
            while (ok && !ps.Eat('}')) {
                std::string level;
                ok = ps.String(level) && ps.Eat(':') && ps.Eat('{');
                while (ok && !ps.Eat('}')) {
                    std::string name;
                    Pos v;
                    ok = ps.String(name) && ps.Eat(':') && ps.Eat('[') && ps.Number(v.x) && ps.Eat(',') && ps.Number(v.y) &&
                         ps.Eat(',') && ps.Number(v.z) && ps.Eat(']');
                    if (ok) {
                        slots[level][name] = v;
                    }
                    ps.Eat(',');
                }
                ps.Eat(',');
            }
        }
        ps.Eat(',');
    }
    std::printf("Teleport: %s %s (%zu levels)\n", ok ? "loaded" : "could not fully read", path.string().c_str(), slots.size());
}

std::string Escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
        }
        out += (unsigned char)c < 0x20 ? ' ' : c;
    }
    return out;
}

void WriteFile() { // under mutex
    const auto path = FilePath();
    const auto tmp = path.string() + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) {
        std::printf("Teleport: cannot write %s\n", tmp.c_str());
        return;
    }
    std::fprintf(f, "{\n  \"version\": 1,\n  \"levels\": {");
    bool first_level = true;
    for (const auto& [level, list] : slots) {
        if (list.empty()) {
            continue;
        }
        std::fprintf(f, "%s\n    \"%s\": {", first_level ? "" : ",", Escape(level).c_str());
        first_level = false;
        bool first = true;
        for (const auto& [name, v] : list) {
            std::fprintf(f, "%s\n      \"%s\": [%.3f, %.3f, %.3f]", first ? "" : ",", Escape(name).c_str(), v.x, v.y, v.z);
            first = false;
        }
        std::fprintf(f, "\n    }");
    }
    std::fprintf(f, "\n  }\n}\n");
    std::fclose(f);
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        std::filesystem::rename(tmp, path, ec);
    }
}

void SetStatus(const std::string& text) { // under mutex
    info.status = text;
    std::printf("Teleport: %s\n", text.c_str());
}

void Queue(const Lbp3TeleportRequest& r) { // under mutex
    if (requests.size() < 8) {
        requests.push_back(r);
    }
}

// "x,y,z" or "x,y" (separators , ; space)
bool ParseXyz(const std::string& s, float& x, float& y, float& z, bool& has_z) {
    const int n = std::sscanf(s.c_str(), "%f%*[,; ]%f%*[,; ]%f", &x, &y, &z);
    if (n < 2) {
        return false;
    }
    has_z = n == 3;
    return std::isfinite(x) && std::isfinite(y) && (!has_z || std::isfinite(z));
}

void LoadLocked(const std::string& slot) {
    LoadFile();
    if (!info.valid) {
        SetStatus("slot " + slot + ": no Sackboy in a level right now");
        return;
    }
    const auto lv = slots.find(info.level);
    const auto it = lv == slots.end() ? LevelSlots::const_iterator{} : lv->second.find(slot);
    if (lv == slots.end() || it == lv->second.end()) {
        SetStatus("slot " + slot + " is empty in '" + info.level + "' (Shift + F2 to F5 saves one)");
        return;
    }
    Lbp3TeleportRequest r{};
    r.kind = 1;
    r.has_z = 1;
    r.x = it->second.x;
    r.y = it->second.y;
    r.z = it->second.z;
    std::snprintf(r.what, sizeof(r.what), "slot %s", slot.c_str());
    Queue(r);
}

void SaveLocked(const std::string& slot) {
    LoadFile();
    if (!info.valid) {
        SetStatus("save " + slot + ": no Sackboy in a level right now");
        return;
    }
    slots[info.level][slot] = Pos{info.x, info.y, info.z};
    WriteFile();
    char text[256];
    std::snprintf(text, sizeof(text), "saved slot %s in '%s': %.1f, %.1f, %.1f", slot.c_str(), info.level.c_str(), info.x, info.y,
                  info.z);
    SetStatus(text);
}

// lbp3: PT4-REPORT: a bug report's teleport.json ({"level": "<key>", "x": .., "y": .., "z": ..}): player 1 goes there
// once, when that exact level is loaded and he has been controllable for LBP3_TELEPORT_DELAY s. Under mutex.
bool env_exact = false;

bool JsonField(const std::string& text, const char* key, std::string& out) {
    const std::string quoted = std::string("\"") + key + "\"";
    auto at = text.find(quoted);
    if (at == std::string::npos || (at = text.find(':', at + quoted.size())) == std::string::npos) {
        return false;
    }
    Parser p{text.c_str() + at + 1, text.c_str() + text.size()};
    p.Skip();
    if (p.p < p.end && *p.p == '"') {
        return p.String(out);
    }
    float v = 0;
    if (!p.Number(v)) {
        return false;
    }
    char number[32];
    std::snprintf(number, sizeof(number), "%.3f", v);
    out = number;
    return true;
}

void ArmReportFile(const std::string& file) {
    std::ifstream in(std::filesystem::path(std::u8string(file.begin(), file.end())), std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), {});
    std::string level, x, y, z;
    if (!JsonField(text, "level", level) || !JsonField(text, "x", x) || !JsonField(text, "y", y) || !JsonField(text, "z", z)) {
        SetStatus("report teleport: no level and position in " + file);
        return;
    }
    env_target = x + "," + y + "," + z;
    env_level = Lower(level);
    env_exact = true;
    env_done = false;
    SetStatus("report teleport armed: " + env_target + " in '" + level + "' (once that level is loaded and Sackboy can move)");
}

} // namespace

Info GetInfo() {
    std::scoped_lock lock{mutex};
    return info;
}

std::vector<Slot> Slots() {
    std::scoped_lock lock{mutex};
    LoadFile();
    std::vector<Slot> out;
    const auto lv = slots.find(info.level);
    if (lv == slots.end()) {
        return out;
    }
    for (int k = 1; k <= KeySlots; ++k) {
        const auto it = lv->second.find(std::to_string(k));
        if (it != lv->second.end()) {
            out.push_back({it->first, it->second.x, it->second.y, it->second.z});
        }
    }
    for (const auto& [name, v] : lv->second) {
        if (!(name.size() == 1 && name[0] >= '1' && name[0] < '1' + KeySlots)) {
            out.push_back({name, v.x, v.y, v.z});
        }
    }
    return out;
}

void Load(const std::string& slot) {
    std::scoped_lock lock{mutex};
    LoadLocked(slot);
}

void Save(const std::string& slot) {
    std::scoped_lock lock{mutex};
    SaveLocked(slot);
}

void Clear(const std::string& slot) {
    std::scoped_lock lock{mutex};
    LoadFile();
    const auto lv = slots.find(info.level);
    if (lv != slots.end() && lv->second.erase(slot)) {
        WriteFile();
        SetStatus("cleared slot " + slot + " in '" + info.level + "'");
    }
}

void ToCamera() {
    std::scoped_lock lock{mutex};
    Lbp3TeleportRequest r{};
    r.kind = 2;
    std::snprintf(r.what, sizeof(r.what), "free camera");
    Queue(r);
}

void ToPosition(float x, float y, float z, bool has_z, const std::string& what) {
    std::scoped_lock lock{mutex};
    Lbp3TeleportRequest r{};
    r.kind = 1;
    r.has_z = has_z;
    r.x = x;
    r.y = y;
    r.z = z;
    std::snprintf(r.what, sizeof(r.what), "%s", what.c_str());
    Queue(r);
}

void LogNow() {
    std::scoped_lock lock{mutex};
    if (!info.valid) {
        std::printf("Teleport: pos (no Sackboy in a level) level '%s'\n", info.level.c_str());
        return;
    }
    std::printf("Teleport: pos %.2f,%.2f,%.2f level '%s' controllable %d (LBP3_TELEPORT=%.2f,%.2f,%.2f)\n", info.x, info.y, info.z,
                info.level.c_str(), info.controllable ? 1 : 0, info.x, info.y, info.z);
    std::fflush(stdout);
}

bool HandleEvent(SDL_Window*, const SDL_Event& event) {
    if (event.type != SDL_EVENT_KEY_DOWN || event.key.repeat || Lbp3Overlay::CapturesInput()) {
        return false;
    }
    {
        std::scoped_lock lock{mutex};
        if (!info.supported) {
            return false;
        }
    }
    const SDL_Keycode key = event.key.key;
    if (key == SDLK_T && Lbp3Freecam::Get().active) {
        ToCamera();
        return true;
    }
    if (key >= SDLK_F2 && key <= SDLK_F5) {
        const std::string slot = std::to_string(1 + (int)(key - SDLK_F2));
        if (event.key.mod & (SDL_KMOD_SHIFT | SDL_KMOD_CTRL)) {
            Save(slot);
        } else {
            Load(slot);
        }
        return true;
    }
    return false;
}

bool MenuCommand(const std::string& text) {
    const auto eq = text.find('=');
    const std::string key = text.substr(0, eq);
    const std::string value = eq == std::string::npos ? "" : text.substr(eq + 1);
    if (key == "teleport") {
        float x, y, z = 0;
        bool has_z = false;
        if (value == "camera") {
            ToCamera();
        } else if (ParseXyz(value, x, y, z, has_z)) {
            ToPosition(x, y, z, has_z, "position " + value);
        } else if (!value.empty()) {
            Load(value);
        } else {
            return false;
        }
    } else if (key == "teleport_save" && !value.empty()) {
        Save(value);
    } else if (key == "teleport_clear" && !value.empty()) {
        Clear(value);
    } else if (key == "teleport_log") {
        LogNow();
    } else if (key == "report_teleport" && !value.empty()) { // lbp3: PT4-REPORT: a bug report's teleport.json
        std::scoped_lock lock{mutex};
        ArmReportFile(value);
    } else {
        return false;
    }
    return true;
}

} // namespace Lbp3Teleport

using namespace Lbp3Teleport;

extern "C" void lbp3gpu_teleport_report(const Lbp3TeleportReport* r) {
    std::scoped_lock lock{mutex};
    info.supported = true;
    info.valid = r->valid != 0;
    info.controllable = r->controllable != 0;
    info.freecam = r->freecam != 0;
    if (r->valid) {
        info.x = r->x;
        info.y = r->y;
        info.z = r->z;
    }
    info.level = r->level;
    if (!env_read) {
        env_read = true;
        const char* t = std::getenv("LBP3_TELEPORT");
        const char* l = std::getenv("LBP3_TELEPORT_LEVEL");
        const char* d = std::getenv("LBP3_TELEPORT_DELAY");
        const char* lg = std::getenv("LBP3_TELEPORT_LOG");
        const char* le = std::getenv("LBP3_TELEPORT_LOG_EVERY");
        env_target = t ? t : "";
        env_level = l ? Lower(l) : "";
        if (d && *d) {
            env_delay = std::max(0.0, std::atof(d));
        }
        log_on = lg && *lg && std::strcmp(lg, "0") != 0;
        if (le && *le) {
            log_every = std::max(0.1, std::atof(le));
        }
        env_done = env_target.empty();
        if (!env_done) {
            std::printf("Teleport: LBP3_TELEPORT=%s%s%s, %.1f s after the player is first controllable\n", env_target.c_str(),
                        env_level.empty() ? "" : " in level ", env_level.c_str(), env_delay);
        }
        if (const char* report = std::getenv("LBP3_REPORT_TELEPORT"); report && *report) { // lbp3: PT4-REPORT
            ArmReportFile(report);
        }
    }
    const Uint64 now = SDL_GetTicks();
    // Controllable in the same level for env_delay seconds (the level's spawn animation is over).
    if (!info.valid || !info.controllable || info.level != controllable_level) {
        controllable_since = info.valid && info.controllable ? now : 0;
        controllable_level = info.level;
    }
    if (!env_done && controllable_since && now - controllable_since >= Uint64(env_delay * 1000.0)) {
        const std::string lv = Lower(info.level);
        if (env_level.empty() || lv == env_level || (!env_exact && lv.find(env_level) != std::string::npos)) {
            env_done = true;
            float x, y, z = 0;
            bool has_z = false;
            if (env_target == "camera") {
                SetStatus("LBP3_TELEPORT=camera is not supported (needs the free camera on)");
            } else if (ParseXyz(env_target, x, y, z, has_z)) {
                Lbp3TeleportRequest q{};
                q.kind = 1;
                q.has_z = has_z;
                q.x = x;
                q.y = y;
                q.z = z;
                std::snprintf(q.what, sizeof(q.what), "LBP3_TELEPORT %s", env_target.c_str());
                Queue(q);
            } else {
                LoadLocked(env_target);
            }
        }
    }
    if (log_on && now - last_log >= Uint64(log_every * 1000.0)) {
        last_log = now;
        if (info.valid) {
            std::printf("Teleport: pos %.2f,%.2f,%.2f level '%s' controllable %d\n", info.x, info.y, info.z, info.level.c_str(),
                        info.controllable ? 1 : 0);
        } else {
            std::printf("Teleport: pos none level '%s'\n", info.level.c_str());
        }
    }
}

extern "C" int lbp3gpu_teleport_take(Lbp3TeleportRequest* out) {
    std::scoped_lock lock{mutex};
    if (requests.empty()) {
        return 0;
    }
    *out = requests.front();
    requests.pop_front();
    return 1;
}

extern "C" void lbp3gpu_teleport_result(const char* text) {
    std::scoped_lock lock{mutex};
    SetStatus(text);
    std::fflush(stdout);
}
