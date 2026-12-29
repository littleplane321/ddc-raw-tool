// ui_layout.cpp - Zero-dependency JSON persistence for GUI layout state.

#include "ui_layout.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace ddc {
namespace layout {
namespace {

constexpr int kSchemaVersion = 1;
constexpr int kMaxJsonDepth = 32;
constexpr size_t kMaxLayoutFileBytes = 1024 * 1024;

constexpr int kMinWindowW = 900;
constexpr int kMaxWindowW = 3840;
constexpr int kMinWindowH = 660;
constexpr int kMaxWindowH = 2160;
constexpr double kMinLogRatio = 0.14;
constexpr double kMaxLogRatio = 0.68;
constexpr double kMinVcpLeftRatio = 0.22;
constexpr double kMaxVcpLeftRatio = 0.62;
constexpr int kMinColW = 48;
constexpr int kMaxColCodeW = 400;
constexpr int kMaxColNameW = 1000;
constexpr int kMaxColTypeW = 400;

bool Utf8ToWide(const std::string& utf8, std::wstring& wide) {
    wide.clear();
    if (utf8.empty()) return true;
    int needed = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS,
        utf8.data(), static_cast<int>(utf8.size()),
        nullptr, 0);
    if (needed <= 0) return false;
    wide.resize(static_cast<size_t>(needed));
    int written = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS,
        utf8.data(), static_cast<int>(utf8.size()),
        &wide[0], needed);
    return written == needed;
}

std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    int needed = WideCharToMultiByte(
        CP_UTF8, 0,
        wide.data(), static_cast<int>(wide.size()),
        nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string utf8(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0,
        wide.data(), static_cast<int>(wide.size()),
        &utf8[0], needed, nullptr, nullptr);
    return utf8;
}

// Locale-independent 4-decimal formatting for ratios in [0, 1].
std::string FormatFixed4(double val) {
    long long scaled = static_cast<long long>(std::llround(val * 10000.0));
    bool neg = scaled < 0;
    if (neg) scaled = -scaled;
    long long whole = scaled / 10000;
    long long frac = scaled % 10000;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%s%lld.%04lld",
                  neg ? "-" : "", whole, frac);
    return buf;
}

struct JsonValue {
    enum class Kind { kNull, kBool, kNumber, kString, kArray, kObject };
    Kind kind = Kind::kNull;
    bool boolVal = false;
    bool isInt = false;
    int64_t intVal = 0;
    double numVal = 0.0;
};

class JsonParser {
public:
    explicit JsonParser(const std::string& text) : text_(text) {
        if (text_.size() >= 3 &&
            static_cast<unsigned char>(text_[0]) == 0xEFu &&
            static_cast<unsigned char>(text_[1]) == 0xBBu &&
            static_cast<unsigned char>(text_[2]) == 0xBFu) {
            pos_ = 3;
        }
    }

    bool ParseRootObject(std::vector<std::pair<std::string, JsonValue>>& members) {
        SkipWs();
        if (Eof() || Peek() != '{') return false;
        Advance();  // '{'
        ++depth_;

        SkipWs();
        if (!Eof() && Peek() == '}') {
            Advance();
            --depth_;
            SkipWs();
            return Eof();
        }

        for (;;) {
            SkipWs();
            if (Eof() || Peek() != '"') return false;
            std::string key;
            if (!ParseString(key)) return false;

            SkipWs();
            if (Eof() || Peek() != ':') return false;
            Advance();

            JsonValue val;
            if (!ParseValue(val)) return false;
            members.emplace_back(std::move(key), val);

            SkipWs();
            if (Eof()) return false;
            if (Peek() == '}') {
                Advance();
                --depth_;
                SkipWs();
                return Eof();
            }
            if (Peek() != ',') return false;
            Advance();
        }
    }

private:
    bool Eof() const { return pos_ >= text_.size(); }
    char Peek() const { return text_[pos_]; }
    char Advance() { return text_[pos_++]; }

