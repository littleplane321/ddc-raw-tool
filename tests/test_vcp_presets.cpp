#include "vcp_presets.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_testsRun = 0;

void Fail(const char* expr, int line) {
    std::fprintf(stderr, "ASSERTION FAILED at line %d: %s\n", line, expr);
    std::exit(1);
}

#define CHECK(expr) do { if (!(expr)) Fail(#expr, __LINE__); } while (0)

bool EqualOptions(const std::vector<vcp::EnumOption>& a, const std::vector<vcp::EnumOption>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].label != b[i].label || a[i].value != b[i].value) return false;
    }
    return true;
}

bool EqualPreset(const vcp::VcpPreset& a, const vcp::VcpPreset& b) {
    if (a.code != b.code || a.name != b.name || a.type != b.type) return false;
    switch (a.type) {
        case vcp::PresetType::kRange:
            return a.minVal == b.minVal && a.maxVal == b.maxVal;
        case vcp::PresetType::kEnum:
            return EqualOptions(a.options, b.options);
        case vcp::PresetType::kMomentary:
            return a.triggerValue == b.triggerValue;
    }
    return false;
}

bool EqualPresets(const std::vector<vcp::VcpPreset>& a, const std::vector<vcp::VcpPreset>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (!EqualPreset(a[i], b[i])) return false;
    }
    return true;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    CHECK(len > 0);
    std::wstring w(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], len);
    return w;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    CHECK(len > 0);
    std::string s(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), &s[0], len, nullptr, nullptr);
    return s;
}

