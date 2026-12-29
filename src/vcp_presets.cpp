#include "vcp_presets.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace vcp {
namespace {

constexpr int kSupportedSchemaVersion = 1;
constexpr int kMaxJsonDepth = 64;
constexpr size_t kMaxConfigFileBytes = 16 * 1024 * 1024;

std::string TrimAscii(const std::string& s) {
    size_t start = 0;
    while (start < s.size() &&
           (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start &&
           (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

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

std::string FormatWin32Error(DWORD code) {
    return "Windows 錯誤碼 " + std::to_string(static_cast<unsigned long>(code));
}

bool HexDigitValue(char c, uint32_t& out) {
    if (c >= '0' && c <= '9') {
        out = static_cast<uint32_t>(c - '0');
        return true;
    }
    if (c >= 'a' && c <= 'f') {
        out = static_cast<uint32_t>(c - 'a' + 10);
        return true;
    }
    if (c >= 'A' && c <= 'F') {
        out = static_cast<uint32_t>(c - 'A' + 10);
        return true;
    }
    return false;
}

bool ParseHexUint(const std::string& s, uint32_t maxVal, bool requirePrefix, uint32_t& out) {
    size_t i = 0;
    bool hasPrefix = (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'));
    if (requirePrefix && !hasPrefix) return false;
    if (hasPrefix) i = 2;
    if (i >= s.size()) return false;

    uint32_t val = 0;
    for (; i < s.size(); ++i) {
        uint32_t d = 0;
        if (!HexDigitValue(s[i], d)) return false;
        if (val > (maxVal - d) / 16u) return false;
        val = (val << 4) | d;
    }
    out = val;
    return true;
}

bool ParseDecimalUint(const std::string& s, uint32_t maxVal, uint32_t& out) {
    if (s.empty()) return false;
    uint32_t val = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        uint32_t d = static_cast<uint32_t>(c - '0');
        if (val > (maxVal - d) / 10u) return false;
        val = val * 10u + d;
    }
    out = val;
    return true;
}

void AppendUtf8Codepoint(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

std::string FormatHexByte(uint8_t value) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out(2, '0');
    out[0] = kHex[(value >> 4) & 0x0Fu];
    out[1] = kHex[value & 0x0Fu];
    return out;
}

void AppendJsonString(std::string& out, const std::string& s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20u) {
                    char buf[7];
                    std::snprintf(buf, sizeof(buf), "\\u%04X", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

struct JsonValue {
    enum class Kind { kNull, kBool, kNumber, kString, kArray, kObject };

    Kind kind = Kind::kNull;
    bool boolVal = false;
    int64_t intVal = 0;
    bool isInt = false;
    std::string strVal;
    std::vector<JsonValue> arrVal;
    std::vector<std::pair<std::string, JsonValue>> objVal;
    int line = 1;

    const JsonValue* Find(const char* key) const {
        if (kind != Kind::kObject) return nullptr;
        for (size_t i = objVal.size(); i > 0; --i) {
            if (objVal[i - 1].first == key) {
                return &objVal[i - 1].second;
            }
        }
        return nullptr;
    }
};

std::string LineError(int line, const std::string& msg) {
    return "第 " + std::to_string(line) + " 行: " + msg;
}

class JsonParser {
public:
    explicit JsonParser(const std::string& text) : text_(text) {
        // Strip leading UTF-8 BOM if a user saved the file in Notepad with BOM.
        if (text_.size() >= 3 &&
            static_cast<unsigned char>(text_[0]) == 0xEFu &&
            static_cast<unsigned char>(text_[1]) == 0xBBu &&
            static_cast<unsigned char>(text_[2]) == 0xBFu) {
            pos_ = 3;
        }
    }

    bool Parse(JsonValue& root, std::string& err) {
        SkipWs();
        if (pos_ >= text_.size()) {
            err = LineError(line_, "JSON 內容為空");
            return false;
        }
        if (!ParseValue(root, err)) return false;
        SkipWs();
        if (pos_ < text_.size()) {
            err = LineError(line_, "JSON 結尾包含多餘字元");
            return false;
        }
        return true;
    }

private:
    bool Eof() const { return pos_ >= text_.size(); }
    char Peek() const { return text_[pos_]; }

    char Advance() {
        char c = text_[pos_++];
        if (c == '\n') ++line_;
        return c;
    }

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

    bool ParseValue(JsonValue& out, std::string& err) {
        SkipWs();
        if (Eof()) {
            err = LineError(line_, "預期 JSON 數值但遇到檔案結尾");
            return false;
        }
        out = JsonValue{};
        out.line = line_;
        char c = Peek();
        if (c == '{') return ParseObject(out, err);
        if (c == '[') return ParseArray(out, err);
        if (c == '"') {
            out.kind = JsonValue::Kind::kString;
            return ParseString(out.strVal, err);
        }
        if (c == 't') return ParseLiteral("true", JsonValue::Kind::kBool, true, out, err);
        if (c == 'f') return ParseLiteral("false", JsonValue::Kind::kBool, false, out, err);
        if (c == 'n') return ParseLiteral("null", JsonValue::Kind::kNull, false, out, err);
        if (c == '-' || (c >= '0' && c <= '9')) return ParseNumber(out, err);

        err = LineError(line_, "無法辨識的 JSON 記號");
        return false;
    }

    bool ParseLiteral(const char* lit, JsonValue::Kind kind, bool bval,
                      JsonValue& out, std::string& err) {
        int startLine = line_;
        for (const char* p = lit; *p != '\0'; ++p) {
            if (Eof() || Peek() != *p) {
                err = LineError(startLine, std::string("無效的常數，預期 ") + lit);
                return false;
            }
            Advance();
        }
        out.kind = kind;
        out.boolVal = bval;
        out.line = startLine;
        return true;
    }

    bool ParseHex4(uint32_t& out, std::string& err) {
        if (pos_ + 4 > text_.size()) {
            err = LineError(line_, "\\u 跳脫序列不完整");
            return false;
        }
        uint32_t val = 0;
        for (int i = 0; i < 4; ++i) {
            uint32_t d = 0;
            if (!HexDigitValue(text_[pos_], d)) {
                err = LineError(line_, "\\u 跳脫序列包含非十六進位字元");
                return false;
            }
            Advance();
            val = (val << 4) | d;
        }
        out = val;
        return true;
    }

    bool ParseString(std::string& out, std::string& err) {
        int startLine = line_;
        if (Eof() || Peek() != '"') {
            err = LineError(line_, "預期字串開頭引號");
            return false;
        }
        Advance();  // consume '"'
        out.clear();

        while (!Eof()) {
            char c = Advance();
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20u) {
                err = LineError(line_, "字串內不可包含未跳脫的控制字元");
                return false;
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (Eof()) {
                err = LineError(startLine, "字串未結束");
                return false;
            }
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
                case 'u': {
                    uint32_t cp = 0;
                    if (!ParseHex4(cp, err)) return false;
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (pos_ + 2 > text_.size() || text_[pos_] != '\\' || text_[pos_ + 1] != 'u') {
                            err = LineError(line_, "缺少低位代理項 (low surrogate)");
                            return false;
                        }
                        Advance();  // '\'
                        Advance();  // 'u'
                        uint32_t low = 0;
                        if (!ParseHex4(low, err)) return false;
                        if (low < 0xDC00u || low > 0xDFFFu) {
                            err = LineError(line_, "無效的低位代理項範圍");
                            return false;
                        }
                        cp = 0x10000u + ((cp - 0xD800u) << 10) + (low - 0xDC00u);
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        err = LineError(line_, "孤立的低位代理項 (lone low surrogate)");
                        return false;
                    }
                    AppendUtf8Codepoint(out, cp);
                    break;
                }
                default:
                    err = LineError(line_, "無效的字串跳脫序列");
                    return false;
            }
        }

        err = LineError(startLine, "字串缺少結尾引號");
        return false;
    }

    bool ParseNumber(JsonValue& out, std::string& err) {
        int startLine = line_;
        size_t startPos = pos_;
        bool neg = false;
        if (!Eof() && Peek() == '-') {
            neg = true;
            Advance();
        }
        if (Eof() || Peek() < '0' || Peek() > '9') {
            err = LineError(startLine, "無效的數字格式");
            return false;
        }
        if (Peek() == '0') {
            Advance();
            if (!Eof() && Peek() >= '0' && Peek() <= '9') {
                err = LineError(startLine, "數字不可有前導零");
                return false;
            }
        } else {
            while (!Eof() && Peek() >= '0' && Peek() <= '9') {
                Advance();
            }
        }

        bool hasFracOrExp = false;
        if (!Eof() && Peek() == '.') {
            hasFracOrExp = true;
            Advance();
            if (Eof() || Peek() < '0' || Peek() > '9') {
                err = LineError(startLine, "小數點後缺少數字");
                return false;
            }
            while (!Eof() && Peek() >= '0' && Peek() <= '9') {
                Advance();
            }
        }
        if (!Eof() && (Peek() == 'e' || Peek() == 'E')) {
            hasFracOrExp = true;
            Advance();
            if (!Eof() && (Peek() == '+' || Peek() == '-')) {
                Advance();
            }
            if (Eof() || Peek() < '0' || Peek() > '9') {
                err = LineError(startLine, "指數部分缺少數字");
                return false;
            }
            while (!Eof() && Peek() >= '0' && Peek() <= '9') {
                Advance();
            }
        }

        out.kind = JsonValue::Kind::kNumber;
        out.line = startLine;
        if (hasFracOrExp) {
            out.isInt = false;
            out.intVal = 0;
            return true;
        }

        size_t digitStart = neg ? startPos + 1 : startPos;
        uint64_t limit = neg
            ? static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) + 1ull
            : static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
        uint64_t acc = 0;
        for (size_t i = digitStart; i < pos_; ++i) {
            uint64_t d = static_cast<uint64_t>(text_[i] - '0');
            if (acc > (limit - d) / 10ull) {
                err = LineError(startLine, "整數超出範圍");
                return false;
            }
            acc = acc * 10ull + d;
        }
        out.isInt = true;
        if (neg) {
            if (acc == static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) + 1ull) {
                out.intVal = std::numeric_limits<int64_t>::min();
            } else {
                out.intVal = -static_cast<int64_t>(acc);
            }
        } else {
            out.intVal = static_cast<int64_t>(acc);
        }
        return true;
    }

    bool ParseArray(JsonValue& out, std::string& err) {
        int startLine = line_;
        if (depth_ >= kMaxJsonDepth) {
            err = LineError(startLine, "JSON 巢狀層數過深");
            return false;
        }
        ++depth_;
        Advance();  // '['
        out.kind = JsonValue::Kind::kArray;
        out.line = startLine;

        SkipWs();
        if (!Eof() && Peek() == ']') {
            Advance();
            --depth_;
            return true;
        }

        for (;;) {
            JsonValue elem;
            if (!ParseValue(elem, err)) {
                --depth_;
                return false;
            }
            out.arrVal.push_back(std::move(elem));
            SkipWs();
            if (Eof()) {
                --depth_;
                err = LineError(startLine, "陣列缺少結尾 ']'");
                return false;
            }
            if (Peek() == ']') {
                Advance();
                --depth_;
                return true;
            }
            if (Peek() != ',') {
                --depth_;
                err = LineError(line_, "陣列元素之間缺少 ',' 或 ']'");
                return false;
            }
            Advance();
        }
    }

    bool ParseObject(JsonValue& out, std::string& err) {
        int startLine = line_;
        if (depth_ >= kMaxJsonDepth) {
            err = LineError(startLine, "JSON 巢狀層數過深");
            return false;
        }
        ++depth_;
        Advance();  // '{'
        out.kind = JsonValue::Kind::kObject;
        out.line = startLine;

        SkipWs();
        if (!Eof() && Peek() == '}') {
            Advance();
            --depth_;
            return true;
        }

        for (;;) {
            SkipWs();
            if (Eof() || Peek() != '"') {
                --depth_;
                err = LineError(line_, "物件鍵名必須為字串");
                return false;
            }
            std::string key;
            if (!ParseString(key, err)) {
                --depth_;
                return false;
            }
            SkipWs();
            if (Eof() || Peek() != ':') {
                --depth_;
                err = LineError(line_, "物件鍵名後缺少 ':'");
                return false;
            }
            Advance();
            JsonValue val;
            if (!ParseValue(val, err)) {
                --depth_;
                return false;
            }
            out.objVal.emplace_back(std::move(key), std::move(val));
            SkipWs();
            if (Eof()) {
                --depth_;
                err = LineError(startLine, "物件缺少結尾 '}'");
                return false;
            }
            if (Peek() == '}') {
                Advance();
                --depth_;
                return true;
            }
            if (Peek() != ',') {
                --depth_;
                err = LineError(line_, "物件成員之間缺少 ',' 或 '}'");
                return false;
            }
            Advance();
        }
    }

    const std::string& text_;
    size_t pos_ = 0;
    int line_ = 1;
    int depth_ = 0;
};

bool ParseUint16Json(const JsonValue& v, const char* fieldName, uint16_t& out, std::string& err) {
    if (v.kind == JsonValue::Kind::kNumber && v.isInt) {
        if (v.intVal < 0 || v.intVal > 65535) {
            err = LineError(v.line, std::string("欄位 \"") + fieldName + "\" 超出 0..65535 範圍");
            return false;
        }
        out = static_cast<uint16_t>(v.intVal);
        return true;
    }
    if (v.kind == JsonValue::Kind::kString) {
        uint32_t parsed = 0;
        if (!ParseHexUint(v.strVal, 0xFFFFu, true, parsed)) {
            err = LineError(v.line, std::string("欄位 \"") + fieldName + "\" 必須為 0..65535 整數或 0x 十六進位字串");
            return false;
        }
        out = static_cast<uint16_t>(parsed);
        return true;
    }
    err = LineError(v.line, std::string("欄位 \"") + fieldName + "\" 型別無效，必須為整數或 0x 十六進位字串");
    return false;
}

bool ParseVcpCodeString(const JsonValue& v, uint8_t& out, std::string& err) {
    if (v.kind != JsonValue::Kind::kString) {
        err = LineError(v.line, "欄位 \"code\" 必須為十六進位字串");
        return false;
    }
    uint32_t parsed = 0;
    if (!ParseHexUint(v.strVal, 0xFFu, false, parsed)) {
        err = LineError(v.line, "無效的 VCP 代碼 \"" + v.strVal + "\"（須為 00..FF 十六進位）");
        return false;
    }
    out = static_cast<uint8_t>(parsed);
    return true;
}

}  // namespace

std::vector<VcpPreset> DefaultPresets() {
    std::vector<VcpPreset> presets;
    presets.reserve(6);

    {
        VcpPreset p;
        p.code = 0x10;
        p.name = "亮度";
        p.type = PresetType::kRange;
        p.minVal = 0;
        p.maxVal = 100;
        presets.push_back(std::move(p));
    }
    {
        VcpPreset p;
        p.code = 0x12;
        p.name = "對比";
        p.type = PresetType::kRange;
        p.minVal = 0;
        p.maxVal = 100;
        presets.push_back(std::move(p));
    }
    {
        VcpPreset p;
        p.code = 0x62;
        p.name = "音量";
        p.type = PresetType::kRange;
        p.minVal = 0;
        p.maxVal = 100;
        presets.push_back(std::move(p));
    }
    {
        VcpPreset p;
        p.code = 0x60;
        p.name = "輸入源";
        p.type = PresetType::kEnum;
        p.options = {
            {"DisplayPort-1", 15},
            {"DisplayPort-2", 16},
            {"HDMI-1", 17},
            {"HDMI-2", 18},
        };
        presets.push_back(std::move(p));
    }
    {
        VcpPreset p;
        p.code = 0xD6;
        p.name = "電源模式";
        p.type = PresetType::kEnum;
        p.options = {
            {"開啟", 1},
            {"待機", 2},
            {"休眠", 3},
            {"關閉", 4},
        };
        presets.push_back(std::move(p));
    }
    {
        VcpPreset p;
        p.code = 0x14;
        p.name = "色溫預設";
        p.type = PresetType::kEnum;
        p.options = {
            {"sRGB", 1},
            {"5000K", 4},
            {"6500K", 5},
            {"7500K", 6},
            {"9300K", 8},
            {"使用者 1", 11},
        };
        presets.push_back(std::move(p));
    }

    return presets;
}

bool ValidatePreset(const VcpPreset& p, std::string& err) {
    if (TrimAscii(p.name).empty()) {
        err = "預設項目名稱不可為空";
        return false;
    }
    switch (p.type) {
        case PresetType::kRange:
            if (p.minVal > p.maxVal) {
                err = "數值範圍無效：min (" + std::to_string(p.minVal) +
                      ") 不可大於 max (" + std::to_string(p.maxVal) + ")";
                return false;
            }
            return true;
        case PresetType::kEnum:
            if (p.options.empty()) {
                err = "列舉型別的 options 不可為空";
                return false;
            }
            for (size_t i = 0; i < p.options.size(); ++i) {
                if (TrimAscii(p.options[i].label).empty()) {
                    err = "列舉選項第 " + std::to_string(i + 1) + " 項的 label 不可為空";
                    return false;
                }
            }
            return true;
        case PresetType::kMomentary:
            return true;
    }
    err = "未知的預設型別";
    return false;
}

bool ParsePresetsJson(const std::string& jsonText,
                      std::vector<VcpPreset>& out,
                      std::string& err) {
    JsonValue root;
    JsonParser parser(jsonText);
    if (!parser.Parse(root, err)) {
        return false;
    }
    if (root.kind != JsonValue::Kind::kObject) {
        err = LineError(root.line, "JSON 根節點必須為物件");
        return false;
    }

    const JsonValue* ver = root.Find("version");
    if (!ver) {
        err = LineError(root.line, "缺少必要欄位 \"version\"");
        return false;
    }
    if (ver->kind != JsonValue::Kind::kNumber || !ver->isInt || ver->intVal != kSupportedSchemaVersion) {
        err = LineError(ver->line, "不支援的設定檔版本（僅支援 version = 1）");
        return false;
    }

    const JsonValue* presetsVal = root.Find("presets");
    if (!presetsVal) {
        err = LineError(root.line, "缺少必要欄位 \"presets\"");
        return false;
    }
    if (presetsVal->kind != JsonValue::Kind::kArray) {
        err = LineError(presetsVal->line, "欄位 \"presets\" 必須為陣列");
        return false;
    }

    std::vector<VcpPreset> parsed;
    parsed.reserve(presetsVal->arrVal.size());

    for (const JsonValue& item : presetsVal->arrVal) {
        if (item.kind != JsonValue::Kind::kObject) {
            err = LineError(item.line, "presets 陣列項目必須為物件");
            return false;
        }

        VcpPreset p;

        const JsonValue* codeVal = item.Find("code");
        if (!codeVal) {
            err = LineError(item.line, "預設項目缺少 \"code\"");
            return false;
        }
        if (!ParseVcpCodeString(*codeVal, p.code, err)) {
            return false;
        }

        const JsonValue* nameVal = item.Find("name");
        if (!nameVal || nameVal->kind != JsonValue::Kind::kString) {
            err = LineError(nameVal ? nameVal->line : item.line, "預設項目缺少字串欄位 \"name\"");
            return false;
        }
        p.name = nameVal->strVal;

        const JsonValue* typeVal = item.Find("type");
        if (!typeVal || typeVal->kind != JsonValue::Kind::kString) {
            err = LineError(typeVal ? typeVal->line : item.line, "預設項目缺少字串欄位 \"type\"");
            return false;
        }

        if (typeVal->strVal == "range") {
            p.type = PresetType::kRange;
            p.minVal = 0;
            p.maxVal = 100;
            if (const JsonValue* minV = item.Find("min")) {
                if (!ParseUint16Json(*minV, "min", p.minVal, err)) return false;
            }
            if (const JsonValue* maxV = item.Find("max")) {
                if (!ParseUint16Json(*maxV, "max", p.maxVal, err)) return false;
            }
        } else if (typeVal->strVal == "enum") {
            p.type = PresetType::kEnum;
            const JsonValue* optsVal = item.Find("options");
            if (!optsVal || optsVal->kind != JsonValue::Kind::kArray) {
                err = LineError(optsVal ? optsVal->line : item.line, "enum 型別缺少 \"options\" 陣列");
                return false;
            }
            p.options.reserve(optsVal->arrVal.size());
            for (const JsonValue& optItem : optsVal->arrVal) {
                if (optItem.kind != JsonValue::Kind::kObject) {
                    err = LineError(optItem.line, "options 項目必須為物件");
                    return false;
                }
                const JsonValue* labelVal = optItem.Find("label");
                if (!labelVal || labelVal->kind != JsonValue::Kind::kString) {
                    err = LineError(labelVal ? labelVal->line : optItem.line, "選項缺少字串欄位 \"label\"");
                    return false;
                }
                const JsonValue* valVal = optItem.Find("value");
                if (!valVal) {
                    err = LineError(optItem.line, "選項缺少欄位 \"value\"");
                    return false;
                }
                EnumOption opt;
                opt.label = labelVal->strVal;
                if (!ParseUint16Json(*valVal, "value", opt.value, err)) return false;
                p.options.push_back(std::move(opt));
            }
        } else if (typeVal->strVal == "momentary") {
            p.type = PresetType::kMomentary;
            p.triggerValue = 1;
            if (const JsonValue* valV = item.Find("value")) {
                if (!ParseUint16Json(*valV, "value", p.triggerValue, err)) return false;
            }
        } else {
            err = LineError(typeVal->line, "不支援的型別 \"" + typeVal->strVal + "\"（僅支援 range / enum / momentary）");
            return false;
        }

        std::string valErr;
        if (!ValidatePreset(p, valErr)) {
            err = LineError(item.line, valErr);
            return false;
        }
        parsed.push_back(std::move(p));
    }

    out = std::move(parsed);
    return true;
}

std::string SerializePresetsJson(const std::vector<VcpPreset>& presets) {
    std::string out;
    out.reserve(512 + presets.size() * 128);
    out += "{\n";
    out += "  \"version\": 1,\n";
    if (presets.empty()) {
        out += "  \"presets\": []\n";
        out += "}\n";
        return out;
    }

    out += "  \"presets\": [\n";
    for (size_t i = 0; i < presets.size(); ++i) {
        const VcpPreset& p = presets[i];
        out += "    {\n";
        out += "      \"code\": ";
        AppendJsonString(out, FormatHexByte(p.code));
        out += ",\n";
        out += "      \"name\": ";
        AppendJsonString(out, p.name);
        out += ",\n";

        switch (p.type) {
            case PresetType::kRange:
                out += "      \"type\": \"range\",\n";
                out += "      \"min\": " + std::to_string(p.minVal) + ",\n";
                out += "      \"max\": " + std::to_string(p.maxVal) + "\n";
                break;
            case PresetType::kEnum:
                out += "      \"type\": \"enum\",\n";
                if (p.options.empty()) {
                    out += "      \"options\": []\n";
                } else {
                    out += "      \"options\": [\n";
                    for (size_t j = 0; j < p.options.size(); ++j) {
                        out += "        {\n";
                        out += "          \"label\": ";
                        AppendJsonString(out, p.options[j].label);
                        out += ",\n";
                        out += "          \"value\": " + std::to_string(p.options[j].value) + "\n";
                        out += (j + 1 < p.options.size()) ? "        },\n" : "        }\n";
                    }
                    out += "      ]\n";
                }
                break;
            case PresetType::kMomentary:
                out += "      \"type\": \"momentary\",\n";
                out += "      \"value\": " + std::to_string(p.triggerValue) + "\n";
                break;
        }
        out += (i + 1 < presets.size()) ? "    },\n" : "    }\n";
    }
    out += "  ]\n";
    out += "}\n";
    return out;
}

std::string GetDefaultPresetsPath() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        DWORD len = GetModuleFileNameW(nullptr, &buf[0], static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return "vcp_presets.json";
        }
        if (len < buf.size() - 1) {
            buf.resize(len);
            break;
        }
        buf.resize(buf.size() * 2);
    }