    void SkipWs() {
        while (!Eof()) {
            char c = Peek();
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                Advance();
            } else {
                break;
            }
        }
    }

    static bool IsHexDigit(char c) {
        return (c >= '0' && c <= '9') ||
               (c >= 'a' && c <= 'f') ||
               (c >= 'A' && c <= 'F');
    }

    bool ParseString(std::string& out) {
        if (Eof() || Peek() != '"') return false;
        Advance();
        out.clear();
        while (!Eof()) {
            char c = Advance();
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20u) return false;
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (Eof()) return false;
            char esc = Advance();
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u':
                    for (int i = 0; i < 4; ++i) {
                        if (Eof() || !IsHexDigit(Peek())) return false;
                        Advance();
                    }
                    break;
                default:
                    return false;
            }
        }
        return false;
    }

    bool ParseLiteral(const char* lit) {
        for (const char* p = lit; *p != '\0'; ++p) {
            if (Eof() || Peek() != *p) return false;
            Advance();
        }
        return true;
    }

    bool ParseNumber(JsonValue& out) {
        bool neg = false;
        if (!Eof() && Peek() == '-') {
            neg = true;
            Advance();
        }
        if (Eof() || Peek() < '0' || Peek() > '9') return false;

        double intPart = 0.0;
        uint64_t intAcc = 0;
        bool intOverflow = false;
        const uint64_t intLimit = neg
            ? static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) + 1ull
            : static_cast<uint64_t>(std::numeric_limits<int64_t>::max());

        auto pushIntDigit = [&](char ch) {
            uint64_t d = static_cast<uint64_t>(ch - '0');
            intPart = intPart * 10.0 + static_cast<double>(d);
            if (!intOverflow) {
                if (intAcc > (intLimit - d) / 10ull) {
                    intOverflow = true;
                } else {
                    intAcc = intAcc * 10ull + d;
                }
            }
        };

        if (Peek() == '0') {
            pushIntDigit(Advance());
            if (!Eof() && Peek() >= '0' && Peek() <= '9') return false;
        } else {
            while (!Eof() && Peek() >= '0' && Peek() <= '9') {
                pushIntDigit(Advance());
            }
        }

        bool hasFracOrExp = false;
        double fracPart = 0.0;
        double fracScale = 0.1;
        if (!Eof() && Peek() == '.') {
            hasFracOrExp = true;
            Advance();
            if (Eof() || Peek() < '0' || Peek() > '9') return false;
            while (!Eof() && Peek() >= '0' && Peek() <= '9') {
                double d = static_cast<double>(Advance() - '0');
                fracPart += d * fracScale;
                fracScale *= 0.1;
            }
        }

        int expVal = 0;
        bool expNeg = false;
        if (!Eof() && (Peek() == 'e' || Peek() == 'E')) {
            hasFracOrExp = true;
            Advance();
            if (!Eof() && (Peek() == '+' || Peek() == '-')) {
                expNeg = (Advance() == '-');
            }
            if (Eof() || Peek() < '0' || Peek() > '9') return false;
            while (!Eof() && Peek() >= '0' && Peek() <= '9') {
                int d = Advance() - '0';
                if (expVal < 10000) {
                    expVal = expVal * 10 + d;
                }
            }
        }

        double val = intPart + fracPart;
        if (expVal != 0) {
            val *= std::pow(10.0, expNeg ? -expVal : expVal);
        }
        if (neg) val = -val;
        if (!std::isfinite(val)) return false;

        out.kind = JsonValue::Kind::kNumber;
        out.numVal = val;
        if (!hasFracOrExp && !intOverflow) {
            out.isInt = true;
            if (neg) {
                if (intAcc == static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) + 1ull) {
                    out.intVal = std::numeric_limits<int64_t>::min();
                } else {
                    out.intVal = -static_cast<int64_t>(intAcc);
                }
            } else {
                out.intVal = static_cast<int64_t>(intAcc);
            }
        } else {
            out.isInt = false;
            out.intVal = 0;
        }
        return true;
    }

    bool SkipArray() {
        if (depth_ >= kMaxJsonDepth) return false;
        ++depth_;
        Advance();  // '['
        SkipWs();
        if (!Eof() && Peek() == ']') {
            Advance();
            --depth_;
            return true;
        }
        for (;;) {
            JsonValue ignored;
            if (!ParseValue(ignored)) return false;
            SkipWs();
            if (Eof()) return false;
            if (Peek() == ']') {
                Advance();
                --depth_;
                return true;
            }
            if (Peek() != ',') return false;
            Advance();
        }
    }

    bool SkipObject() {
        if (depth_ >= kMaxJsonDepth) return false;
        ++depth_;
        Advance();  // '{'
        SkipWs();
        if (!Eof() && Peek() == '}') {
            Advance();
            --depth_;
            return true;
        }
        for (;;) {
            SkipWs();
            std::string key;
            if (!ParseString(key)) return false;
            SkipWs();
            if (Eof() || Peek() != ':') return false;
            Advance();
            JsonValue ignored;
            if (!ParseValue(ignored)) return false;
            SkipWs();
            if (Eof()) return false;
            if (Peek() == '}') {
                Advance();
                --depth_;
                return true;
            }
            if (Peek() != ',') return false;
            Advance();
        }
    }

    bool ParseValue(JsonValue& out) {
        SkipWs();
        if (Eof()) return false;
        out = JsonValue{};
        char c = Peek();
        if (c == '{') {
            out.kind = JsonValue::Kind::kObject;
            return SkipObject();
        }
        if (c == '[') {
            out.kind = JsonValue::Kind::kArray;
            return SkipArray();
        }
        if (c == '"') {
            std::string ignored;
            out.kind = JsonValue::Kind::kString;
            return ParseString(ignored);
        }
        if (c == 't') {
            if (!ParseLiteral("true")) return false;
            out.kind = JsonValue::Kind::kBool;
            out.boolVal = true;
            return true;
        }
        if (c == 'f') {
            if (!ParseLiteral("false")) return false;
            out.kind = JsonValue::Kind::kBool;
            out.boolVal = false;
            return true;
        }
        if (c == 'n') {
            if (!ParseLiteral("null")) return false;
            out.kind = JsonValue::Kind::kNull;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return ParseNumber(out);
        }
        return false;
    }

    const std::string& text_;
    size_t pos_ = 0;
    int depth_ = 0;
};

