// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3 (merge M-R8): the in-game bug report (see bbport_bug_report.h). After LittleBigPlanet 3 PC's
// lbp3_bug_report.cpp (sethlikepie, Emre_exe): F12, the 30 s input log, the next game frame as a picture, a toast;
// LBPPC's rules: one local zip, no upload, no picture unless chosen, no launcher.json, no log.
#include "bbport_bug_report.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "bbport_settings.h"
#include "lbp3_runtime.h"
#include "lbp3_teleport.h"
#include "miniz.h"

namespace BbBugReport {

namespace {

using Clock = std::chrono::steady_clock;
constexpr double InputSeconds = 30.0, ToastSeconds = 6.0, PictureWaitSeconds = 3.0;

std::atomic<bool> busy{false};
std::mutex mutex; // everything below
std::string picture_request;  // the present thread takes it
int picture_state = 0;        // 0 none, 1 asked, 2 written, 3 failed
std::string last_result;
bool last_error = false;
Clock::time_point result_time{};
struct Read {
    double t;
    Lbp3PadRecord r;
};
std::deque<Read> reads;
const Clock::time_point start = Clock::now();
std::atomic<std::string (*)()> perf_line{nullptr}; // merge M-R9 (SetPerfLine)

double Now() {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

std::string Stamp(const char* format) {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char text[64];
    std::strftime(text, sizeof(text), format, &tm);
    return text;
}

// <data>/out/reports: the folder the launcher's "Make a report" writes to (<data> holds user/).
std::filesystem::path ReportsDir() {
    std::error_code ec;
    const char* user = Lbp3Runtime::UserDir();
    std::filesystem::path data = std::filesystem::current_path(ec);
    if (user && *user) {
        const auto absolute = std::filesystem::absolute(std::filesystem::path(user), ec);
        if (!ec && absolute.has_parent_path()) {
            data = absolute.parent_path();
        }
    }
    return data / "out" / "reports";
}

bool SecretKey(std::string key) {
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    static const char* const words[] = {"password", "passwd", "token", "secret", "npid", "online_id", "email",
                                        "account", "cookie", "session", "auth", "signin", "ticket"};
    for (const char* word : words) {
        if (key.find(word) != std::string::npos) {
            return true;
        }
    }
    return key == "key" || (key.size() > 4 && key.compare(key.size() - 4, 4, "_key") == 0);
}

std::string FileText(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return in ? std::string(std::istreambuf_iterator<char>(in), {}) : std::string{};
}

std::string ReportText(const std::string& trigger) {
    const auto& s = BbSettings::Get();
    std::ostringstream out;
    const char* version = std::getenv("LBPPC_VERSION");
    out << "LBPPC in-game bug report\n"
        << "time: " << Stamp("%Y-%m-%d %H:%M:%S") << "\n"
        << "trigger: " << trigger << "\n"
        << "version: " << (version && *version ? version : "(development build)") << "\n";
    const Lbp3Teleport::Info place = Lbp3Teleport::GetInfo();
    if (place.supported && place.valid) {
        char line[160];
        std::snprintf(line, sizeof(line), "place: %s, player 1 at %.2f %.2f %.2f%s\n", place.level.c_str(), place.x,
                      place.y, place.z, place.controllable ? "" : " (not playing: menu, Popit or loading)");
        out << line;
    } else {
        out << "place: unknown (the position hooks are not in this session)\n";
    }
    char stats[200];
    std::snprintf(stats, sizeof(stats),
                  "frame rate: game %.1f FPS, guest flip every %.1f ms, render latency %.1f ms, limit %d\n",
                  double(s.game_fps.load()), double(s.guest_flip_ms.load()), double(s.latency_ms.load()),
                  BbSettings::FrameRateLimit());
    out << stats;
    if (const auto line = perf_line.load()) { // merge M-R9: their perf_now (GPU, CPU, RAM, VRAM)
        out << "perf now: " << line() << "\n";
    }
    for (int p = 0; p < 4; ++p) {
        Lbp3PadPlayer player{};
        const int count = Lbp3Runtime::PadPlayer(p, &player);
        if (p >= count) {
            break;
        }
        out << "player " << p + 1 << ": " << (player.connected ? player.name : "no controller") << "\n";
    }
    return out.str();
}

std::string InputCsv() {
    std::ostringstream out;
    out << "t,player,connected,buttons,lx,ly,rx,ry,l2,r2,touches,menu,device\n";
    std::scoped_lock lock{mutex};
    const double first = reads.empty() ? 0.0 : reads.front().t;
    for (const Read& read : reads) {
        const Lbp3PadRecord& r = read.r;
        char line[256];
        std::snprintf(line, sizeof(line), "%.3f,%d,%d,0x%x,%d,%d,%d,%d,%d,%d,%d,%d,", read.t - first, r.player,
                      r.connected, r.buttons, r.lx, r.ly, r.rx, r.ry, r.l2, r.r2, r.touch_count, r.menu);
        out << line;
        for (const char* c = r.device; *c && c < r.device + sizeof(r.device); ++c) {
            out << (*c == ',' || *c == '\n' || *c == '\r' ? ' ' : *c);
        }
        out << "\n";
    }
    return out.str();
}

void Finish(std::string text, bool error) {
    std::printf("Bug report: %s\n", text.c_str());
    std::fflush(stdout);
    std::scoped_lock lock{mutex};
    last_result = std::move(text);
    last_error = error;
    result_time = Clock::now();
    busy = false;
}

void Make(std::string trigger) {
    std::error_code ec;
    const std::filesystem::path dir = ReportsDir();
    std::filesystem::create_directories(dir, ec);
    const std::string name = "LBPPC-ingame-" + Stamp("%Y%m%d-%H%M%S");
    const std::filesystem::path zip_path = dir / (name + ".zip");
    const std::filesystem::path picture_path = dir / (name + ".picture.png");

    bool picture = BbSettings::Get().report_picture;
    if (picture) { // the next game frame, written by the presenter's writer thread
        std::scoped_lock lock{mutex};
        const auto u8 = picture_path.u8string();
        picture_request.assign(u8.begin(), u8.end());
        picture_state = 1;
    }
    const std::string report = ReportText(trigger);
    const std::string settings = ScrubSettings(FileText(std::getenv("BB_CONFIG") && *std::getenv("BB_CONFIG")
                                                            ? std::filesystem::path(std::getenv("BB_CONFIG"))
                                                            : std::filesystem::path("lbppc.ini")));
    const std::string inputs = InputCsv();
    std::string png;
    if (picture) {
        const auto until = Clock::now() + std::chrono::duration<double>(PictureWaitSeconds);
        int state = 1;
        while (Clock::now() < until) {
            {
                std::scoped_lock lock{mutex};
                state = picture_state;
            }
            if (state == 2 || state == 3) { // written / failed (4: the writer has it)
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        {
            std::scoped_lock lock{mutex};
            picture_request.clear();
            picture_state = 0; // a late writer (state 4) finds 0 and leaves it
        }
        if (state == 2) {
            png = FileText(picture_path);
            std::filesystem::remove(picture_path, ec);
        } else if (state == 1) {
            std::filesystem::remove(picture_path, ec); // never asked for by a frame: nothing there
        }
        // state 4 (still being written after 3 s): the file stays out of the zip; the player sees it next to the zip.
    }

    mz_zip_archive zip{};
    if (!mz_zip_writer_init_heap(&zip, 0, 0)) {
        Finish("could not make the zip", true);
        return;
    }
    const auto add = [&](const char* entry, const std::string& data) {
        return mz_zip_writer_add_mem(&zip, entry, data.data(), data.size(), MZ_BEST_COMPRESSION) != 0;
    };
    bool ok = add("report.txt", report + (picture ? (png.empty() ? "picture: asked for, none written\n"
                                                                 : "picture: picture.png (the player chose it)\n")
                                                  : "picture: none (report_picture off)\n"));
    ok = ok && add("lbppc.ini", settings);
    ok = ok && add("inputs.csv", inputs);
    if (!png.empty()) {
        ok = ok && add("picture.png", png);
    }
    void* buffer = nullptr;
    size_t size = 0;
    ok = ok && mz_zip_writer_finalize_heap_archive(&zip, &buffer, &size);
    if (ok && buffer) {
        std::ofstream out(zip_path, std::ios::binary);
        ok = bool(out.write(static_cast<const char*>(buffer), std::streamsize(size)));
    }
    mz_zip_writer_end(&zip);
    if (buffer) {
        mz_free(buffer);
    }
    const auto shown = zip_path.u8string();
    Finish(ok ? "saved " + std::string(shown.begin(), shown.end()) + " (nothing was sent)" : "could not write the zip",
           !ok);
}

} // namespace

bool Request(const char* trigger) {
    bool expected = false;
    if (!busy.compare_exchange_strong(expected, true)) {
        return false;
    }
    {
        std::scoped_lock lock{mutex};
        last_result.clear();
        last_error = false;
    }
    std::printf("Bug report: making one (%s)\n", trigger ? trigger : "?");
    std::fflush(stdout);
    std::thread(Make, std::string(trigger ? trigger : "?")).detach();
    return true;
}

bool Busy() {
    return busy;
}

std::string TakePictureRequest() {
    if (!busy.load(std::memory_order_relaxed)) {
        return {};
    }
    std::scoped_lock lock{mutex};
    if (picture_state != 1 || picture_request.empty()) {
        return {};
    }
    picture_state = 4; // being written
    return picture_request;
}

void PictureWritten(bool ok) {
    std::scoped_lock lock{mutex};
    if (picture_state == 4) {
        picture_state = ok ? 2 : 3;
    }
}

bool InputsWanted() {
    return BbSettings::Get().bug_report.load(std::memory_order_relaxed);
}

void NotePad(const Lbp3PadRecord& record) {
    const double t = Now();
    std::scoped_lock lock{mutex};
    reads.push_back({t, record});
    while (!reads.empty() && t - reads.front().t > InputSeconds) {
        reads.pop_front();
    }
}

std::string Toast(float& alpha, bool& error) {
    if (busy) {
        alpha = 1.0f;
        error = false;
        return "Making a bug report...";
    }
    std::scoped_lock lock{mutex};
    if (last_result.empty()) {
        return {};
    }
    const double age = std::chrono::duration<double>(Clock::now() - result_time).count();
    if (age > ToastSeconds) {
        return {};
    }
    alpha = float(std::clamp((ToastSeconds - age) / 1.0, 0.0, 1.0));
    error = last_error;
    return "Bug report " + last_result;
}

bool ToastActive() {
    if (busy) {
        return true;
    }
    std::scoped_lock lock{mutex};
    return !last_result.empty() &&
           std::chrono::duration<double>(Clock::now() - result_time).count() <= ToastSeconds;
}

std::string LastResult() {
    std::scoped_lock lock{mutex};
    return last_result;
}

void SetPerfLine(std::string (*line)()) {
    perf_line = line;
}

std::string ScrubSettings(const std::string& ini) {
    std::string out;
    std::istringstream in(ini);
    std::string line;
    while (std::getline(in, line)) {
        const auto eq = line.find('=');
        if (eq != std::string::npos) {
            std::string key = line.substr(0, eq);
            key.erase(0, key.find_first_not_of(" \t"));
            key.erase(key.find_last_not_of(" \t\r") + 1);
            if (SecretKey(key)) {
                out += key + "=(left out)\n";
                continue;
            }
        }
        out += line;
        out += '\n';
    }
    return out;
}

} // namespace BbBugReport