    size_t slash = buf.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return "vcp_presets.json";
    }
    std::wstring dir = buf.substr(0, slash);
    dir += L"\\vcp_presets.json";
    return WideToUtf8(dir);
}

bool SavePresetsAtomic(const std::string& utf8Path,
                       const std::vector<VcpPreset>& presets,
                       std::string& err) {
    for (size_t i = 0; i < presets.size(); ++i) {
        std::string valErr;
        if (!ValidatePreset(presets[i], valErr)) {
            err = "第 " + std::to_string(i + 1) + " 個預設項目無效：" + valErr;
            return false;
        }
    }

    if (utf8Path.empty()) {
        err = "檔案路徑不可為空";
        return false;
    }

    std::wstring dstPath;
    if (!Utf8ToWide(utf8Path, dstPath)) {
        err = "檔案路徑 UTF-8 編碼無效";
        return false;
    }

    std::wstring tmpPath = dstPath + L".tmp";
    std::string payload = SerializePresetsJson(presets);

    HANDLE hFile = CreateFileW(
        tmpPath.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        err = "無法建立暫存設定檔（" + FormatWin32Error(GetLastError()) + "）";
        return false;
    }

    size_t writtenTotal = 0;
    while (writtenTotal < payload.size()) {
        DWORD chunk = static_cast<DWORD>(
            (payload.size() - writtenTotal > 0x10000000u)
                ? 0x10000000u
                : (payload.size() - writtenTotal));
        DWORD written = 0;
        if (!WriteFile(hFile, payload.data() + writtenTotal, chunk, &written, nullptr) ||
            written == 0) {
            DWORD werr = GetLastError();
            CloseHandle(hFile);
            DeleteFileW(tmpPath.c_str());
            err = "寫入暫存設定檔失敗（" + FormatWin32Error(werr) + "）";
            return false;
        }
        writtenTotal += written;
    }

    if (!FlushFileBuffers(hFile)) {
        DWORD werr = GetLastError();
        CloseHandle(hFile);
        DeleteFileW(tmpPath.c_str());
        err = "同步寫入暫存設定檔失敗（" + FormatWin32Error(werr) + "）";
        return false;
    }
    CloseHandle(hFile);

    if (!MoveFileExW(tmpPath.c_str(), dstPath.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DWORD werr = GetLastError();
        DeleteFileW(tmpPath.c_str());
        err = "取代設定檔失敗（" + FormatWin32Error(werr) + "）";
        return false;
    }

    return true;
}

LoadResult LoadOrInitPresets(const std::string& utf8Path) {
    LoadResult res;
    std::wstring wPath;
    if (utf8Path.empty() || !Utf8ToWide(utf8Path, wPath)) {
        res.status = LoadStatus::kFallbackDefault;
        res.presets = DefaultPresets();
        res.message = "設定檔路徑無效，已改用內建預設值。";
        return res;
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
        DWORD openErr = GetLastError();
        res.presets = DefaultPresets();
        if (openErr == ERROR_FILE_NOT_FOUND) {
            std::string saveErr;
            if (SavePresetsAtomic(utf8Path, res.presets, saveErr)) {
                res.status = LoadStatus::kCreatedDefault;
                res.message = "找不到設定檔，已自動建立預設設定檔。";
            } else {
                res.status = LoadStatus::kFallbackDefault;
                res.message = "找不到設定檔且無法寫入（可能為唯讀目錄），已改用內建預設值：" + saveErr;
            }
            return res;
        }
        res.status = LoadStatus::kFallbackDefault;
        res.message = "無法讀取設定檔（" + FormatWin32Error(openErr) + "），已改用內建預設值。";
        return res;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart < 0 ||
        static_cast<uint64_t>(fileSize.QuadPart) > kMaxConfigFileBytes) {
        CloseHandle(hFile);
        res.status = LoadStatus::kFallbackDefault;
        res.presets = DefaultPresets();
        res.message = "設定檔大小異常或超過上限，已保留原檔並改用內建預設值。";
        return res;
    }

    std::string content(static_cast<size_t>(fileSize.QuadPart), '\0');
    size_t readTotal = 0;
    bool readOk = true;
    DWORD readErrCode = 0;
    while (readTotal < content.size()) {
        DWORD chunk = static_cast<DWORD>(content.size() - readTotal);
        DWORD got = 0;
        if (!ReadFile(hFile, &content[readTotal], chunk, &got, nullptr)) {
            readOk = false;
            readErrCode = GetLastError();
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
        res.status = LoadStatus::kFallbackDefault;
        res.presets = DefaultPresets();
        res.message = "讀取設定檔失敗（" + FormatWin32Error(readErrCode) + "），已保留原檔並改用內建預設值。";
        return res;
    }

    std::vector<VcpPreset> parsed;
    std::string parseErr;
    if (!ParsePresetsJson(content, parsed, parseErr)) {
        res.status = LoadStatus::kFallbackDefault;
        res.presets = DefaultPresets();
        res.message = "設定檔解析失敗，已保留原檔並改用內建預設值（" + parseErr + "）";
        return res;
    }

    res.status = LoadStatus::kLoaded;
    res.presets = std::move(parsed);
    return res;
}

bool ParseEnumOptionsLines(const std::string& text,
                           std::vector<EnumOption>& out,
                           std::string& err) {
    std::vector<EnumOption> parsed;
    size_t start = 0;
    int lineNo = 1;

    while (start <= text.size()) {
        size_t nl = text.find('\n', start);
        size_t end = (nl == std::string::npos) ? text.size() : nl;
        std::string rawLine = text.substr(start, end - start);
        if (!rawLine.empty() && rawLine.back() == '\r') {
            rawLine.pop_back();
        }

        std::string trimmed = TrimAscii(rawLine);
        if (!trimmed.empty()) {
            size_t eq = trimmed.find('=');
            if (eq == std::string::npos) {
                err = LineError(lineNo, "選項格式必須為「名稱=數值」");
                return false;
            }
            std::string label = TrimAscii(trimmed.substr(0, eq));
            std::string valStr = TrimAscii(trimmed.substr(eq + 1));
            if (label.empty()) {
                err = LineError(lineNo, "選項名稱不可為空");
                return false;
            }
            if (valStr.empty()) {
                err = LineError(lineNo, "選項數值不可為空");
                return false;
            }

            uint32_t num = 0;
            bool ok = false;
            if (valStr.size() >= 2 && valStr[0] == '0' && (valStr[1] == 'x' || valStr[1] == 'X')) {
                ok = ParseHexUint(valStr, 0xFFFFu, true, num);
            } else {
                ok = ParseDecimalUint(valStr, 0xFFFFu, num);
            }
            if (!ok) {
                err = LineError(lineNo, "選項數值無效或超出 0..65535 範圍：" + valStr);
                return false;
            }

            parsed.push_back(EnumOption{std::move(label), static_cast<uint16_t>(num)});
        }

        if (nl == std::string::npos) break;
        start = nl + 1;
        ++lineNo;
    }

    out = std::move(parsed);
    return true;
}

std::string FormatEnumOptionsLines(const std::vector<EnumOption>& options) {
    std::string out;
    for (size_t i = 0; i < options.size(); ++i) {
        if (i > 0) out += "\r\n";
        out += options[i].label;
        out.push_back('=');
        out += std::to_string(options[i].value);
    }
    return out;
}

}  // namespace vcp