std::string ReadRawFileBytes(const std::string& utf8Path) {
    std::wstring w = Utf8ToWide(utf8Path);
    HANDLE h = CreateFileW(w.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    LARGE_INTEGER sz{};
    CHECK(GetFileSizeEx(h, &sz));
    std::string data(static_cast<size_t>(sz.QuadPart), '\0');
    DWORD got = 0;
    if (!data.empty()) {
        CHECK(ReadFile(h, &data[0], static_cast<DWORD>(data.size()), &got, nullptr));
        CHECK(got == data.size());
    }
    CloseHandle(h);
    return data;
}

void WriteRawFileBytes(const std::string& utf8Path, const std::string& data) {
    std::wstring w = Utf8ToWide(utf8Path);
    HANDLE h = CreateFileW(w.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    DWORD wrote = 0;
    if (!data.empty()) {
        CHECK(WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &wrote, nullptr));
        CHECK(wrote == data.size());
    }
    CloseHandle(h);
}

bool FileExists(const std::string& utf8Path) {
    DWORD attrs = GetFileAttributesW(Utf8ToWide(utf8Path).c_str());
    return attrs != INVALID_FILE_ATTRIBUTES;
}

void TestDefaultPresetsAndRoundTrip() {
    auto defaults = vcp::DefaultPresets();
    CHECK(defaults.size() == 6);
    CHECK(defaults[0].code == 0x10 && defaults[0].name == "亮度" && defaults[0].type == vcp::PresetType::kRange);
    CHECK(defaults[1].code == 0x12 && defaults[1].name == "對比" && defaults[1].type == vcp::PresetType::kRange);
    CHECK(defaults[2].code == 0x62 && defaults[2].name == "音量" && defaults[2].type == vcp::PresetType::kRange);
    CHECK(defaults[3].code == 0x60 && defaults[3].name == "輸入源" && defaults[3].type == vcp::PresetType::kEnum && defaults[3].options.size() == 4);
    CHECK(defaults[4].code == 0xD6 && defaults[4].name == "電源模式" && defaults[4].type == vcp::PresetType::kEnum && defaults[4].options.size() == 4);
    CHECK(defaults[5].code == 0x14 && defaults[5].name == "色溫預設" && defaults[5].type == vcp::PresetType::kEnum && defaults[5].options.size() == 6);

    for (const auto& p : defaults) {
        std::string err;
        CHECK(vcp::ValidatePreset(p, err));
    }

    std::string json = vcp::SerializePresetsJson(defaults);
    // Must not start with UTF-8 BOM.
    CHECK(json.size() >= 3);
    CHECK(!(static_cast<unsigned char>(json[0]) == 0xEFu &&
            static_cast<unsigned char>(json[1]) == 0xBBu &&
            static_cast<unsigned char>(json[2]) == 0xBFu));

    std::vector<vcp::VcpPreset> parsed;
    std::string err;
    CHECK(vcp::ParsePresetsJson(json, parsed, err));
    CHECK(EqualPresets(defaults, parsed));

    // Special characters: quotes, backslashes, tabs, newlines, Traditional Chinese.
    vcp::VcpPreset tricky;
    tricky.code = 0x04;
    tricky.name = "自訂 \"重設\" \\路徑\t換行\n測試";
    tricky.type = vcp::PresetType::kMomentary;
    tricky.triggerValue = 0x0001;

    std::vector<vcp::VcpPreset> custom = {tricky};
    std::string customJson = vcp::SerializePresetsJson(custom);
    CHECK(customJson.find("\"code\": \"04\"") != std::string::npos);

    std::vector<vcp::VcpPreset> customParsed;
    CHECK(vcp::ParsePresetsJson(customJson, customParsed, err));
    CHECK(EqualPresets(custom, customParsed));

    ++g_testsRun;
    std::printf("[PASS] TestDefaultPresetsAndRoundTrip\n");
}

void TestUnicodeEscapesAndSurrogatesAndBom() {
    // Leading UTF-8 BOM + \u4EAE\u5EA6 ("亮度") + surrogate pair \uD83D\uDDA5 (U+1F5A5, UTF-8 F0 9F 96 A5)
    std::string json = "\xEF\xBB\xBF"
        "{\n"
        "  \"version\": 1,\n"
        "  \"presets\": [\n"
        "    {\n"
        "      \"code\": \"10\",\n"
        "      \"name\": \"\\u4EAE\\u5EA6 \\uD83D\\uDDA5 \\/ \\b\\f\\r\\n\\t\",\n"
        "      \"type\": \"range\",\n"
        "      \"extra_bool\": true,\n"
        "      \"extra_null\": null,\n"
        "      \"extra_float\": -1.25e+2\n"
        "    }\n"
        "  ]\n"
        "}\n";

    std::vector<vcp::VcpPreset> parsed;
    std::string err;
    CHECK(vcp::ParsePresetsJson(json, parsed, err));
    CHECK(parsed.size() == 1);
    std::string expectedName = std::string("亮度 \xF0\x9F\x96\xA5 / \b\f\r\n\t");
    CHECK(parsed[0].name == expectedName);
    CHECK(parsed[0].minVal == 0 && parsed[0].maxVal == 100);

    ++g_testsRun;
    std::printf("[PASS] TestUnicodeEscapesAndSurrogatesAndBom\n");
}

void TestHexFormsAndDefaults() {
    const std::string json = R"({
      "version": 1,
      "presets": [
        {
          "code": "e0",
          "name": "自訂模式",
          "type": "enum",
          "options": [
            { "label": "選項A", "value": "0x0F" },
            { "label": "選項B", "value": "0XFFFF" }
          ]
        },
        {
          "code": "0xE0",
          "name": "瞬間指令",
          "type": "momentary"
        },
        {
          "code": "0x05",
          "name": "自訂觸發",
          "type": "momentary",
          "value": "0x000A"
        },
        {
          "code": "a",
          "name": "預設範圍",
          "type": "range"
        }
      ]
    })";

    std::vector<vcp::VcpPreset> parsed;
    std::string err;
    CHECK(vcp::ParsePresetsJson(json, parsed, err));
    CHECK(parsed.size() == 4);
    CHECK(parsed[0].code == 0xE0);
    CHECK(parsed[0].options[0].value == 15);
    CHECK(parsed[0].options[1].value == 65535);
    CHECK(parsed[1].code == 0xE0 && parsed[1].triggerValue == 1);
    CHECK(parsed[2].code == 0x05 && parsed[2].triggerValue == 10);
    CHECK(parsed[3].code == 0x0A && parsed[3].minVal == 0 && parsed[3].maxVal == 100);

    std::string serialized = vcp::SerializePresetsJson(parsed);
    CHECK(serialized.find("\"code\": \"E0\"") != std::string::npos);
    CHECK(serialized.find("\"code\": \"05\"") != std::string::npos);
    CHECK(serialized.find("\"code\": \"0A\"") != std::string::npos);

    ++g_testsRun;
    std::printf("[PASS] TestHexFormsAndDefaults\n");
}