int SafeDoubleToInt(double v, int fallback) {
    if (!std::isfinite(v)) return fallback;
    if (v > static_cast<double>(std::numeric_limits<int>::max())) {
        return std::numeric_limits<int>::max();
    }
    if (v < static_cast<double>(std::numeric_limits<int>::min())) {
        return std::numeric_limits<int>::min();
    }
    return static_cast<int>(std::llround(v));
}

}  // namespace

Config DefaultConfig() {
    return Config{};
}

void ClampConfig(Config& cfg) {
    const Config def = DefaultConfig();

    cfg.windowW = std::clamp(cfg.windowW, kMinWindowW, kMaxWindowW);
    cfg.windowH = std::clamp(cfg.windowH, kMinWindowH, kMaxWindowH);

    if (!std::isfinite(cfg.logHeightRatio)) {
        cfg.logHeightRatio = def.logHeightRatio;
    } else {
        cfg.logHeightRatio =
            std::clamp(cfg.logHeightRatio, kMinLogRatio, kMaxLogRatio);
    }

    if (!std::isfinite(cfg.vcpLeftRatio)) {
        cfg.vcpLeftRatio = def.vcpLeftRatio;
    } else {
        cfg.vcpLeftRatio =
            std::clamp(cfg.vcpLeftRatio, kMinVcpLeftRatio, kMaxVcpLeftRatio);
    }

    cfg.colCodeW = std::clamp(cfg.colCodeW, kMinColW, kMaxColCodeW);
    cfg.colNameW = std::clamp(cfg.colNameW, kMinColW, kMaxColNameW);
    cfg.colTypeW = std::clamp(cfg.colTypeW, kMinColW, kMaxColTypeW);
}

std::string GetDefaultLayoutPath() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        DWORD len = GetModuleFileNameW(nullptr, &buf[0],
                                       static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return "ui_layout.json";
        }
        if (len < buf.size() - 1) {
            buf.resize(len);
            break;
        }
        buf.resize(buf.size() * 2);
    }

    size_t slash = buf.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return "ui_layout.json";
    }
    std::wstring dir = buf.substr(0, slash);
    dir += L"\\ui_layout.json";
    return WideToUtf8(dir);
}

