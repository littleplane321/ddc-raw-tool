// test_ui_layout.cpp - Standalone behavioral unit tests for ddc::layout.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cassert>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include "ui_layout.h"

namespace {

namespace fs = std::filesystem;

bool AlmostEq(double a, double b, double eps = 1e-4) {
    return std::fabs(a - b) <= eps;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(),
                                     static_cast<int>(w.size()), nullptr, 0,
                                     nullptr, nullptr);
    assert(needed > 0);
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        &out[0], needed, nullptr, nullptr);
    return out;
}

std::string ReadAllBytes(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    assert(in.is_open());
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

void TestDefaultAndCustomRoundTrip() {
    const ddc::layout::Config def = ddc::layout::DefaultConfig();
    const std::string jsonDef = ddc::layout::SerializeLayoutJson(def);

    ddc::layout::Config parsed{};
    assert(ddc::layout::ParseLayoutJson(jsonDef, parsed));
    assert(parsed.windowW == def.windowW);
    assert(parsed.windowH == def.windowH);
    assert(AlmostEq(parsed.logHeightRatio, def.logHeightRatio));
    assert(AlmostEq(parsed.vcpLeftRatio, def.vcpLeftRatio));
    assert(parsed.customColWidths == false);
    assert(parsed.colCodeW == def.colCodeW);
    assert(parsed.colNameW == def.colNameW);
    assert(parsed.colTypeW == def.colTypeW);

    ddc::layout::Config custom{};
    custom.windowW = 1320;
    custom.windowH = 880;
    custom.logHeightRatio = 0.4125;
    custom.vcpLeftRatio = 0.5175;
    custom.customColWidths = true;
    custom.colCodeW = 84;
    custom.colNameW = 240;
    custom.colTypeW = 76;

    const std::string jsonCustom = ddc::layout::SerializeLayoutJson(custom);
    ddc::layout::Config parsedCustom{};
    assert(ddc::layout::ParseLayoutJson(jsonCustom, parsedCustom));
    assert(parsedCustom.windowW == 1320);
    assert(parsedCustom.windowH == 880);
    assert(AlmostEq(parsedCustom.logHeightRatio, 0.4125));
    assert(AlmostEq(parsedCustom.vcpLeftRatio, 0.5175));
    assert(parsedCustom.customColWidths == true);
    assert(parsedCustom.colCodeW == 84);
    assert(parsedCustom.colNameW == 240);
    assert(parsedCustom.colTypeW == 76);

    // UTF-8 BOM + unknown extra field should also parse cleanly.
    const std::string bomJson =
        "\xEF\xBB\xBF{\n"
        "  \"version\": 1,\n"
        "  \"futureField\": [1, 2, {\"k\": \"v\"}],\n"
        "  \"windowW\": 1100,\n"
        "  \"logHeightRatio\": 0.33\n"
        "}\n";
    ddc::layout::Config parsedBom{};
    assert(ddc::layout::ParseLayoutJson(bomJson, parsedBom));
    assert(parsedBom.windowW == 1100);
    assert(AlmostEq(parsedBom.logHeightRatio, 0.33));
    assert(parsedBom.windowH == def.windowH);
}

void TestClampingOutOfRange() {
    const std::string wildJson = R"({
      "version": 1,
      "windowW": 100,
      "windowH": 99999,
      "logHeightRatio": 0.99,
      "vcpLeftRatio": -1.0,
      "customColWidths": true,
      "colCodeW": 5,
      "colNameW": 5000,
      "colTypeW": -20
    })";

    ddc::layout::Config cfg{};
    assert(ddc::layout::ParseLayoutJson(wildJson, cfg));
    assert(cfg.windowW == 900);
    assert(cfg.windowH == 2160);
    assert(AlmostEq(cfg.logHeightRatio, 0.68));
    assert(AlmostEq(cfg.vcpLeftRatio, 0.22));
    assert(cfg.customColWidths == true);
    assert(cfg.colCodeW == 48);
    assert(cfg.colNameW == 1000);
    assert(cfg.colTypeW == 48);

    // Direct ClampConfig including NaN and upper bounds.
    ddc::layout::Config extreme{};
    extreme.windowW = 9999;
    extreme.windowH = 100;
    extreme.logHeightRatio = std::numeric_limits<double>::quiet_NaN();
    extreme.vcpLeftRatio = 99.0;
    extreme.colCodeW = 999;
    extreme.colNameW = 10;
    extreme.colTypeW = 999;
    ddc::layout::ClampConfig(extreme);
    assert(extreme.windowW == 3840);
    assert(extreme.windowH == 660);
    assert(AlmostEq(extreme.logHeightRatio, 0.28));
    assert(AlmostEq(extreme.vcpLeftRatio, 0.62));
    assert(extreme.colCodeW == 400);
    assert(extreme.colNameW == 48);
    assert(extreme.colTypeW == 400);
}