void TestEmptyPresetsArray() {
    const std::string json = "{\n  \"version\": 1,\n  \"presets\": []\n}\n";
    std::vector<vcp::VcpPreset> parsed;
    std::string err;
    CHECK(vcp::ParsePresetsJson(json, parsed, err));
    CHECK(parsed.empty());

    std::string serialized = vcp::SerializePresetsJson(parsed);
    CHECK(vcp::ParsePresetsJson(serialized, parsed, err));
    CHECK(parsed.empty());

    ++g_testsRun;
    std::printf("[PASS] TestEmptyPresetsArray\n");
}

void TestRejectInvalidInputs() {
    std::vector<vcp::VcpPreset> out;
    std::string err;

    // Malformed JSON on line 4 -> error must contain "4"
    {
        const std::string badJson =
            "{\n"
            "  \"version\": 1,\n"
            "  \"presets\": [\n"
            "    { \"code\": \"10\", \"name\": \"亮度\",, }\n"
            "  ]\n"
            "}\n";
        CHECK(!vcp::ParsePresetsJson(badJson, out, err));
        CHECK(err.find("4") != std::string::npos);
    }

    // Trailing comma rejected with line number
    {
        const std::string trailingComma =
            "{\n"
            "  \"version\": 1,\n"
            "  \"presets\": [],\n"
            "}\n";
        CHECK(!vcp::ParsePresetsJson(trailingComma, out, err));
        CHECK(err.find("4") != std::string::npos);
    }

    // Lone surrogate rejected
    {
        const std::string badSurrogate = R"({"version":1,"presets":[{"code":"10","name":"\uD800","type":"momentary"}]})";
        CHECK(!vcp::ParsePresetsJson(badSurrogate, out, err));
    }

    // Bad VCP codes: "1FF", "ZZ", ""
    {
        const std::string c1 = R"({"version":1,"presets":[{"code":"1FF","name":"X","type":"range"}]})";
        CHECK(!vcp::ParsePresetsJson(c1, out, err));
        const std::string c2 = R"({"version":1,"presets":[{"code":"ZZ","name":"X","type":"range"}]})";
        CHECK(!vcp::ParsePresetsJson(c2, out, err));
        const std::string c3 = R"({"version":1,"presets":[{"code":"","name":"X","type":"range"}]})";
        CHECK(!vcp::ParsePresetsJson(c3, out, err));
    }

    // min > max
    {
        const std::string badRange = R"({"version":1,"presets":[{"code":"10","name":"亮度","type":"range","min":80,"max":20}]})";
        CHECK(!vcp::ParsePresetsJson(badRange, out, err));
    }

    // Out-of-range value (> 65535 or negative)
    {
        const std::string hi = R"({"version":1,"presets":[{"code":"10","name":"亮度","type":"range","min":0,"max":65536}]})";
        CHECK(!vcp::ParsePresetsJson(hi, out, err));
        const std::string neg = R"({"version":1,"presets":[{"code":"10","name":"亮度","type":"momentary","value":-1}]})";
        CHECK(!vcp::ParsePresetsJson(neg, out, err));
    }

    // Empty name
    {
        const std::string emptyName = R"({"version":1,"presets":[{"code":"10","name":"   ","type":"range"}]})";
        CHECK(!vcp::ParsePresetsJson(emptyName, out, err));
    }

    // Unknown type
    {
        const std::string badType = R"({"version":1,"presets":[{"code":"10","name":"亮度","type":"slider"}]})";
        CHECK(!vcp::ParsePresetsJson(badType, out, err));
    }

    // Empty enum options & empty label
    {
        const std::string emptyOpts = R"({"version":1,"presets":[{"code":"60","name":"輸入源","type":"enum","options":[]}]})";
        CHECK(!vcp::ParsePresetsJson(emptyOpts, out, err));
        const std::string emptyLbl = R"({"version":1,"presets":[{"code":"60","name":"輸入源","type":"enum","options":[{"label":"","value":1}]}]})";
        CHECK(!vcp::ParsePresetsJson(emptyLbl, out, err));
    }

    // Unsupported version & missing presets
    {
        const std::string v2 = R"({"version":2,"presets":[]})";
        CHECK(!vcp::ParsePresetsJson(v2, out, err));
        const std::string noVer = R"({"presets":[]})";
        CHECK(!vcp::ParsePresetsJson(noVer, out, err));
        const std::string noPresets = R"({"version":1})";
        CHECK(!vcp::ParsePresetsJson(noPresets, out, err));
    }

    // Direct ValidatePreset checks
    {
        vcp::VcpPreset p;
        p.code = 0x10;
        p.name = "";
        CHECK(!vcp::ValidatePreset(p, err));

        p.name = "亮度";
        p.type = vcp::PresetType::kRange;
        p.minVal = 50;
        p.maxVal = 10;
        CHECK(!vcp::ValidatePreset(p, err));

        p.type = vcp::PresetType::kEnum;
        p.options.clear();
        CHECK(!vcp::ValidatePreset(p, err));
    }

    ++g_testsRun;
    std::printf("[PASS] TestRejectInvalidInputs\n");
}

