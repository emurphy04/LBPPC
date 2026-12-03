// lbppc (merge M-R8): the in-game bug report (gpu/shim/bbport_bug_report.cpp, after LittleBigPlanet 3 PC's F12
// report): one local zip in <data>/out/reports with report.txt, the settings with secret-looking keys left out and the
// input log; no picture unless chosen; launcher.json never read. Synthetic data only (no game, no pictures).
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include "bbport_bug_report.h"
#include "bbport_settings.h"
#include "lbp3_runtime.h"
#include "lbp3_teleport.h"
#include "miniz.h"

namespace fs = std::filesystem;

static const fs::path data = fs::absolute("bug-report-test-data");
static std::string user_dir = (data / "user").string();

static const char* UserDir() {
    return user_dir.c_str();
}
static int PadPlayer(int player, Lbp3PadPlayer* out) {
    if (out) {
        std::memset(out, 0, sizeof(*out));
        if (player == 0) {
            out->connected = 1;
            std::snprintf(out->name, sizeof(out->name), "Test controller");
        }
    }
    return 1;
}
static const Lbp3RuntimeServices services{nullptr, nullptr, PadPlayer, UserDir};
namespace Lbp3Runtime {
const Lbp3RuntimeServices* Services() {
    return &services;
}
} // namespace Lbp3Runtime
namespace Lbp3Teleport {
Info GetInfo() {
    Info info;
    info.supported = info.valid = info.controllable = true;
    info.level = "Pod";
    info.x = 1.5f;
    return info;
}
} // namespace Lbp3Teleport

static void SetEnv(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    if (*value) setenv(name, value, 1); else unsetenv(name);
#endif
}

static std::string Entry(mz_zip_archive& zip, const char* name) {
    size_t size = 0;
    void* p = mz_zip_reader_extract_file_to_heap(&zip, name, &size, 0);
    if (!p) {
        return {};
    }
    std::string text(static_cast<const char*>(p), size);
    mz_free(p);
    return text;
}

int main() {
    std::error_code ec;
    fs::remove_all(data, ec);
    fs::create_directories(data / "user", ec);
    const fs::path ini = data / "lbppc.ini";
    std::ofstream(ini) << "show_fps=1\nonline_password=hunter2\nrefresh_token = abc123\nkey_map=cross=k\n"
                          "trophy_key=00112233445566778899aabbccddeeff\nbug_report=1\n";
    std::ofstream(data / "launcher.json") << "{\"password\": \"hunter2\", \"lbppc_signin\": {\"refresh_token\": \"x\"}}";
    // The player's trophy key beside lbppc.ini (shadPS4's keys.json; a synthetic key): never in the report.
    std::ofstream(data / "keys.json") << "{\"TrophyKeySet\": {\"ReleaseTrophyKey\": \"FEDCBA98765432100123456789ABCDEF\"}}";
    SetEnv("BB_CONFIG", ini.string().c_str());
    BbSettings::Load();
    assert(BbSettings::Get().bug_report && !BbSettings::Get().report_picture);
    assert(BbBugReport::InputsWanted());

    // Scrubbing alone.
    const std::string scrubbed = BbBugReport::ScrubSettings("a=1\npassword=x\nmy_secret = y\nnpid=z\nkey_map=k\n");
    assert(scrubbed == "a=1\npassword=(left out)\nmy_secret=(left out)\nnpid=(left out)\nkey_map=k\n");

    for (int i = 0; i < 5; ++i) {
        Lbp3PadRecord r{};
        r.player = 1;
        r.connected = 1;
        r.buttons = 0x4000u + unsigned(i);
        std::snprintf(r.device, sizeof(r.device), "Test, controller");
        BbBugReport::NotePad(r);
    }
    assert(BbBugReport::TakePictureRequest().empty()); // nothing asked
    // merge M-R9: the overlay's perf line (their sampler), a synthetic one here.
    BbBugReport::SetPerfLine([] { return std::string("Test GPU 12%   CPU 3%   RAM 1.0 / 2.0 GB   VRAM n/a"); });
    assert(BbBugReport::Request("test"));
    for (int i = 0; i < 100 && BbBugReport::Busy(); ++i) {
        assert(BbBugReport::TakePictureRequest().empty()); // no picture: report_picture is off
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    assert(!BbBugReport::Busy());
    fs::path zip_path;
    for (const auto& e : fs::directory_iterator(data / "out" / "reports")) {
        zip_path = e.path();
    }
    assert(zip_path.extension() == ".zip" && zip_path.filename().string().rfind("LBPPC-ingame-", 0) == 0);
    std::ifstream in(zip_path, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), {});
    mz_zip_archive zip{};
    assert(mz_zip_reader_init_mem(&zip, bytes.data(), bytes.size(), 0));
    assert(mz_zip_reader_get_num_files(&zip) == 3); // report.txt, lbppc.ini, inputs.csv: no picture.png
    assert(mz_zip_reader_locate_file(&zip, "keys.json", nullptr, 0) < 0);
    const std::string report = Entry(zip, "report.txt"), settings = Entry(zip, "lbppc.ini"),
                      inputs = Entry(zip, "inputs.csv");
    assert(report.find("trigger: test") != std::string::npos && report.find("place: Pod") != std::string::npos);
    assert(report.find("player 1: Test controller") != std::string::npos);
    assert(report.find("picture: none") != std::string::npos);
    assert(report.find("perf now: Test GPU 12%   CPU 3%") != std::string::npos);
    assert(settings.find("show_fps=1") != std::string::npos && settings.find("key_map=cross=k") != std::string::npos);
    assert(settings.find("online_password=(left out)") != std::string::npos);
    assert(settings.find("refresh_token=(left out)") != std::string::npos);
    assert(settings.find("trophy_key=(left out)") != std::string::npos);
    assert(inputs.find(",0x4004,") != std::string::npos && inputs.find("Test  controller") != std::string::npos);
    mz_zip_reader_end(&zip);
    // Nothing from launcher.json or a secret value anywhere in the file (the zip's entries are compressed: checked
    // above on the extracted text; the raw bytes are checked too for stored entries).
    for (const std::string* text : {&report, &settings, &inputs, &bytes}) {
        assert(text->find("hunter2") == std::string::npos && text->find("abc123") == std::string::npos &&
               text->find("00112233445566778899aabbccddeeff") == std::string::npos &&
               text->find("FEDCBA98765432100123456789ABCDEF") == std::string::npos);
    }
    assert(BbBugReport::LastResult().find("nothing was sent") != std::string::npos);
    fs::remove_all(data, ec);
    std::printf("bug-report-test: pass\n");
    return 0;
}