void TestMalformedAndWrongVersion(const fs::path& tempRoot) {
    ddc::layout::Config out{};
    assert(!ddc::layout::ParseLayoutJson("", out));
    assert(!ddc::layout::ParseLayoutJson("{ broken json", out));
    assert(!ddc::layout::ParseLayoutJson("[]", out));
    assert(!ddc::layout::ParseLayoutJson("{\"windowW\": 1000}", out));
    assert(!ddc::layout::ParseLayoutJson("{\"version\": 2, \"windowW\": 1000}", out));
    assert(!ddc::layout::ParseLayoutJson("{\"version\": 1, \"windowW\": \"bad\"}", out));
    assert(!ddc::layout::ParseLayoutJson("{\"version\": 1, \"customColWidths\": 1}", out));

    // Malformed file on disk must NOT be overwritten by LoadOrDefault.
    const fs::path badPath = tempRoot / L"malformed_layout.json";
    const std::string badBytes = "{ \"version\": 1, \"windowW\": BROKEN }\n";
    {
        std::ofstream f(badPath, std::ios::binary | std::ios::trunc);
        assert(f.is_open());
        f.write(badBytes.data(), static_cast<std::streamsize>(badBytes.size()));
    }

    const ddc::layout::Config loaded =
        ddc::layout::LoadOrDefault(WideToUtf8(badPath.wstring()));
    const ddc::layout::Config def = ddc::layout::DefaultConfig();
    assert(loaded.windowW == def.windowW);
    assert(loaded.windowH == def.windowH);
    assert(AlmostEq(loaded.logHeightRatio, def.logHeightRatio));
    assert(AlmostEq(loaded.vcpLeftRatio, def.vcpLeftRatio));
    assert(ReadAllBytes(badPath) == badBytes);
}

void TestSaveAtomicUnicodePath(const fs::path& tempRoot) {
    const fs::path unicodeDir = tempRoot / L"版面測試_繁體中文_資料夾";
    fs::create_directories(unicodeDir);
    const fs::path layoutPath = unicodeDir / L"ui_layout.json";
    const std::string utf8Path = WideToUtf8(layoutPath.wstring());

    // Missing file returns defaults cleanly.
    const ddc::layout::Config missingCfg = ddc::layout::LoadOrDefault(utf8Path);
    assert(missingCfg.windowW == ddc::layout::DefaultConfig().windowW);
    assert(!fs::exists(layoutPath));

    ddc::layout::Config c1{};
    c1.windowW = 1280;
    c1.windowH = 820;
    c1.logHeightRatio = 0.44;
    c1.vcpLeftRatio = 0.49;
    c1.customColWidths = true;
    c1.colCodeW = 72;
    c1.colNameW = 215;
    c1.colTypeW = 80;
    assert(ddc::layout::SaveAtomic(utf8Path, c1));

    const ddc::layout::Config r1 = ddc::layout::LoadOrDefault(utf8Path);
    assert(r1.windowW == 1280);
    assert(r1.windowH == 820);
    assert(AlmostEq(r1.logHeightRatio, 0.44));
    assert(AlmostEq(r1.vcpLeftRatio, 0.49));
    assert(r1.customColWidths == true);
    assert(r1.colCodeW == 72);
    assert(r1.colNameW == 215);
    assert(r1.colTypeW == 80);

    // Second atomic overwrite replaces cleanly with zero leftover .tmp files.
    ddc::layout::Config c2 = ddc::layout::DefaultConfig();
    c2.windowW = 1120;
    c2.logHeightRatio = 0.21;
    assert(ddc::layout::SaveAtomic(utf8Path, c2));

    const ddc::layout::Config r2 = ddc::layout::LoadOrDefault(utf8Path);
    assert(r2.windowW == 1120);
    assert(AlmostEq(r2.logHeightRatio, 0.21));
    assert(r2.customColWidths == false);

    size_t tmpCount = 0;
    for (const auto& entry : fs::directory_iterator(unicodeDir)) {
        if (entry.path().extension() == L".tmp") {
            ++tmpCount;
        }
    }
    assert(tmpCount == 0);
}

}  // namespace

int main() {
    wchar_t tempBuf[MAX_PATH]{};
    DWORD n = GetTempPathW(MAX_PATH, tempBuf);
    assert(n > 0 && n < MAX_PATH);
    const fs::path tempRoot =
        fs::path(tempBuf) /
        (L"ddc_ui_layout_unit_" + std::to_wstring(GetCurrentProcessId()));
    fs::create_directories(tempRoot);

    TestDefaultAndCustomRoundTrip();
    TestClampingOutOfRange();
    TestMalformedAndWrongVersion(tempRoot);
    TestSaveAtomicUnicodePath(tempRoot);

    std::error_code ec;
    fs::remove_all(tempRoot, ec);

    std::cout << "All ui_layout tests passed!\n";
    return 0;
}