bool ParseLayoutJson(const std::string& jsonText, Config& out) {
    std::vector<std::pair<std::string, JsonValue>> members;
    JsonParser parser(jsonText);
    if (!parser.ParseRootObject(members)) {
        return false;
    }

    bool hasVersion = false;
    int64_t versionVal = 0;
    Config cfg = DefaultConfig();

    for (const auto& kv : members) {
        const std::string& key = kv.first;
        const JsonValue& val = kv.second;

        if (key == "version") {
            if (val.kind != JsonValue::Kind::kNumber || !val.isInt) {
                return false;
            }
            hasVersion = true;
            versionVal = val.intVal;
        } else if (key == "windowW") {
            if (val.kind != JsonValue::Kind::kNumber) return false;
            cfg.windowW = SafeDoubleToInt(val.numVal, cfg.windowW);
        } else if (key == "windowH") {
            if (val.kind != JsonValue::Kind::kNumber) return false;
            cfg.windowH = SafeDoubleToInt(val.numVal, cfg.windowH);
        } else if (key == "logHeightRatio") {
            if (val.kind != JsonValue::Kind::kNumber) return false;
            cfg.logHeightRatio = val.numVal;
        } else if (key == "vcpLeftRatio") {
            if (val.kind != JsonValue::Kind::kNumber) return false;
            cfg.vcpLeftRatio = val.numVal;
        } else if (key == "customColWidths") {
            if (val.kind != JsonValue::Kind::kBool) return false;
            cfg.customColWidths = val.boolVal;
        } else if (key == "colCodeW") {
            if (val.kind != JsonValue::Kind::kNumber) return false;
            cfg.colCodeW = SafeDoubleToInt(val.numVal, cfg.colCodeW);
        } else if (key == "colNameW") {
            if (val.kind != JsonValue::Kind::kNumber) return false;
            cfg.colNameW = SafeDoubleToInt(val.numVal, cfg.colNameW);
        } else if (key == "colTypeW") {
            if (val.kind != JsonValue::Kind::kNumber) return false;
            cfg.colTypeW = SafeDoubleToInt(val.numVal, cfg.colTypeW);
        }
    }

    if (!hasVersion || versionVal != kSchemaVersion) {
        return false;
    }

    ClampConfig(cfg);
    out = cfg;
    return true;
}

std::string SerializeLayoutJson(const Config& cfg) {
    Config c = cfg;
    ClampConfig(c);

    std::string out;
    out.reserve(256);
    out += "{\n";
    out += "  \"version\": 1,\n";
    out += "  \"windowW\": " + std::to_string(c.windowW) + ",\n";
    out += "  \"windowH\": " + std::to_string(c.windowH) + ",\n";
    out += "  \"logHeightRatio\": " + FormatFixed4(c.logHeightRatio) + ",\n";
    out += "  \"vcpLeftRatio\": " + FormatFixed4(c.vcpLeftRatio) + ",\n";
    out += "  \"customColWidths\": ";
    out += c.customColWidths ? "true,\n" : "false,\n";
    out += "  \"colCodeW\": " + std::to_string(c.colCodeW) + ",\n";
    out += "  \"colNameW\": " + std::to_string(c.colNameW) + ",\n";
    out += "  \"colTypeW\": " + std::to_string(c.colTypeW) + "\n";
    out += "}\n";
    return out;
}

Config LoadOrDefault(const std::string& utf8Path) {
    std::wstring wPath;
    if (utf8Path.empty() || !Utf8ToWide(utf8Path, wPath)) {
        return DefaultConfig();
    }

    HANDLE hFile = CreateFileW(
        wPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return DefaultConfig();
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart < 0 ||
        static_cast<uint64_t>(fileSize.QuadPart) > kMaxLayoutFileBytes) {
        CloseHandle(hFile);
        return DefaultConfig();
    }

    std::string content(static_cast<size_t>(fileSize.QuadPart), '\0');
    size_t readTotal = 0;
    bool readOk = true;
    while (readTotal < content.size()) {
        DWORD chunk = static_cast<DWORD>(content.size() - readTotal);
        DWORD got = 0;
        if (!ReadFile(hFile, &content[readTotal], chunk, &got, nullptr)) {
            readOk = false;
            break;
        }
        if (got == 0) {
            content.resize(readTotal);
            break;
        }
        readTotal += got;
    }
    CloseHandle(hFile);

    if (!readOk) {
        return DefaultConfig();
    }

    Config parsed;
    if (!ParseLayoutJson(content, parsed)) {
        return DefaultConfig();
    }
    return parsed;
}

bool SaveAtomic(const std::string& utf8Path, const Config& cfg) {
    if (utf8Path.empty()) return false;

    std::wstring dstPath;
    if (!Utf8ToWide(utf8Path, dstPath)) return false;

    std::wstring tmpPath = dstPath + L".tmp";
    std::string payload = SerializeLayoutJson(cfg);

    HANDLE hFile = CreateFileW(
        tmpPath.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    size_t writtenTotal = 0;
    while (writtenTotal < payload.size()) {
        DWORD chunk = static_cast<DWORD>(payload.size() - writtenTotal);
        DWORD written = 0;
        if (!WriteFile(hFile, payload.data() + writtenTotal, chunk, &written,
                       nullptr) ||
            written == 0) {
            CloseHandle(hFile);
            DeleteFileW(tmpPath.c_str());
            return false;
        }
        writtenTotal += written;
    }

    if (!FlushFileBuffers(hFile)) {
        CloseHandle(hFile);
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    CloseHandle(hFile);

    if (!MoveFileExW(tmpPath.c_str(), dstPath.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    return true;
}

}  // namespace layout
}  // namespace ddc