void TestLoadInitSaveAndPreserveMalformed() {
    // Build a unique test directory under %TEMP% with Traditional Chinese subdirectory name
    wchar_t tempBuf[MAX_PATH] = {};
    DWORD tlen = GetTempPathW(MAX_PATH, tempBuf);
    CHECK(tlen > 0 && tlen < MAX_PATH);

    std::wstring baseDir = std::wstring(tempBuf) + L"vcp_presets_test_run_" +
                           std::to_wstring(GetCurrentProcessId());
    std::wstring subDir = baseDir + L"\\測試設定";
    CreateDirectoryW(baseDir.c_str(), nullptr);
    CHECK(CreateDirectoryW(subDir.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS);

    std::string cfgPath = WideToUtf8(subDir + L"\\vcp_presets.json");
    std::string tmpPath = cfgPath + ".tmp";
    DeleteFileW(Utf8ToWide(cfgPath).c_str());
    DeleteFileW(Utf8ToWide(tmpPath).c_str());

    // 1. Missing file -> creates default file
    vcp::LoadResult r1 = vcp::LoadOrInitPresets(cfgPath);
    CHECK(r1.status == vcp::LoadStatus::kCreatedDefault);
    CHECK(EqualPresets(r1.presets, vcp::DefaultPresets()));
    CHECK(FileExists(cfgPath));
    CHECK(!FileExists(tmpPath));

    // 2. Existing valid file -> kLoaded
    vcp::LoadResult r2 = vcp::LoadOrInitPresets(cfgPath);
    CHECK(r2.status == vcp::LoadStatus::kLoaded);
    CHECK(EqualPresets(r2.presets, vcp::DefaultPresets()));

    // 3. Edit and save atomically -> kLoaded returns edited presets
    std::vector<vcp::VcpPreset> edited;
    {
        vcp::VcpPreset p;
        p.code = 0xE1;
        p.name = "自訂指令";
        p.type = vcp::PresetType::kMomentary;
        p.triggerValue = 42;
        edited.push_back(p);
    }
    std::string err;
    CHECK(vcp::SavePresetsAtomic(cfgPath, edited, err));
    CHECK(!FileExists(tmpPath));

    vcp::LoadResult r3 = vcp::LoadOrInitPresets(cfgPath);
    CHECK(r3.status == vcp::LoadStatus::kLoaded);
    CHECK(EqualPresets(r3.presets, edited));

    // 4. SavePresetsAtomic with invalid preset must fail and keep existing file intact
    std::string beforeBadSave = ReadRawFileBytes(cfgPath);
    std::vector<vcp::VcpPreset> badPresets = edited;
    badPresets[0].name = "";
    CHECK(!vcp::SavePresetsAtomic(cfgPath, badPresets, err));
    CHECK(ReadRawFileBytes(cfgPath) == beforeBadSave);

    // 5. Malformed file on disk -> kFallbackDefault AND file bytes untouched!
    const std::string brokenContent = "{\n  \"version\": 1,\n  \"presets\": [ BROKEN\n}\n";
    WriteRawFileBytes(cfgPath, brokenContent);
    vcp::LoadResult r4 = vcp::LoadOrInitPresets(cfgPath);
    CHECK(r4.status == vcp::LoadStatus::kFallbackDefault);
    CHECK(EqualPresets(r4.presets, vcp::DefaultPresets()));
    CHECK(r4.message.find("3") != std::string::npos);
    CHECK(ReadRawFileBytes(cfgPath) == brokenContent);

    // 6. Missing file when .tmp cannot be created -> kFallbackDefault with Traditional Chinese message
    std::wstring blockedDir = baseDir + L"\\blocked_save";
    CHECK(CreateDirectoryW(blockedDir.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS);
    std::wstring blockingTmpDir = blockedDir + L"\\vcp_presets.json.tmp";
    CHECK(CreateDirectoryW(blockingTmpDir.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS);
    std::string blockedCfgPath = WideToUtf8(blockedDir + L"\\vcp_presets.json");
    vcp::LoadResult r5 = vcp::LoadOrInitPresets(blockedCfgPath);
    CHECK(r5.status == vcp::LoadStatus::kFallbackDefault);
    CHECK(EqualPresets(r5.presets, vcp::DefaultPresets()));
    CHECK(!r5.message.empty());
    CHECK(!FileExists(blockedCfgPath));
    RemoveDirectoryW(blockingTmpDir.c_str());
    RemoveDirectoryW(blockedDir.c_str());

    // 7. Missing file in nonexistent parent directory -> kFallbackDefault without crashing
    std::string badPath = WideToUtf8(baseDir + L"\\nonexistent_dir\\vcp_presets.json");
    vcp::LoadResult r6 = vcp::LoadOrInitPresets(badPath);
    CHECK(r6.status == vcp::LoadStatus::kFallbackDefault);
    CHECK(EqualPresets(r6.presets, vcp::DefaultPresets()));
    CHECK(!r6.message.empty());

    // 8. GetDefaultPresetsPath sanity
    std::string defPath = vcp::GetDefaultPresetsPath();
    const std::string suffix = "\\vcp_presets.json";
    CHECK(defPath.size() > suffix.size());
    CHECK(defPath.compare(defPath.size() - suffix.size(), suffix.size(), suffix) == 0);

    // Cleanup temp files/dirs created by this test
    DeleteFileW(Utf8ToWide(cfgPath).c_str());
    DeleteFileW(Utf8ToWide(tmpPath).c_str());
    RemoveDirectoryW(subDir.c_str());
    RemoveDirectoryW(baseDir.c_str());

    ++g_testsRun;
    std::printf("[PASS] TestLoadInitSaveAndPreserveMalformed\n");
}

void TestEnumOptionsLines() {
    auto defaults = vcp::DefaultPresets();
    const auto& inputOpts = defaults[3].options;  // 輸入源

    std::string formatted = vcp::FormatEnumOptionsLines(inputOpts);
    std::vector<vcp::EnumOption> parsed;
    std::string err;
    CHECK(vcp::ParseEnumOptionsLines(formatted, parsed, err));
    CHECK(EqualOptions(inputOpts, parsed));

    // Mixed blank lines, whitespace, LF/CRLF, decimal and 0x hex
    const std::string mixed =
        "\n"
        "  DisplayPort-1 = 0x0F \r\n"
        "   \t  \n"
        "HDMI-1 = 17\n"
        "最大值 = 0XFFFF\r\n"
        "零 = 0";
    CHECK(vcp::ParseEnumOptionsLines(mixed, parsed, err));
    CHECK(parsed.size() == 4);
    CHECK(parsed[0].label == "DisplayPort-1" && parsed[0].value == 15);
    CHECK(parsed[1].label == "HDMI-1" && parsed[1].value == 17);
    CHECK(parsed[2].label == "最大值" && parsed[2].value == 65535);
    CHECK(parsed[3].label == "零" && parsed[3].value == 0);

    // Error cases with 1-based line numbers
    CHECK(!vcp::ParseEnumOptionsLines("HDMI=17\nMissingEquals", parsed, err));
    CHECK(err.find("2") != std::string::npos);

    CHECK(!vcp::ParseEnumOptionsLines(" = 17", parsed, err));
    CHECK(err.find("1") != std::string::npos);

    CHECK(!vcp::ParseEnumOptionsLines("HDMI = ", parsed, err));
    CHECK(!vcp::ParseEnumOptionsLines("HDMI = abc", parsed, err));
    CHECK(!vcp::ParseEnumOptionsLines("HDMI = -1", parsed, err));
    CHECK(!vcp::ParseEnumOptionsLines("HDMI = 65536", parsed, err));
    CHECK(!vcp::ParseEnumOptionsLines("HDMI = 0x10000", parsed, err));

    ++g_testsRun;
    std::printf("[PASS] TestEnumOptionsLines\n");
}

}  // namespace

int main() {
    TestDefaultPresetsAndRoundTrip();
    TestUnicodeEscapesAndSurrogatesAndBom();
    TestHexFormsAndDefaults();
    TestEmptyPresetsArray();
    TestRejectInvalidInputs();
    TestLoadInitSaveAndPreserveMalformed();
    TestEnumOptionsLines();

    std::printf("ALL %d TEST GROUPS PASSED.\n", g_testsRun);
    return 0;
}
