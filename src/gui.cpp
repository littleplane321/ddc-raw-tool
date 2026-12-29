// gui.cpp - Traditional Chinese Win32 GUI for ddc_tool.
//
// Threading model:
// - The UI thread owns all Win32 windows, fonts, GDI brushes, and preset state,
//   and never touches ddc::Engine or vendor GPU SDKs directly.
// - A single dedicated WorkerThread owns ddc::Engine and executes I2C/EDID
//   requests serially, posting owned WorkerReply* pointers back to the main
//   window via WM_APP_JOB_DONE.

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "gui.h"

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "ddc_engine.h"
#include "ddcci.h"
#include "gui_preset_dialog.h"
#include "ui_layout.h"
#include "vcp_presets.h"

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif

namespace ddc {
namespace gui {
namespace {

constexpr UINT kWmAppJobDone = WM_APP + 1;

constexpr wchar_t kMainWindowClass[] = L"DdcToolMainWindow";
constexpr wchar_t kTabPanelClass[] = L"DdcToolTabPanel";
constexpr wchar_t kMainWindowTitle[] = L"DDC/CI 控制工具 (ddc_tool)";

constexpr int kMinWindowW = 900;
constexpr int kMinWindowH = 660;

constexpr size_t kLogMaxChars = 262144;
constexpr size_t kLogTrimTarget = 200000;

constexpr int kTagNone = 0;
constexpr int kTagPresetGet = 1;
constexpr int kTagAdhocGet = 2;

enum class StatusTone {
    kReady,
    kBusy,
    kWarn,
    kError,
};

// Control IDs
enum ControlId : int {
    kIdBackendCombo = 1001,
    kIdRefreshBtn = 1002,
    kIdDisplayCombo = 1003,
    kIdStatusLabel = 1004,
    kIdTabVcpBtn = 1005,
    kIdTabRawBtn = 1009,
    kIdResetLayoutBtn = 1010,
    kIdLogEdit = 1006,
    kIdCopyLogBtn = 1007,
    kIdClearLogBtn = 1008,

    // Tab 0: Left preset list & CRUD
    kIdPresetList = 1101,
    kIdPresetAddBtn = 1102,
    kIdPresetEditBtn = 1103,
    kIdPresetDeleteBtn = 1104,
    kIdPresetReloadBtn = 1105,

    // Tab 0: Right selected preset action pane
    kIdPresetHeader = 1111,
    kIdPresetSubtitle = 1120,
    kIdPresetTrack = 1112,
    kIdPresetValEdit = 1113,
    kIdPresetEnumCombo = 1114,
    kIdPresetStatus = 1115,
    kIdPresetMomentaryLabel = 1116,
    kIdPresetMomentaryEdit = 1140,
    kIdPresetMomentaryPreview = 1141,
    kIdPresetMomentarySaveDefaultBtn = 1142,
    kIdSaveAfterSetChk = 1117,
    kIdPresetGetBtn = 1118,
    kIdPresetSetBtn = 1119,

    // Tab 0: Right ad-hoc VCP read/write
    kIdAdhocCodeEdit = 1121,
    kIdAdhocValEdit = 1122,
    kIdAdhocGetBtn = 1123,
    kIdAdhocSetBtn = 1124,

    // Tab 0: Right display info & EDID tools
    kIdCapsBtn = 1131,
    kIdEdidDecodeBtn = 1132,
    kIdEdidDumpBtn = 1133,

    // Tab 1: Raw DDC/CI
    kIdRawTemplateCombo = 1201,
    kIdRawPayloadEdit = 1202,
    kIdRawCountLabel = 1203,
    kIdRawPreviewEdit = 1204,
    kIdRawReadChk = 1205,
    kIdRawLenientChk = 1206,
    kIdRawVerboseChk = 1207,
    kIdRawI2cEdit = 1208,
    kIdRawDelayEdit = 1209,
    kIdRawSendBtn = 1210,
};

struct BackendChoice {
    const wchar_t* label;
    const char* filter;
};

constexpr BackendChoice kBackendChoices[] = {
    {L"自動 (auto)", "auto"},
    {L"NVAPI", "nvapi"},
    {L"IGCL", "igcl"},
    {L"ADL", "adl"},
    {L"Windows API", "winapi"},
};

struct RawTemplate {
    const wchar_t* label;
    const wchar_t* payload;
    bool readReply;
};

constexpr RawTemplate kRawTemplates[] = {
    {L"（選擇範本填入）", L"", true},
    {L"讀取亮度 VCP 0x10 (01 10)", L"01 10", true},
    {L"設定亮度 50 (03 10 00 32)", L"03 10 00 32", false},
    {L"讀取對比 VCP 0x12 (01 12)", L"01 12", true},
    {L"儲存目前設定 (0C)", L"0C", false},
    {L"讀取 Capabilities Offset 0 (F3 00 00)", L"F3 00 00", true},
};

// ---------------------------------------------------------------------------
// UTF-8 <-> UTF-16 helpers & parsing
// ---------------------------------------------------------------------------

std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int srcLen = static_cast<int>(utf8.size());
    int needed =
        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), srcLen, nullptr, 0);
    if (needed <= 0) return {};
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), srcLen, &wide[0], needed);
    return wide;
}

std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int srcLen = static_cast<int>(wide.size());
    int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), srcLen, nullptr,
                                     0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string utf8(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), srcLen, &utf8[0], needed,
                        nullptr, nullptr);
    return utf8;
}

std::wstring GetWindowTextStr(HWND hwnd) {
    if (!hwnd) return {};
    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return {};
    std::wstring text(static_cast<size_t>(len) + 1, L'\0');
    int copied = GetWindowTextW(hwnd, &text[0], len + 1);
    text.resize(static_cast<size_t>(std::max(0, copied)));
    return text;
}

std::string TrimAscii(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' ||
                                s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' ||
                           s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

bool HexDigit(char c, uint32_t& out) {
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

bool ParseHexByte(const std::string& raw, uint8_t& out) {
    std::string s = TrimAscii(raw);
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s = s.substr(2);
    }
    if (s.empty() || s.size() > 2) return false;
    uint32_t val = 0;
    for (char c : s) {
        uint32_t d = 0;
        if (!HexDigit(c, d)) return false;
        val = (val << 4) | d;
    }
    out = static_cast<uint8_t>(val);
    return true;
}

bool ParseUint16DecOrHex(const std::string& raw, uint16_t& out) {
    std::string s = TrimAscii(raw);
    if (s.empty()) return false;
    uint32_t val = 0;
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s = s.substr(2);
        if (s.empty()) return false;
        for (char c : s) {
            uint32_t d = 0;
            if (!HexDigit(c, d)) return false;
            if (val > (0xFFFFu - d) / 16u) return false;
            val = (val << 4) | d;
        }
    } else {
        for (char c : s) {
            if (c < '0' || c > '9') return false;
            uint32_t d = static_cast<uint32_t>(c - '0');
            if (val > (0xFFFFu - d) / 10u) return false;
            val = val * 10u + d;
        }
    }
    out = static_cast<uint16_t>(val);
    return true;
}

bool ParseDecimalUnsigned(const std::string& raw, unsigned maxVal,
                          unsigned& out) {
    std::string s = TrimAscii(raw);
    if (s.empty()) return false;
    unsigned val = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        unsigned d = static_cast<unsigned>(c - '0');
        if (val > (maxVal - d) / 10u) return false;
        val = val * 10u + d;
    }
    out = val;
    return true;
}

std::string FormatHex2(uint8_t value) {
    char buf[8];
    std::snprintf(buf, sizeof(buf), "0x%02X", static_cast<unsigned>(value));
    return buf;
}

std::string FormatHex4(uint16_t value) {
    char buf[12];
    std::snprintf(buf, sizeof(buf), "0x%04X", static_cast<unsigned>(value));
    return buf;
}

std::string FormatHexVal(uint16_t value) {
    char buf[12];
    if (value <= 0xFFu) {
        std::snprintf(buf, sizeof(buf), "0x%02X", static_cast<unsigned>(value));
    } else {
        std::snprintf(buf, sizeof(buf), "0x%04X", static_cast<unsigned>(value));
    }
    return buf;
}

const wchar_t* PresetTypeShortLabel(vcp::PresetType type) {
    switch (type) {
        case vcp::PresetType::kRange:
            return L"數值";
        case vcp::PresetType::kEnum:
            return L"選項";
        case vcp::PresetType::kMomentary:
            return L"觸發";
    }
    return L"?";
}

std::wstring NormalizeCrLf(const std::wstring& text) {
    std::wstring out;
    out.reserve(text.size() + 32);
    for (size_t i = 0; i < text.size(); ++i) {
        wchar_t c = text[i];
        if (c == L'\r') {
            if (i + 1 < text.size() && text[i + 1] == L'\n') {
                ++i;
            }
            out += L"\r\n";
        } else if (c == L'\n') {
            out += L"\r\n";
        } else {
            out += c;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Dynamic DPI & 4-font typography helpers
// ---------------------------------------------------------------------------

void EnableDpiAwareness() {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        using SetDpiCtxFn = BOOL(WINAPI*)(void*);
        auto setCtx = reinterpret_cast<SetDpiCtxFn>(
            GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (setCtx) {
            if (setCtx(reinterpret_cast<void*>(static_cast<intptr_t>(-4)))) {
                return;
            }
            if (setCtx(reinterpret_cast<void*>(static_cast<intptr_t>(-3)))) {
                return;
            }
        }
    }
    SetProcessDPIAware();
}

UINT QueryWindowDpi(HWND hwnd) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 && hwnd) {
        using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
        auto getDpi = reinterpret_cast<GetDpiForWindowFn>(
            GetProcAddress(user32, "GetDpiForWindow"));
        if (getDpi) {
            UINT dpi = getDpi(hwnd);
            if (dpi >= 72) return dpi;
        }
    }
    HDC hdc = GetDC(hwnd);
    UINT dpi = 96;
    if (hdc) {
        int logY = GetDeviceCaps(hdc, LOGPIXELSY);
        if (logY >= 72) dpi = static_cast<UINT>(logY);
        ReleaseDC(hwnd, hdc);
    }
    return dpi;
}

void CopyFontName(wchar_t (&dst)[LF_FACESIZE], const wchar_t* src) {
    size_t i = 0;
    for (; i + 1 < LF_FACESIZE && src[i] != L'\0'; ++i) {
        dst[i] = src[i];
    }
    dst[i] = L'\0';
}

LOGFONTW QueryBaseUiLogFont(UINT dpi) {
    NONCLIENTMETRICSW ncm{};
    ncm.cbSize = sizeof(ncm);

    bool ok = false;
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        using SpiForDpiFn = BOOL(WINAPI*)(UINT, UINT, PVOID, UINT, UINT);
        auto spiForDpi = reinterpret_cast<SpiForDpiFn>(
            GetProcAddress(user32, "SystemParametersInfoForDpi"));
        if (spiForDpi) {
            ok = spiForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi) !=
                 FALSE;
        }
    }
    if (!ok) {
        ok = SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm,
                                   0) != FALSE;
    }

    LOGFONTW lf{};
    if (ok && ncm.lfMessageFont.lfFaceName[0] != L'\0') {
        lf = ncm.lfMessageFont;
    } else {
        lf.lfCharSet = DEFAULT_CHARSET;
        CopyFontName(lf.lfFaceName, L"Microsoft JhengHei UI");
    }
    lf.lfQuality = CLEARTYPE_QUALITY;
    return lf;
}

HFONT CreateScaledUiFont(const LOGFONTW& base, UINT dpi, int ptTenth,
                         LONG weight) {
    LOGFONTW lf = base;
    lf.lfHeight = -MulDiv(ptTenth, static_cast<int>(dpi), 720);
    lf.lfWeight = weight;
    lf.lfQuality = CLEARTYPE_QUALITY;
    return CreateFontIndirectW(&lf);
}

HFONT CreateMonoFont(UINT dpi) {
    LOGFONTW lf{};
    lf.lfHeight = -MulDiv(10, static_cast<int>(dpi), 72);
    lf.lfWeight = FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfOutPrecision = OUT_DEFAULT_PRECIS;
    lf.lfClipPrecision = CLIP_DEFAULT_PRECIS;
    lf.lfQuality = CLEARTYPE_QUALITY;
    lf.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
    CopyFontName(lf.lfFaceName, L"Consolas");
    return CreateFontIndirectW(&lf);
}

void PaintSplitterGrip(HDC hdc, const RECT& rc, bool horizontal, bool hovered,
                       bool dragging, const ThemeColors& theme, UINT dpi) {
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    auto sc = [dpi](int px) { return MulDiv(px, static_cast<int>(dpi), 96); };
    const bool active = hovered || dragging;

    if (active) {
        RECT track = rc;
        if (horizontal) {
            InflateRect(&track, -sc(2), -sc(1));
        } else {
            InflateRect(&track, -sc(1), -sc(2));
        }
        if (track.right > track.left && track.bottom > track.top) {
            COLORREF trackBg = theme.highContrast ? GetSysColor(COLOR_HIGHLIGHT)
                                                  : RGB(219, 234, 254);
            HBRUSH trBr = CreateSolidBrush(trackBg);
            HPEN trPen = CreatePen(PS_SOLID, 1, trackBg);
            HGDIOBJ oldB = SelectObject(hdc, trBr);
            HGDIOBJ oldP = SelectObject(hdc, trPen);
            int rad = sc(4);
            RoundRect(hdc, track.left, track.top, track.right, track.bottom,
                      rad * 2, rad * 2);
            SelectObject(hdc, oldB);
            SelectObject(hdc, oldP);
            DeleteObject(trBr);
            DeleteObject(trPen);
        }
    }

    const int pillLen = sc(40);
    const int pillThick = std::max(3, sc(4));
    const int cx = (rc.left + rc.right) / 2;
    const int cy = (rc.top + rc.bottom) / 2;
    RECT pill{};
    if (horizontal) {
        pill = {cx - pillLen / 2, cy - pillThick / 2, cx + pillLen / 2,
                cy - pillThick / 2 + pillThick};
    } else {
        pill = {cx - pillThick / 2, cy - pillLen / 2,
                cx - pillThick / 2 + pillThick, cy + pillLen / 2};
    }

    COLORREF gripColor =
        active ? (theme.highContrast ? GetSysColor(COLOR_HIGHLIGHTTEXT)
                                     : RGB(37, 99, 235))
               : (theme.highContrast ? theme.cardBorder : RGB(203, 213, 225));
    HBRUSH gBr = CreateSolidBrush(gripColor);
    HPEN gPen = CreatePen(PS_SOLID, 1, gripColor);
    HGDIOBJ oldB = SelectObject(hdc, gBr);
    HGDIOBJ oldP = SelectObject(hdc, gPen);
    RoundRect(hdc, pill.left, pill.top, pill.right, pill.bottom, pillThick,
              pillThick);
    SelectObject(hdc, oldB);
    SelectObject(hdc, oldP);
    DeleteObject(gBr);
    DeleteObject(gPen);
}

// ---------------------------------------------------------------------------
// Immutable snapshot & typed Worker Thread messages
// ---------------------------------------------------------------------------

struct DisplayInfo {
    size_t index = 0;
    std::string backendName;
    std::string connector;
    std::string adapter;
    std::string pnpId;
    std::string model;
    std::string serial;
    bool supported = false;
    bool edidOk = false;
    std::string edidError;
    bool writeNeedsAdmin = false;
    bool isWindowsBackend = false;
    uint32_t displayId = 0;

    std::string ComboLabel() const {
        char idxBuf[32];
        std::snprintf(idxBuf, sizeof(idxBuf), "[%zu] ", index);
        std::string s = idxBuf + backendName + " " + connector + " " +
                        (pnpId.empty() ? "?" : pnpId);
        if (!model.empty()) {
            s += " (" + model + ")";
        }
        s += supported ? " [支援]" : " [不支援]";
        return s;
    }
};

enum class JobKind {
    kEnumerate,
    kGetVcp,
    kSetVcp,
    kGetCaps,
    kSendRaw,
    kDecodeEdid,
    kDumpEdid,
    kShutdown,
};

struct WorkerJob {
    JobKind kind = JobKind::kShutdown;
    std::string backendFilter;
    size_t displayIdx = 0;
    uint8_t vcpCode = 0;
    uint16_t vcpValue = 0;
    bool saveAfterSet = false;
    std::vector<uint8_t> rawPayload;
    bool readReply = false;
    std::string dumpPath;
    ddc::SessionOptions sessionOpts;
    int requestTag = 0;
};

struct WorkerReply {
    JobKind kind = JobKind::kShutdown;
    size_t displayIdx = 0;
    int requestTag = 0;
    uint8_t vcpCode = 0;
    uint16_t vcpValue = 0;

    ddc::InitReport initReport;
    std::vector<DisplayInfo> displays;
    ddc::VcpResult vcpResult;
    ddc::SetVcpResult setVcpResult;
    ddc::TextResult textResult;
    ddc::RawResult rawResult;
    ddc::DumpEdidResult dumpEdidResult;
};

class WorkerThread {
public:
    WorkerThread() = default;
    ~WorkerThread() { Stop(); }

    WorkerThread(const WorkerThread&) = delete;
    WorkerThread& operator=(const WorkerThread&) = delete;

    void Start(HWND notifyHwnd) {
        if (started_) return;
        notifyHwnd_ = notifyHwnd;
        started_ = true;
        thread_ = std::thread(&WorkerThread::RunLoop, this);
    }

    void Enqueue(WorkerJob job) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (stopping_) return;
            queue_.push_back(std::move(job));
        }
        cv_.notify_one();
    }

    void Stop() {
        if (!started_) return;
        {
            std::lock_guard<std::mutex> lock(mu_);
            stopping_ = true;
            queue_.clear();
            WorkerJob quit;
            quit.kind = JobKind::kShutdown;
            queue_.push_back(std::move(quit));
        }
        cv_.notify_one();
        if (thread_.joinable()) {
            thread_.join();
        }
        started_ = false;
        stopping_ = false;
    }

private:
    void RunLoop() {
        // Owned strictly by the worker thread so SDK handles stay single-threaded.
        ddc::Engine engine;

        for (;;) {
            WorkerJob job;
            {
                std::unique_lock<std::mutex> lock(mu_);
                cv_.wait(lock, [this]() { return !queue_.empty(); });
                job = std::move(queue_.front());
                queue_.pop_front();
            }

            if (job.kind == JobKind::kShutdown) {
                break;
            }

            auto reply = std::make_unique<WorkerReply>();
            reply->kind = job.kind;
            reply->displayIdx = job.displayIdx;
            reply->requestTag = job.requestTag;
            reply->vcpCode = job.vcpCode;
            reply->vcpValue = job.vcpValue;

            switch (job.kind) {
                case JobKind::kEnumerate: {
                    reply->initReport =
                        engine.InitAndEnumerate(job.backendFilter);
                    const auto& entries = engine.Displays();
                    reply->displays.reserve(entries.size());
                    for (size_t i = 0; i < entries.size(); ++i) {
                        const ddc::DisplayEntry& e = entries[i];
                        DisplayInfo info;
                        info.index = i;
                        info.backendName = e.display.backendName;
                        info.connector = e.display.connector;
                        info.adapter = e.display.adapter;
                        info.pnpId = e.display.pnpId;
                        info.model = e.display.model;
                        info.serial = e.display.serial;
                        info.supported = e.supported;
                        info.edidOk = e.display.edidOk;
                        info.edidError = e.display.edidError;
                        info.writeNeedsAdmin =
                            e.backend ? e.backend->WriteNeedsAdmin() : false;
                        info.isWindowsBackend =
                            (e.display.vendor == ddc::Vendor::kWindows);
                        info.displayId = e.display.displayId;
                        reply->displays.push_back(std::move(info));
                    }
                    break;
                }
                case JobKind::kGetVcp:
                    reply->vcpResult = engine.GetVcp(job.displayIdx, job.vcpCode,
                                                     job.sessionOpts);
                    break;
                case JobKind::kSetVcp:
                    reply->setVcpResult =
                        engine.SetVcp(job.displayIdx, job.vcpCode, job.vcpValue,
                                      job.saveAfterSet, job.sessionOpts);
                    break;
                case JobKind::kGetCaps:
                    reply->textResult =
                        engine.GetCapabilities(job.displayIdx, job.sessionOpts);
                    break;
                case JobKind::kSendRaw:
                    reply->rawResult =
                        engine.SendRaw(job.displayIdx, job.rawPayload,
                                       job.readReply, job.sessionOpts);
                    break;
                case JobKind::kDecodeEdid:
                    reply->textResult = engine.DecodeEdid(job.displayIdx);
                    break;
                case JobKind::kDumpEdid:
                    reply->dumpEdidResult =
                        engine.DumpEdid(job.displayIdx, job.dumpPath);
                    break;
                case JobKind::kShutdown:
                    break;
            }

            // Asynchronous post avoids deadlocking with WM_CLOSE -> Stop().
            WorkerReply* rawReply = reply.release();
            if (!PostMessageW(notifyHwnd_, kWmAppJobDone, 0,
                              reinterpret_cast<LPARAM>(rawReply))) {
                delete rawReply;
            }
        }
    }

    HWND notifyHwnd_ = nullptr;
    std::thread thread_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<WorkerJob> queue_;
    bool started_ = false;
    bool stopping_ = false;
};

// ---------------------------------------------------------------------------
// MainWindow
// ---------------------------------------------------------------------------

class MainWindow {
public:
    explicit MainWindow(HINSTANCE hInst) : hInst_(hInst) {}
    ~MainWindow() {
        DestroyListImageList();
        DestroyFonts();
        DestroyThemeBrushes();
    }

    bool Create() {
        layoutPath_ = ddc::layout::GetDefaultLayoutPath();
        layout_ = ddc::layout::LoadOrDefault(layoutPath_);

        RECT workArea{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);

        dpi_ = QueryWindowDpi(nullptr);
        int width = Scale(layout_.windowW);
        int height = Scale(layout_.windowH);
        int workW = workArea.right - workArea.left;
        int workH = workArea.bottom - workArea.top;
        if (workW > 0 && width > workW - 32) {
            width = std::max(Scale(kMinWindowW), workW - 32);
            if (width > workW) width = workW;
        }
        if (workH > 0 && height > workH - 32) {
            height = std::max(Scale(kMinWindowH), workH - 32);
            if (height > workH) height = workH;
        }

        int x = workArea.left + std::max(0, (workW - width) / 2);
        int y = workArea.top + std::max(0, (workH - height) / 2);

        hwnd_ = CreateWindowExW(
            0, kMainWindowClass, kMainWindowTitle,
            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, width, height, nullptr,
            nullptr, hInst_, this);
        return hwnd_ != nullptr;
    }

    HWND Handle() const { return hwnd_; }

    bool HandleAppAccelerator(const MSG& msg) {
        if (!hwnd_ || msg.message != WM_KEYDOWN) return false;
        if (msg.hwnd && GetAncestor(msg.hwnd, GA_ROOT) != hwnd_) return false;

        if (msg.wParam == VK_ESCAPE) {
            if (draggingSplitterLog_) {
                draggingSplitterLog_ = false;
                if (GetCapture() == hwnd_) ReleaseCapture();
                layout_.logHeightRatio = dragStartRatio_;
                RECT rc{};
                GetClientRect(hwnd_, &rc);
                Layout(rc.right - rc.left, rc.bottom - rc.top);
                UpdateWindow(hwnd_);
                return true;
            }
            if (draggingSplitterVcp_) {
                draggingSplitterVcp_ = false;
                if (GetCapture() == tabPanelVcp_) ReleaseCapture();
                layout_.vcpLeftRatio = dragStartRatio_;
                LayoutVcpTab(vcpPanelW_, vcpPanelH_);
                InvalidateRect(tabPanelVcp_, nullptr, FALSE);
                UpdateWindow(tabPanelVcp_);
                return true;
            }
            return false;
        }

        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        if (!ctrl || alt) return false;

        if (!shift && (msg.wParam == '0' || msg.wParam == VK_NUMPAD0)) {
            OnResetLayout();
            return true;
        }

        if (shift) {
            if (activeTab_ == 0 &&
                (msg.wParam == VK_LEFT || msg.wParam == VK_RIGHT)) {
                const double delta = (msg.wParam == VK_RIGHT) ? 0.03 : -0.03;
                layout_.vcpLeftRatio += delta;
                ddc::layout::ClampConfig(layout_);
                LayoutVcpTab(vcpPanelW_, vcpPanelH_);
                InvalidateRect(tabPanelVcp_, nullptr, FALSE);
                UpdateWindow(tabPanelVcp_);
                SaveLayout();
                return true;
            }
            if (msg.wParam == VK_UP || msg.wParam == VK_DOWN) {
                const double delta = (msg.wParam == VK_UP) ? 0.03 : -0.03;
                layout_.logHeightRatio += delta;
                ddc::layout::ClampConfig(layout_);
                RECT rc{};
                GetClientRect(hwnd_, &rc);
                Layout(rc.right - rc.left, rc.bottom - rc.top);
                UpdateWindow(hwnd_);
                SaveLayout();
                return true;
            }
        }
        return false;
    }

    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam,
                                          LPARAM lParam) {
        MainWindow* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<MainWindow*>(cs->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<MainWindow*>(
                GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }

        if (self) {
            return self->WndProc(msg, wParam, lParam);
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    static LRESULT CALLBACK TabPanelWndProc(HWND hwnd, UINT msg, WPARAM wParam,
                                            LPARAM lParam) {
        MainWindow* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<MainWindow*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<MainWindow*>(
                GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self) {
            return self->HandleTabPanelMessage(hwnd, msg, wParam, lParam);
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

private:
    int Scale(int px) const {
        return MulDiv(px, static_cast<int>(dpi_), 96);
    }

    int Unscale(int px) const {
        return MulDiv(px, 96, static_cast<int>(dpi_));
    }

    void SaveLayout() {
        ddc::layout::ClampConfig(layout_);
        ddc::layout::SaveAtomic(layoutPath_, layout_);
    }

    void OnResetLayout() {
        layout_ = ddc::layout::DefaultConfig();
        if (hwnd_ && !IsIconic(hwnd_) && !IsZoomed(hwnd_)) {
            int targetW = Scale(layout_.windowW);
            int targetH = Scale(layout_.windowH);
            HMONITOR mon =
                MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (mon && GetMonitorInfoW(mon, &mi)) {
                int workW = mi.rcWork.right - mi.rcWork.left;
                int workH = mi.rcWork.bottom - mi.rcWork.top;
                if (workW > 0 && targetW > workW - 32) {
                    targetW = std::max(Scale(kMinWindowW), workW - 32);
                    if (targetW > workW) targetW = workW;
                }
                if (workH > 0 && targetH > workH - 32) {
                    targetH = std::max(Scale(kMinWindowH), workH - 32);
                    if (targetH > workH) targetH = workH;
                }
            }
            SetWindowPos(hwnd_, nullptr, 0, 0, targetW, targetH,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        Layout(rc.right - rc.left, rc.bottom - rc.top);
        UpdateWindow(hwnd_);
        SaveLayout();
        AppendLog("[版面] 已復原預設版面大小與比例。\n");
    }

    void ReloadThemeBrushes() {
        DestroyThemeBrushes();
        theme_ = LoadThemeColors();
        canvasBrush_ = CreateSolidBrush(theme_.canvasBg);
        cardBrush_ = CreateSolidBrush(theme_.cardBg);
        terminalBrush_ = CreateSolidBrush(theme_.termBg);
    }

    void DestroyThemeBrushes() {
        if (canvasBrush_) {
            DeleteObject(canvasBrush_);
            canvasBrush_ = nullptr;
        }
        if (cardBrush_) {
            DeleteObject(cardBrush_);
            cardBrush_ = nullptr;
        }
        if (terminalBrush_) {
            DeleteObject(terminalBrush_);
            terminalBrush_ = nullptr;
        }
    }

    void CreateFonts() {
        DestroyFonts();
        LOGFONTW base = QueryBaseUiLogFont(dpi_);
        uiFont_ = CreateScaledUiFont(base, dpi_, 90, FW_NORMAL);
        uiBoldFont_ = CreateScaledUiFont(base, dpi_, 95, FW_SEMIBOLD);
        heroFont_ = CreateScaledUiFont(base, dpi_, 115, FW_BOLD);
        monoFont_ = CreateMonoFont(dpi_);
    }

    void DestroyFonts() {
        auto del = [](HFONT& f) {
            if (f) {
                DeleteObject(f);
                f = nullptr;
            }
        };
        del(uiFont_);
        del(uiBoldFont_);
        del(heroFont_);
        del(monoFont_);
    }

    void DestroyListImageList() {
        if (listImgList_) {
            ImageList_Destroy(listImgList_);
            listImgList_ = nullptr;
        }
    }

    void ApplyListRowHeight() {
        if (!listPresets_) return;
        HIMAGELIST next =
            ImageList_Create(1, Scale(26), ILC_COLOR32, 1, 0);
        if (next) {
            ListView_SetImageList(listPresets_, next, LVSIL_SMALL);
            DestroyListImageList();
            listImgList_ = next;
        }
    }

    void ApplyFonts() {
        auto setFont = [](HWND h, HFONT f) {
            if (h && f) {
                SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
            }
        };

        // Top bar
        setFont(lblBackend_, uiFont_);
        setFont(cbBackend_, uiFont_);
        setFont(btnRefresh_, uiFont_);
        setFont(lblDisplay_, uiFont_);
        setFont(cbDisplay_, uiFont_);
        setFont(lblStatus_, uiFont_);

        // Custom segmented tabs
        setFont(btnTabVcp_, activeTab_ == 0 ? uiBoldFont_ : uiFont_);
        setFont(btnTabRaw_, activeTab_ == 1 ? uiBoldFont_ : uiFont_);
        setFont(btnResetLayout_, uiFont_);

        // Tab 0: Left pane
        setFont(listPresets_, uiFont_);
        setFont(btnPresetAdd_, uiFont_);
        setFont(btnPresetEdit_, uiFont_);
        setFont(btnPresetDelete_, uiFont_);
        setFont(btnPresetReload_, uiFont_);

        // Tab 0: Right pane - Selected preset
        setFont(lblPresetHeader_, heroFont_);
        setFont(lblPresetSubtitle_, uiFont_);
        setFont(trackPreset_, uiFont_);
        setFont(editPresetVal_, monoFont_);
        setFont(cbPresetEnum_, uiFont_);
        setFont(lblPresetStatus_, uiBoldFont_);
        setFont(lblPresetMomentaryLabel_, uiFont_);
        setFont(editPresetMomentaryVal_, monoFont_);
        setFont(lblPresetMomentaryPreview_, monoFont_);
        setFont(btnPresetMomentarySaveDefault_, uiFont_);
        setFont(chkSaveAfterSet_, uiFont_);
        setFont(btnPresetGet_, uiFont_);
        setFont(btnPresetSet_, uiBoldFont_);

        // Tab 0: Right pane - Ad-hoc VCP
        setFont(lblAdhocCode_, uiFont_);
        setFont(editAdhocCode_, monoFont_);
        setFont(lblAdhocVal_, uiFont_);
        setFont(editAdhocVal_, monoFont_);
        setFont(btnAdhocGet_, uiFont_);
        setFont(btnAdhocSet_, uiFont_);

        // Tab 0: Right pane - Display info & EDID
        setFont(btnCaps_, uiFont_);
        setFont(btnEdidDecode_, uiFont_);
        setFont(btnEdidDump_, uiFont_);

        // Tab 1: Raw DDC/CI
        setFont(lblRawTemplate_, uiFont_);
        setFont(cbRawTemplate_, uiFont_);
        setFont(lblRawPayload_, uiFont_);
        setFont(editRawPayload_, monoFont_);
        setFont(lblRawCount_, uiFont_);
        setFont(lblRawPreview_, uiFont_);
        setFont(editRawPreview_, monoFont_);

        setFont(chkRawRead_, uiFont_);
        setFont(chkRawLenient_, uiFont_);
        setFont(chkRawVerbose_, uiFont_);
        setFont(lblRawI2c_, uiFont_);
        setFont(editRawI2c_, monoFont_);
        setFont(lblRawDelay_, uiFont_);
        setFont(editRawDelay_, monoFont_);
        setFont(btnRawSend_, uiBoldFont_);

        // Bottom log
        setFont(editLog_, monoFont_);
        setFont(btnCopyLog_, uiFont_);
        setFont(btnClearLog_, uiFont_);

        // Add subtle horizontal padding inside dark terminal edits
        const int pad = Scale(8);
        if (editLog_) {
            SendMessageW(editLog_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                         MAKELPARAM(pad, pad));
        }
        if (editRawPreview_) {
            SendMessageW(editRawPreview_, EM_SETMARGINS,
                         EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(pad, pad));
        }
    }

    HWND CreateChild(DWORD exStyle, const wchar_t* cls, const wchar_t* text,
                     DWORD style, HWND parent, int id) {
        return CreateWindowExW(
            exStyle, cls, text, style, 0, 0, 10, 10, parent,
            reinterpret_cast<HMENU>(static_cast<intptr_t>(id)), hInst_, nullptr);
    }

    HWND CreateOwnerButton(const wchar_t* text, HWND parent, int id) {
        HWND btn = CreateChild(
            0, L"BUTTON", text,
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS | BS_OWNERDRAW,
            parent, id);
        AttachHoverControl(btn);
        return btn;
    }

    void CreateVcpTabControls() {
        // Left pane: preset ListView + 4 CRUD buttons
        listPresets_ = CreateChild(
            0, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS | LVS_REPORT |
                LVS_SINGLESEL | LVS_SHOWSELALWAYS,
            tabPanelVcp_, kIdPresetList);
        ListView_SetExtendedListViewStyle(
            listPresets_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        ListView_SetBkColor(listPresets_, theme_.cardBg);
        ListView_SetTextBkColor(listPresets_, theme_.cardBg);
        ListView_SetTextColor(listPresets_, theme_.titleText);
        ApplyListRowHeight();

        auto addCol = [this](int idx, const wchar_t* title, int width) {
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
            col.iSubItem = idx;
            col.cx = width;
            col.pszText = const_cast<wchar_t*>(title);
            SendMessageW(listPresets_, LVM_INSERTCOLUMNW,
                         static_cast<WPARAM>(idx),
                         reinterpret_cast<LPARAM>(&col));
        };
        addCol(0, L"代碼", Scale(64));
        addCol(1, L"名稱", Scale(170));
        addCol(2, L"類型", Scale(62));

        btnPresetAdd_ = CreateOwnerButton(L"新增", tabPanelVcp_, kIdPresetAddBtn);
        btnPresetEdit_ =
            CreateOwnerButton(L"編輯", tabPanelVcp_, kIdPresetEditBtn);
        btnPresetDelete_ =
            CreateOwnerButton(L"刪除", tabPanelVcp_, kIdPresetDeleteBtn);
        btnPresetReload_ =
            CreateOwnerButton(L"重載 JSON", tabPanelVcp_, kIdPresetReloadBtn);

        // Right pane 1: 選定 VCP 操作
        lblPresetHeader_ = CreateChild(
            0, L"STATIC", L"請先於左側選擇一筆 VCP 指令",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | SS_CENTERIMAGE |
                SS_ENDELLIPSIS,
            tabPanelVcp_, kIdPresetHeader);
        lblPresetSubtitle_ = CreateChild(
            0, L"STATIC", L"",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | SS_RIGHT |
                SS_CENTERIMAGE | SS_ENDELLIPSIS,
            tabPanelVcp_, kIdPresetSubtitle);
        trackPreset_ = CreateChild(
            0, TRACKBAR_CLASSW, L"",
            WS_CHILD | WS_TABSTOP | WS_CLIPSIBLINGS | TBS_HORZ | TBS_AUTOTICKS,
            tabPanelVcp_, kIdPresetTrack);
        editPresetVal_ = CreateChild(
            WS_EX_CLIENTEDGE, L"EDIT", L"0",
            WS_CHILD | WS_TABSTOP | WS_CLIPSIBLINGS | ES_AUTOHSCROLL,
            tabPanelVcp_, kIdPresetValEdit);
        cbPresetEnum_ = CreateChild(
            0, L"COMBOBOX", L"",
            WS_CHILD | WS_TABSTOP | WS_CLIPSIBLINGS | CBS_DROPDOWNLIST |
                WS_VSCROLL,
            tabPanelVcp_, kIdPresetEnumCombo);
        lblPresetStatus_ = CreateChild(
            0, L"STATIC", L"目前值：-- / 最大值：--",
            WS_CHILD | WS_CLIPSIBLINGS | SS_CENTERIMAGE | SS_ENDELLIPSIS,
            tabPanelVcp_, kIdPresetStatus);

        // Momentary interactive row
        lblPresetMomentaryLabel_ = CreateChild(
            0, L"STATIC", L"觸發數值 (Dec / 0xHex)：",
            WS_CHILD | WS_CLIPSIBLINGS | SS_CENTERIMAGE, tabPanelVcp_,
            kIdPresetMomentaryLabel);
        editPresetMomentaryVal_ = CreateChild(
            WS_EX_CLIENTEDGE, L"EDIT", L"1",
            WS_CHILD | WS_TABSTOP | WS_CLIPSIBLINGS | ES_AUTOHSCROLL,
            tabPanelVcp_, kIdPresetMomentaryEdit);
        lblPresetMomentaryPreview_ = CreateChild(
            0, L"STATIC", L"= 0x0001 (1)",
            WS_CHILD | WS_CLIPSIBLINGS | SS_CENTERIMAGE | SS_ENDELLIPSIS,
            tabPanelVcp_, kIdPresetMomentaryPreview);
        btnPresetMomentarySaveDefault_ = CreateChild(
            0, L"BUTTON", L"設為預設",
            WS_CHILD | WS_TABSTOP | WS_CLIPSIBLINGS | BS_OWNERDRAW,
            tabPanelVcp_, kIdPresetMomentarySaveDefaultBtn);
        AttachHoverControl(btnPresetMomentarySaveDefault_);

        chkSaveAfterSet_ = CreateChild(
            0, L"BUTTON", L"套用後儲存設定 (--save)",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS |
                BS_AUTOCHECKBOX,
            tabPanelVcp_, kIdSaveAfterSetChk);
        btnPresetGet_ =
            CreateOwnerButton(L"讀取 (Get)", tabPanelVcp_, kIdPresetGetBtn);
        btnPresetSet_ =
            CreateOwnerButton(L"套用 (Set)", tabPanelVcp_, kIdPresetSetBtn);

        // Right pane 2: 自訂單次 VCP 讀寫
        lblAdhocCode_ = CreateChild(
            0, L"STATIC", L"代碼 (Hex)：",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | SS_CENTERIMAGE,
            tabPanelVcp_, 0);
        editAdhocCode_ = CreateChild(
            WS_EX_CLIENTEDGE, L"EDIT", L"10",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS |
                ES_AUTOHSCROLL | ES_UPPERCASE,
            tabPanelVcp_, kIdAdhocCodeEdit);
        lblAdhocVal_ = CreateChild(
            0, L"STATIC", L"數值：",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | SS_CENTERIMAGE,
            tabPanelVcp_, 0);
        editAdhocVal_ = CreateChild(
            WS_EX_CLIENTEDGE, L"EDIT", L"50",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS |
                ES_AUTOHSCROLL,
            tabPanelVcp_, kIdAdhocValEdit);
        btnAdhocGet_ = CreateOwnerButton(L"讀取", tabPanelVcp_, kIdAdhocGetBtn);
        btnAdhocSet_ = CreateOwnerButton(L"寫入", tabPanelVcp_, kIdAdhocSetBtn);

        // Right pane 3: 螢幕資訊與 EDID 工具
        btnCaps_ =
            CreateOwnerButton(L"讀取 Capabilities", tabPanelVcp_, kIdCapsBtn);
        btnEdidDecode_ =
            CreateOwnerButton(L"解碼 EDID", tabPanelVcp_, kIdEdidDecodeBtn);
        btnEdidDump_ =
            CreateOwnerButton(L"匯出 EDID (.bin)", tabPanelVcp_, kIdEdidDumpBtn);
    }

    void CreateRawTabControls() {
        // Card 1: Raw Payload 輸入
        lblRawTemplate_ = CreateChild(
            0, L"STATIC", L"常用範本：",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | SS_CENTERIMAGE,
            tabPanelRaw_, 0);
        cbRawTemplate_ = CreateChild(
            0, L"COMBOBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS |
                CBS_DROPDOWNLIST | WS_VSCROLL,
            tabPanelRaw_, kIdRawTemplateCombo);
        for (const auto& tpl : kRawTemplates) {
            SendMessageW(cbRawTemplate_, CB_ADDSTRING, 0,
                         reinterpret_cast<LPARAM>(tpl.label));
        }
        SendMessageW(cbRawTemplate_, CB_SETCURSEL, 0, 0);

        lblRawPayload_ = CreateChild(
            0, L"STATIC", L"Hex Payload：",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | SS_CENTERIMAGE,
            tabPanelRaw_, 0);
        editRawPayload_ = CreateChild(
            WS_EX_CLIENTEDGE, L"EDIT", L"01 10",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS |
                ES_AUTOHSCROLL,
            tabPanelRaw_, kIdRawPayloadEdit);
        lblRawCount_ = CreateChild(
            0, L"STATIC", L"",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | SS_CENTERIMAGE |
                SS_ENDELLIPSIS,
            tabPanelRaw_, kIdRawCountLabel);
        lblRawPreview_ = CreateChild(
            0, L"STATIC", L"線路封包：",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | SS_CENTERIMAGE,
            tabPanelRaw_, 0);
        editRawPreview_ = CreateChild(
            0, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | ES_READONLY |
                ES_AUTOHSCROLL,
            tabPanelRaw_, kIdRawPreviewEdit);

        // Card 2: 傳輸參數與執行
        chkRawRead_ = CreateChild(
            0, L"BUTTON", L"讀取回覆 (--read)",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS |
                BS_AUTOCHECKBOX,
            tabPanelRaw_, kIdRawReadChk);
        SendMessageW(chkRawRead_, BM_SETCHECK, BST_CHECKED, 0);

        chkRawLenient_ = CreateChild(
            0, L"BUTTON", L"寬鬆 Checksum (--lenient)",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS |
                BS_AUTOCHECKBOX,
            tabPanelRaw_, kIdRawLenientChk);
        chkRawVerbose_ = CreateChild(
            0, L"BUTTON", L"顯示線路封包 (-v)",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS |
                BS_AUTOCHECKBOX,
            tabPanelRaw_, kIdRawVerboseChk);
        SendMessageW(chkRawVerbose_, BM_SETCHECK, BST_CHECKED, 0);

        lblRawI2c_ = CreateChild(
            0, L"STATIC", L"I2C 位址 (Hex)：",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | SS_CENTERIMAGE,
            tabPanelRaw_, 0);
        editRawI2c_ = CreateChild(
            WS_EX_CLIENTEDGE, L"EDIT", L"6E",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS |
                ES_AUTOHSCROLL | ES_UPPERCASE,
            tabPanelRaw_, kIdRawI2cEdit);
        lblRawDelay_ = CreateChild(
            0, L"STATIC", L"寫讀延遲 (ms)：",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | SS_CENTERIMAGE,
            tabPanelRaw_, 0);
        editRawDelay_ = CreateChild(
            WS_EX_CLIENTEDGE, L"EDIT", L"50",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS |
                ES_AUTOHSCROLL,
            tabPanelRaw_, kIdRawDelayEdit);
        btnRawSend_ =
            CreateOwnerButton(L"送出 Raw 指令", tabPanelRaw_, kIdRawSendBtn);
    }

    void OnCreate() {
        dpi_ = QueryWindowDpi(hwnd_);
        ReloadThemeBrushes();
        CreateFonts();

        // Top card controls: 裝置與連線
        lblBackend_ = CreateChild(
            0, L"STATIC", L"後端：",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | SS_CENTERIMAGE, hwnd_, 0);
        cbBackend_ = CreateChild(
            0, L"COMBOBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS |
                CBS_DROPDOWNLIST | WS_VSCROLL,
            hwnd_, kIdBackendCombo);
        for (const auto& choice : kBackendChoices) {
            SendMessageW(cbBackend_, CB_ADDSTRING, 0,
                         reinterpret_cast<LPARAM>(choice.label));
        }
        SendMessageW(cbBackend_, CB_SETCURSEL, 0, 0);

        btnRefresh_ = CreateOwnerButton(L"重新掃描", hwnd_, kIdRefreshBtn);
        lblDisplay_ = CreateChild(
            0, L"STATIC", L"螢幕：",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | SS_CENTERIMAGE, hwnd_, 0);
        cbDisplay_ = CreateChild(
            0, L"COMBOBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS |
                CBS_DROPDOWNLIST | WS_VSCROLL,
            hwnd_, kIdDisplayCombo);
        lblStatus_ = CreateChild(
            0, L"STATIC", L"正在初始化...",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | SS_OWNERDRAW, hwnd_,
            kIdStatusLabel);

        // Custom segmented tab bar buttons + right-aligned Reset Layout button
        btnTabVcp_ = CreateOwnerButton(L"常用 VCP 指令", hwnd_, kIdTabVcpBtn);
        btnTabRaw_ =
            CreateOwnerButton(L"Raw DDC/CI 指令", hwnd_, kIdTabRawBtn);
        btnResetLayout_ =
            CreateOwnerButton(L"重設版面", hwnd_, kIdResetLayoutBtn);

        // Two child tab panels directly parented to MainWindow
        tabPanelVcp_ = CreateWindowExW(
            WS_EX_CONTROLPARENT, kTabPanelClass, L"",
            WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, 10, 10, hwnd_,
            nullptr, hInst_, this);
        tabPanelRaw_ = CreateWindowExW(
            WS_EX_CONTROLPARENT, kTabPanelClass, L"",
            WS_CHILD | WS_CLIPCHILDREN, 0, 0, 10, 10, hwnd_, nullptr, hInst_,
            this);

        CreateVcpTabControls();
        CreateRawTabControls();

        // Bottom card controls: 輸出與封包紀錄
        editLog_ = CreateChild(
            0, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_VSCROLL | WS_HSCROLL |
                ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL | ES_READONLY,
            hwnd_, kIdLogEdit);
        SendMessageW(editLog_, EM_SETLIMITTEXT,
                     static_cast<WPARAM>(kLogMaxChars), 0);

        btnCopyLog_ = CreateOwnerButton(L"複製紀錄", hwnd_, kIdCopyLogBtn);
        btnClearLog_ = CreateOwnerButton(L"清除紀錄", hwnd_, kIdClearLogBtn);

        ApplyFonts();

        RECT rc{};
        GetClientRect(hwnd_, &rc);
        Layout(rc.right - rc.left, rc.bottom - rc.top);

        // Load or initialize VCP presets
        presetsPath_ = vcp::GetDefaultPresetsPath();
        vcp::LoadResult presetLoad = vcp::LoadOrInitPresets(presetsPath_);
        LogPresetLoadResult(presetLoad);
        presets_ = std::move(presetLoad.presets);
        RefreshPresetListView(presets_.empty() ? -1 : 0);

        // Initialize Raw wire preview
        UpdateRawPreview();

        // Start serial I2C worker thread and run initial enumeration
        worker_.Start(hwnd_);
        StartEnumerate(SelectedBackendFilter());
    }

    void LogPresetLoadResult(const vcp::LoadResult& res) {
        std::string line = "[預設檔] ";
        switch (res.status) {
            case vcp::LoadStatus::kLoaded:
                line += "已載入 " + std::to_string(res.presets.size()) +
                        " 筆 VCP 預設指令：" + presetsPath_;
                break;
            case vcp::LoadStatus::kCreatedDefault:
                line += "已建立預設檔並載入 " +
                        std::to_string(res.presets.size()) +
                        " 筆 VCP 指令：" + presetsPath_;
                break;
            case vcp::LoadStatus::kFallbackDefault:
                line += "使用內建 " + std::to_string(res.presets.size()) +
                        " 筆 VCP 預設指令（" + res.message + "）";
                break;
        }
        AppendLog(line + "\n");
    }

    void LayoutVcpTab(int panelW, int panelH) {
        if (panelW <= 0 || panelH <= 0) return;
        vcpPanelW_ = panelW;
        vcpPanelH_ = panelH;

        const bool compact = (panelH < Scale(332));
        const int splitterW = Scale(12);
        const int innerPad = Scale(14);
        const int cardHdrH = compact ? Scale(24) : Scale(30);
        vcpCardHdrH_ = cardHdrH;
        const int rowH = compact ? Scale(26) : Scale(28);
        const int btnH = compact ? Scale(26) : Scale(28);
        const int vGap = compact ? Scale(6) : Scale(8);
        const int vPad = compact ? Scale(5) : Scale(8);
        const int bPad = compact ? Scale(5) : Scale(10);

        // Left card width from persisted vcpLeftRatio, respecting minLeft/minRight
        const int minLeft = Scale(260);
        const int minRight = Scale(440);
        const int maxLeft = std::max(minLeft, panelW - splitterW - minRight);
        int desiredLeft =
            static_cast<int>(std::llround(panelW * layout_.vcpLeftRatio));
        int leftW = std::clamp(desiredLeft, minLeft, maxLeft);

        rcCardPresetList_ = {0, 0, leftW, panelH};
        rcSplitterVcp_ = {leftW, 0, leftW + splitterW, panelH};

        const int leftInnerX = innerPad;
        const int leftInnerW = std::max(Scale(180), leftW - innerPad * 2);
        const int leftBtnY = panelH - bPad - btnH;
        const int listY = cardHdrH + vPad;
        const int listH = std::max(Scale(80), leftBtnY - vPad - listY);
        rcListFrame_ = {leftInnerX + 1, listY + 1,
                        leftInnerX + leftInnerW - 1, listY + listH - 1};
        MoveWindow(listPresets_, rcListFrame_.left, rcListFrame_.top,
                   std::max(10, static_cast<int>(rcListFrame_.right -
                                                 rcListFrame_.left)),
                   std::max(10, static_cast<int>(rcListFrame_.bottom -
                                                 rcListFrame_.top)),
                   TRUE);

        // Size ListView columns: preserve user-dragged widths or auto-fit
        if (layout_.customColWidths) {
            ListView_SetColumnWidth(listPresets_, 0, Scale(layout_.colCodeW));
            ListView_SetColumnWidth(listPresets_, 1, Scale(layout_.colNameW));
            ListView_SetColumnWidth(listPresets_, 2, Scale(layout_.colTypeW));
        } else {
            const int innerListW = std::max(
                Scale(120),
                static_cast<int>(rcListFrame_.right - rcListFrame_.left));
            const int codeColW = Scale(64);
            const int typeColW = Scale(62);
            const int scrollReserve =
                (presets_.size() > 8) ? GetSystemMetrics(SM_CXVSCROLL)
                                      : Scale(2);
            const int nameColW = std::max(
                Scale(80), innerListW - codeColW - typeColW - scrollReserve);
            ListView_SetColumnWidth(listPresets_, 0, codeColW);
            ListView_SetColumnWidth(listPresets_, 1, nameColW);
            ListView_SetColumnWidth(listPresets_, 2, typeColW);
        }

        // 4 CRUD buttons under ListView
        const int btnGap = Scale(6);
        const int reloadW =
            std::max(Scale(72), (leftInnerW - btnGap * 3) * 34 / 100);
        const int smallW =
            std::max(Scale(42), (leftInnerW - btnGap * 3 - reloadW) / 3);
        int bx = leftInnerX;
        MoveWindow(btnPresetAdd_, bx, leftBtnY, smallW, btnH, TRUE);
        bx += smallW + btnGap;
        MoveWindow(btnPresetEdit_, bx, leftBtnY, smallW, btnH, TRUE);
        bx += smallW + btnGap;
        MoveWindow(btnPresetDelete_, bx, leftBtnY, smallW, btnH, TRUE);
        bx += smallW + btnGap;
        MoveWindow(btnPresetReload_, bx, leftBtnY,
                   std::max(Scale(64), leftInnerX + leftInnerW - bx), btnH,
                   TRUE);

        // Right pane: 3 stacked cards
        const int rightX = leftW + splitterW;
        const int rightW = std::max(Scale(220), panelW - rightX);

        const int edidH = cardHdrH + vPad + btnH + bPad;
        const int adhocH = cardHdrH + vPad + rowH + bPad;
        const int actionH =
            std::max(Scale(128), panelH - edidH - adhocH - vGap * 2);

        const int actionY = 0;
        const int adhocY = actionY + actionH + vGap;
        const int edidY = adhocY + adhocH + vGap;

        // 1. Card: 選定 VCP 操作
        rcCardPresetAction_ = {rightX, actionY, rightX + rightW,
                               actionY + actionH};
        const int ax = rightX + innerPad;
        const int aw = std::max(Scale(160), rightW - innerPad * 2);

        const int ayHero = actionY + cardHdrH + (compact ? Scale(4) : Scale(8));
        const int heroH = compact ? Scale(20) : Scale(24);
        const int subW = std::min(Scale(184), aw * 40 / 100);
        const int headerW = std::max(Scale(120), aw - subW - Scale(8));
        MoveWindow(lblPresetHeader_, ax, ayHero, headerW, heroH, TRUE);
        MoveWindow(lblPresetSubtitle_, ax + headerW + Scale(8), ayHero, subW,
                   heroH, TRUE);

        const int ayCtrl = ayHero + heroH + (compact ? Scale(3) : Scale(6));
        const int trackH = compact ? Scale(26) : Scale(30);
        const int valEditW = Scale(78);
        const int trackW = std::max(Scale(100), aw - valEditW - Scale(10));
        MoveWindow(trackPreset_, ax, ayCtrl, trackW, trackH, TRUE);
        MoveWindow(editPresetVal_, ax + trackW + Scale(10),
                   ayCtrl + (compact ? 0 : Scale(1)), valEditW, rowH, TRUE);

        MoveWindow(cbPresetEnum_, ax, ayCtrl + (compact ? 0 : Scale(1)), aw,
                   Scale(220), TRUE);

        // Momentary interactive row
        const int momLblW = Scale(140);
        const int momEditW = Scale(72);
        const int momSaveW = Scale(78);
        const int momEditX = ax + momLblW + Scale(4);
        const int momSaveX = ax + aw - momSaveW;
        const int momPrevX = momEditX + momEditW + Scale(6);
        const int momPrevW =
            std::max(Scale(64), momSaveX - Scale(6) - momPrevX);
        MoveWindow(lblPresetMomentaryLabel_, ax,
                   ayCtrl + (compact ? 0 : Scale(1)), momLblW, rowH, TRUE);
        MoveWindow(editPresetMomentaryVal_, momEditX,
                   ayCtrl + (compact ? 0 : Scale(1)), momEditW, rowH, TRUE);
        MoveWindow(lblPresetMomentaryPreview_, momPrevX,
                   ayCtrl + (compact ? 0 : Scale(1)), momPrevW, rowH, TRUE);
        MoveWindow(btnPresetMomentarySaveDefault_, momSaveX,
                   ayCtrl + (compact ? 0 : Scale(1)), momSaveW, btnH, TRUE);

        const int ayStatus =
            ayCtrl + (compact ? (trackH + Scale(2)) : Scale(32));
        const int statusH = compact ? Scale(18) : Scale(20);
        MoveWindow(lblPresetStatus_, ax, ayStatus, aw, statusH, TRUE);

        const int actBtnH = compact ? Scale(24) : btnH;
        const int ayBtn =
            actionY + actionH - (compact ? Scale(4) : Scale(10)) - actBtnH;
        const int actBtnW = Scale(102);
        const int setX = ax + aw - actBtnW;
        const int getX = setX - Scale(8) - actBtnW;
        const int chkW = std::max(Scale(140), getX - Scale(8) - ax);
        MoveWindow(chkSaveAfterSet_, ax, ayBtn, chkW, actBtnH, TRUE);
        MoveWindow(btnPresetGet_, getX, ayBtn, actBtnW, actBtnH, TRUE);
        MoveWindow(btnPresetSet_, setX, ayBtn, actBtnW, actBtnH, TRUE);

        // 2. Card: 自訂單次 VCP 讀寫
        rcCardAdhoc_ = {rightX, adhocY, rightX + rightW, adhocY + adhocH};
        const int adY = adhocY + cardHdrH + vPad;
        int rx = ax;
        const int lblCodeW = Scale(72);
        const int editCodeW = Scale(48);
        const int lblValW = Scale(38);
        const int editValW = Scale(64);
        const int leftCtrlW = lblCodeW + Scale(2) + editCodeW + Scale(8) +
                              lblValW + Scale(2) + editValW;
        const int adBtnW =
            std::clamp((aw - leftCtrlW - Scale(16)) / 2, Scale(60), Scale(80));

        MoveWindow(lblAdhocCode_, rx, adY, lblCodeW, rowH, TRUE);
        rx += lblCodeW + Scale(2);
        MoveWindow(editAdhocCode_, rx, adY, editCodeW, rowH, TRUE);
        rx += editCodeW + Scale(8);
        MoveWindow(lblAdhocVal_, rx, adY, lblValW, rowH, TRUE);
        rx += lblValW + Scale(2);
        MoveWindow(editAdhocVal_, rx, adY, editValW, rowH, TRUE);

        const int setBtnX = ax + aw - adBtnW;
        const int getBtnX = setBtnX - Scale(8) - adBtnW;
        MoveWindow(btnAdhocGet_, getBtnX, adY, adBtnW, btnH, TRUE);
        MoveWindow(btnAdhocSet_, setBtnX, adY, adBtnW, btnH, TRUE);

        // 3. Card: 螢幕資訊與 EDID 工具
        rcCardEdid_ = {rightX, edidY, rightX + rightW, edidY + edidH};
        const int edY = edidY + cardHdrH + vPad;
        const int toolGap = Scale(8);
        const int toolW = std::max(Scale(88), (aw - toolGap * 2) / 3);
        MoveWindow(btnCaps_, ax, edY, toolW, btnH, TRUE);
        MoveWindow(btnEdidDecode_, ax + toolW + toolGap, edY, toolW, btnH,
                   TRUE);
        MoveWindow(btnEdidDump_, ax + (toolW + toolGap) * 2, edY,
                   std::max(Scale(88), aw - (toolW + toolGap) * 2), btnH, TRUE);
    }

    void LayoutRawTab(int panelW, int panelH) {
        if (panelW <= 0 || panelH <= 0) return;

        const bool compact = (panelH < Scale(312));
        const int cardGap = compact ? Scale(6) : Scale(10);
        const int innerPad = Scale(16);
        const int cardHdrH = compact ? Scale(24) : Scale(32);
        rawCardHdrH_ = cardHdrH;
        const int rowH = compact ? Scale(25) : Scale(28);
        const int btnH = compact ? Scale(26) : Scale(30);
        const int vPad = compact ? Scale(6) : Scale(10);
        const int rowGap = compact ? Scale(5) : Scale(8);
        const int countH = compact ? Scale(18) : Scale(20);
        const int bPad = compact ? Scale(6) : Scale(12);

        const int inX = innerPad;
        const int inW = std::max(Scale(200), panelW - innerPad * 2);

        // Card 1: Raw Payload 輸入
        const int card1H = cardHdrH + vPad + rowH + rowGap + rowH + Scale(3) +
                           countH + Scale(4) + rowH + bPad;
        rcCardRawInput_ = {0, 0, panelW, card1H};

        const int lblW = Scale(98);
        const int fieldX = inX + lblW + Scale(6);
        const int fieldW = std::max(Scale(120), inX + inW - fieldX);

        int y = cardHdrH + vPad;
        MoveWindow(lblRawTemplate_, inX, y, lblW, rowH, TRUE);
        MoveWindow(cbRawTemplate_, fieldX, y, std::min(fieldW, Scale(400)),
                   Scale(220), TRUE);
        y += rowH + rowGap;

        MoveWindow(lblRawPayload_, inX, y, lblW, rowH, TRUE);
        MoveWindow(editRawPayload_, fieldX, y, fieldW, rowH, TRUE);
        y += rowH + Scale(3);

        MoveWindow(lblRawCount_, fieldX, y, fieldW, countH, TRUE);
        y += countH + Scale(4);

        MoveWindow(lblRawPreview_, inX, y, lblW, rowH, TRUE);
        rcRawPreviewFrame_ = {fieldX + 1, y + 1, fieldX + fieldW - 1,
                              y + rowH - 1};
        const int prevInnerH = Scale(20);
        const int prevEditY =
            rcRawPreviewFrame_.top +
            std::max(0, (static_cast<int>(rcRawPreviewFrame_.bottom -
                                          rcRawPreviewFrame_.top) -
                         prevInnerH) /
                            2);
        MoveWindow(editRawPreview_, rcRawPreviewFrame_.left, prevEditY,
                   std::max(10, static_cast<int>(rcRawPreviewFrame_.right -
                                                 rcRawPreviewFrame_.left)),
                   prevInnerH, TRUE);

        // Card 2: 傳輸參數與執行
        const int chkH = compact ? Scale(22) : Scale(24);
        const int card2Y = card1H + cardGap;
        const int minCard2H = cardHdrH + vPad + chkH + rowGap + btnH + bPad;
        const int card2H =
            std::max(minCard2H, std::min(Scale(124), panelH - card2Y));
        rcCardRawParams_ = {0, card2Y, panelW, card2Y + card2H};

        const int py1 = card2Y + cardHdrH + vPad;
        int cx = inX;
        const int chkReadW = Scale(162);
        const int chkLenientW = Scale(202);
        const int chkVerboseW = Scale(172);
        MoveWindow(chkRawRead_, cx, py1, chkReadW, chkH, TRUE);
        cx += chkReadW + Scale(12);
        MoveWindow(chkRawLenient_, cx, py1, chkLenientW, chkH, TRUE);
        cx += chkLenientW + Scale(12);
        MoveWindow(chkRawVerbose_, cx, py1, chkVerboseW, chkH, TRUE);

        const int py2 = py1 + chkH + rowGap;
        int px = inX;
        const int lblI2cW = Scale(104);
        const int editI2cW = Scale(60);
        const int lblDelayW = Scale(104);
        const int editDelayW = Scale(70);
        const int sendBtnW = Scale(144);

        MoveWindow(lblRawI2c_, px, py2, lblI2cW, rowH, TRUE);
        px += lblI2cW + Scale(4);
        MoveWindow(editRawI2c_, px, py2, editI2cW, rowH, TRUE);
        px += editI2cW + Scale(18);
        MoveWindow(lblRawDelay_, px, py2, lblDelayW, rowH, TRUE);
        px += lblDelayW + Scale(4);
        MoveWindow(editRawDelay_, px, py2, editDelayW, rowH, TRUE);

        const int sendX =
            std::max(px + editDelayW + Scale(16), inX + inW - sendBtnW);
        MoveWindow(btnRawSend_, sendX, py2 - Scale(1), sendBtnW, btnH, TRUE);
    }

    void Layout(int clientW, int clientH) {
        if (clientW <= 0 || clientH <= 0) return;

        const int margin = Scale(14);
        const int splitterH = Scale(12);
        const int innerPad = Scale(14);
        const int topHdrH = Scale(28);
        const int rowH = Scale(28);
        const int btnH = Scale(28);
        const int statusH = Scale(24);

        const int fullW = std::max(Scale(240), clientW - margin * 2);
        const int rightEdge = margin + fullW - innerPad;

        // 1. Top Device Card
        const int topCardH =
            topHdrH + Scale(8) + rowH + Scale(6) + statusH + Scale(10);
        rcCardDevice_ = {margin, margin, margin + fullW, margin + topCardH};

        int x = margin + innerPad;
        const int yRow1 = margin + topHdrH + Scale(8);

        const int lblBackendW = Scale(46);
        const int cbBackendW = Scale(136);
        const int btnRefreshW = Scale(92);
        const int lblDisplayW = Scale(46);

        MoveWindow(lblBackend_, x, yRow1, lblBackendW, rowH, TRUE);
        x += lblBackendW + Scale(4);

        MoveWindow(cbBackend_, x, yRow1, cbBackendW, Scale(200), TRUE);
        x += cbBackendW + Scale(8);

        MoveWindow(btnRefresh_, x, yRow1, btnRefreshW, btnH, TRUE);
        x += btnRefreshW + Scale(16);

        MoveWindow(lblDisplay_, x, yRow1, lblDisplayW, rowH, TRUE);
        x += lblDisplayW + Scale(4);

        const int cbDisplayW = std::max(Scale(120), rightEdge - x);
        MoveWindow(cbDisplay_, x, yRow1, cbDisplayW, Scale(240), TRUE);

        const int yRow2 = yRow1 + rowH + Scale(6);
        MoveWindow(lblStatus_, margin + innerPad, yRow2,
                   std::max(Scale(120), fullW - innerPad * 2), statusH, TRUE);

        // 2. Custom Segmented Tab Bar + Reset Layout Button
        const int tabBarY = rcCardDevice_.bottom + Scale(8);
        const int tabBarH = Scale(32);
        const int tabVcpW = Scale(142);
        const int tabRawW = Scale(162);
        MoveWindow(btnTabVcp_, margin, tabBarY, tabVcpW, tabBarH, TRUE);
        MoveWindow(btnTabRaw_, margin + tabVcpW + Scale(6), tabBarY, tabRawW,
                   tabBarH, TRUE);

        const int resetBtnW = Scale(88);
        const int resetBtnH = Scale(26);
        const int resetBtnX = margin + fullW - resetBtnW;
        const int resetBtnY = tabBarY + (tabBarH - resetBtnH) / 2;
        MoveWindow(btnResetLayout_, resetBtnX, resetBtnY, resetBtnW, resetBtnH,
                   TRUE);

        tabBaselineY_ = tabBarY + tabBarH;

        // 3. Middle Tab Panel, Splitter A & Bottom Log Card
        const int panelTop = tabBaselineY_ + Scale(8);
        const int availH = std::max(Scale(200), clientH - panelTop - margin);
        tabPanelTop_ = panelTop;
        tabPanelAvailH_ = availH;

        const int minWorkH = Scale(260);
        const int minLogH = Scale(120);
        const int maxLogH = std::max(minLogH, availH - splitterH - minWorkH);
        int desiredLogH =
            static_cast<int>(std::llround(availH * layout_.logHeightRatio));
        int logCardH = std::clamp(desiredLogH, minLogH, maxLogH);
        if (availH - splitterH - logCardH < minWorkH) {
            logCardH = std::max(Scale(96), availH - splitterH - minWorkH);
        }

        const int logCardY = clientH - margin - logCardH;
        const int panelH = std::max(Scale(160), logCardY - splitterH - panelTop);
        rcSplitterLog_ = {margin, panelTop + panelH, margin + fullW, logCardY};
        rcCardLog_ = {margin, logCardY, margin + fullW, logCardY + logCardH};

        // Log card header action buttons (top-right inside card header)
        const int logHdrH = Scale(34);
        const int logBtnH = Scale(24);
        const int logBtnW = Scale(84);
        const int logBtnY = logCardY + (logHdrH - logBtnH) / 2;
        const int clearX = rightEdge - logBtnW;
        const int copyX = clearX - Scale(6) - logBtnW;
        MoveWindow(btnCopyLog_, copyX, logBtnY, logBtnW, logBtnH, TRUE);
        MoveWindow(btnClearLog_, clearX, logBtnY, logBtnW, logBtnH, TRUE);

        const int editY = logCardY + logHdrH + Scale(8);
        const int editH = std::max(
            Scale(44), static_cast<int>(rcCardLog_.bottom) - Scale(10) - editY);
        rcLogFrame_ = {margin + innerPad + 1, editY + 1, rightEdge - 1,
                       editY + editH - 1};
        MoveWindow(editLog_, rcLogFrame_.left, rcLogFrame_.top,
                   std::max(10, static_cast<int>(rcLogFrame_.right -
                                                 rcLogFrame_.left)),
                   std::max(10, static_cast<int>(rcLogFrame_.bottom -
                                                 rcLogFrame_.top)),
                   TRUE);

        MoveWindow(tabPanelVcp_, margin, panelTop, fullW, panelH, TRUE);
        MoveWindow(tabPanelRaw_, margin, panelTop, fullW, panelH, TRUE);

        LayoutVcpTab(fullW, panelH);
        LayoutRawTab(fullW, panelH);

        InvalidateRect(hwnd_, nullptr, FALSE);
        InvalidateRect(tabPanelVcp_, nullptr, FALSE);
        InvalidateRect(tabPanelRaw_, nullptr, FALSE);
    }

    // -----------------------------------------------------------------------
    // Painting helpers
    // -----------------------------------------------------------------------

    void PaintMainWindow(HDC hdc) {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        FillRect(hdc, &rc, canvasBrush_);

        PaintCardSurface(hdc, rcCardDevice_, L"裝置與連線", uiBoldFont_, theme_,
                         dpi_, Scale(28));

        // Tab bar bottom baseline
        HPEN basePen = CreatePen(PS_SOLID, 1, theme_.cardBorder);
        HGDIOBJ oldPen = SelectObject(hdc, basePen);
        MoveToEx(hdc, rcCardDevice_.left, tabBaselineY_, nullptr);
        LineTo(hdc, rcCardDevice_.right, tabBaselineY_);
        SelectObject(hdc, oldPen);
        DeleteObject(basePen);

        PaintSplitterGrip(hdc, rcSplitterLog_, true, hoverSplitterLog_,
                          draggingSplitterLog_, theme_, dpi_);

        PaintCardSurface(hdc, rcCardLog_, L"輸出與封包紀錄", uiBoldFont_,
                         theme_, dpi_, Scale(34));
        PaintFlatFrame(hdc, rcLogFrame_, theme_.termBorder);
    }

    void PaintTabPanel(HWND panel, HDC hdc) {
        RECT rc{};
        GetClientRect(panel, &rc);
        FillRect(hdc, &rc, canvasBrush_);

        if (panel == tabPanelVcp_) {
            PaintCardSurface(hdc, rcCardPresetList_, L"VCP 預設清單",
                             uiBoldFont_, theme_, dpi_, vcpCardHdrH_);
            PaintFlatFrame(hdc, rcListFrame_, theme_.cardBorder);
            PaintSplitterGrip(hdc, rcSplitterVcp_, false, hoverSplitterVcp_,
                              draggingSplitterVcp_, theme_, dpi_);
            PaintCardSurface(hdc, rcCardPresetAction_, L"選定 VCP 操作",
                             uiBoldFont_, theme_, dpi_, vcpCardHdrH_);
            PaintCardSurface(hdc, rcCardAdhoc_, L"自訂單次 VCP 讀寫",
                             uiBoldFont_, theme_, dpi_, vcpCardHdrH_);
            PaintCardSurface(hdc, rcCardEdid_, L"螢幕資訊與 EDID 工具",
                             uiBoldFont_, theme_, dpi_, vcpCardHdrH_);
        } else if (panel == tabPanelRaw_) {
            PaintCardSurface(hdc, rcCardRawInput_, L"Raw Payload 輸入",
                             uiBoldFont_, theme_, dpi_, rawCardHdrH_);
            FillRect(hdc, &rcRawPreviewFrame_, terminalBrush_);
            PaintFlatFrame(hdc, rcRawPreviewFrame_, theme_.termBorder);
            PaintCardSurface(hdc, rcCardRawParams_, L"傳輸參數與執行",
                             uiBoldFont_, theme_, dpi_, rawCardHdrH_);
        }
    }

    void PaintTabButton(const DRAWITEMSTRUCT* dis, int tabIndex) {
        if (!dis) return;
        HDC hdc = dis->hDC;
        const RECT& rc = dis->rcItem;
        const bool active = (activeTab_ == tabIndex);
        const bool hovered = !active && IsControlHovered(dis->hwndItem);
        const bool focused = (dis->itemState & ODS_FOCUS) != 0 &&
                             (dis->itemState & ODS_NOFOCUSRECT) == 0;

        FillRect(hdc, &rc, canvasBrush_);

        if (hovered) {
            RECT hRc = rc;
            hRc.bottom -= Scale(2);
            HBRUSH hBr = CreateSolidBrush(theme_.tabHoverBg);
            HPEN hPen = CreatePen(PS_SOLID, 1, theme_.tabHoverBg);
            HGDIOBJ oldB = SelectObject(hdc, hBr);
            HGDIOBJ oldP = SelectObject(hdc, hPen);
            const int r = Scale(6);
            RoundRect(hdc, hRc.left, hRc.top, hRc.right, hRc.bottom, r * 2,
                      r * 2);
            SelectObject(hdc, oldB);
            SelectObject(hdc, oldP);
            DeleteObject(hBr);
            DeleteObject(hPen);
        }

        if (active) {
            const int barH = Scale(3);
            RECT barRc{rc.left + Scale(4), rc.bottom - barH,
                       rc.right - Scale(4), rc.bottom};
            HBRUSH indBr = CreateSolidBrush(theme_.tabIndicator);
            FillRect(hdc, &barRc, indBr);
            DeleteObject(indBr);
        }

        if (focused) {
            RECT fRc = rc;
            InflateRect(&fRc, -2, -2);
            HPEN fPen = CreatePen(PS_SOLID, 1, theme_.focusRing);
            HGDIOBJ oldB = SelectObject(hdc, GetStockObject(NULL_BRUSH));
            HGDIOBJ oldP = SelectObject(hdc, fPen);
            Rectangle(hdc, fRc.left, fRc.top, fRc.right, fRc.bottom);
            SelectObject(hdc, oldB);
            SelectObject(hdc, oldP);
            DeleteObject(fPen);
        }

        std::wstring label = GetWindowTextStr(dis->hwndItem);
        HFONT f = active ? uiBoldFont_ : uiFont_;
        HGDIOBJ oldFont = f ? SelectObject(hdc, f) : nullptr;
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, active ? theme_.titleText
                                 : (hovered ? theme_.titleText
                                            : theme_.mutedText));
        RECT textRc = rc;
        textRc.bottom -= Scale(2);
        DrawTextW(hdc, label.c_str(), -1, &textRc,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (oldFont) SelectObject(hdc, oldFont);
    }

    void PaintStatusPill(const DRAWITEMSTRUCT* dis) {
        if (!dis) return;
        HDC hdc = dis->hDC;
        const RECT& rc = dis->rcItem;

        // Clear control background to match card surface
        FillRect(hdc, &rc, cardBrush_);

        COLORREF bg = theme_.pillReadyBg;
        COLORREF dot = theme_.pillReadyDot;
        COLORREF textCol = theme_.pillReadyText;
        switch (statusTone_) {
            case StatusTone::kReady:
                bg = theme_.pillReadyBg;
                dot = theme_.pillReadyDot;
                textCol = theme_.pillReadyText;
                break;
            case StatusTone::kBusy:
                bg = theme_.pillBusyBg;
                dot = theme_.pillBusyDot;
                textCol = theme_.pillBusyText;
                break;
            case StatusTone::kWarn:
                bg = theme_.pillWarnBg;
                dot = theme_.pillWarnDot;
                textCol = theme_.pillWarnText;
                break;
            case StatusTone::kError:
                bg = theme_.pillErrBg;
                dot = theme_.pillErrDot;
                textCol = theme_.pillErrText;
                break;
        }

        std::wstring text = GetWindowTextStr(dis->hwndItem);
        HGDIOBJ oldFont =
            uiBoldFont_ ? SelectObject(hdc, uiBoldFont_) : nullptr;

        SIZE textSize{};
        if (!text.empty()) {
            GetTextExtentPoint32W(hdc, text.c_str(),
                                  static_cast<int>(text.size()), &textSize);
        }

        const int dotSize = Scale(8);
        const int padLeft = Scale(10);
        const int dotGap = Scale(7);
        const int padRight = Scale(12);
        const int pillH = std::max(Scale(18), static_cast<int>(rc.bottom - rc.top));
        const int desiredW = padLeft + dotSize + dotGap + textSize.cx + padRight;
        const int maxW = static_cast<int>(rc.right - rc.left);
        const int pillW = std::min(maxW, std::max(Scale(80), desiredW));

        RECT pillRc{rc.left, rc.top, rc.left + pillW, rc.top + pillH};

        HBRUSH pillBr = CreateSolidBrush(bg);
        COLORREF pillBorder = theme_.highContrast ? theme_.cardBorder : bg;
        HPEN pillPen = CreatePen(PS_SOLID, 1, pillBorder);
        HGDIOBJ oldBr = SelectObject(hdc, pillBr);
        HGDIOBJ oldPen = SelectObject(hdc, pillPen);
        RoundRect(hdc, pillRc.left, pillRc.top, pillRc.right, pillRc.bottom,
                  pillH, pillH);
        SelectObject(hdc, oldBr);
        SelectObject(hdc, oldPen);
        DeleteObject(pillBr);
        DeleteObject(pillPen);

        // Status dot
        const int dotX = pillRc.left + padLeft;
        const int dotY = pillRc.top + (pillH - dotSize) / 2;
        HBRUSH dotBr = CreateSolidBrush(dot);
        HPEN dotPen = CreatePen(PS_SOLID, 1, dot);
        oldBr = SelectObject(hdc, dotBr);
        oldPen = SelectObject(hdc, dotPen);
        Ellipse(hdc, dotX, dotY, dotX + dotSize, dotY + dotSize);
        SelectObject(hdc, oldBr);
        SelectObject(hdc, oldPen);
        DeleteObject(dotBr);
        DeleteObject(dotPen);

        // Status text
        RECT textRc{dotX + dotSize + dotGap, pillRc.top,
                    pillRc.right - Scale(8), pillRc.bottom};
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, textCol);
        DrawTextW(hdc, text.c_str(), -1, &textRc,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        if (oldFont) SelectObject(hdc, oldFont);
    }

    bool HandleDrawItem(const DRAWITEMSTRUCT* dis) {
        if (!dis) return false;
        if (dis->CtlID == kIdStatusLabel) {
            PaintStatusPill(dis);
            return true;
        }
        if (dis->CtlType != ODT_BUTTON) return false;

        switch (dis->CtlID) {
            case kIdTabVcpBtn:
                PaintTabButton(dis, 0);
                return true;
            case kIdTabRawBtn:
                PaintTabButton(dis, 1);
                return true;

            // Reset Layout button sits on the Slate canvas bar
            case kIdResetLayoutBtn:
                PaintThemedButton(dis, ButtonVariant::kSecondary, theme_,
                                  uiFont_, theme_.canvasBg, dpi_);
                return true;

            // Primary CTA buttons
            case kIdPresetSetBtn:
            case kIdRawSendBtn:
                PaintThemedButton(dis, ButtonVariant::kPrimary, theme_,
                                  uiBoldFont_, theme_.cardBg, dpi_);
                return true;

            // Destructive button
            case kIdPresetDeleteBtn:
                PaintThemedButton(dis, ButtonVariant::kDestructive, theme_,
                                  uiFont_, theme_.cardBg, dpi_);
                return true;

            // Secondary buttons (all sit inside white cards)
            case kIdRefreshBtn:
            case kIdCopyLogBtn:
            case kIdClearLogBtn:
            case kIdPresetAddBtn:
            case kIdPresetEditBtn:
            case kIdPresetReloadBtn:
            case kIdPresetMomentarySaveDefaultBtn:
            case kIdPresetGetBtn:
            case kIdAdhocGetBtn:
            case kIdAdhocSetBtn:
            case kIdCapsBtn:
            case kIdEdidDecodeBtn:
            case kIdEdidDumpBtn:
                PaintThemedButton(dis, ButtonVariant::kSecondary, theme_,
                                  uiFont_, theme_.cardBg, dpi_);
                return true;

            default:
                return false;
        }
    }

    LRESULT HandleCtlColorStatic(HDC hdc, HWND ctrl) {
        if (ctrl == editLog_) {
            SetBkMode(hdc, OPAQUE);
            SetBkColor(hdc, theme_.termBg);
            SetTextColor(hdc, theme_.termText);
            return reinterpret_cast<LRESULT>(terminalBrush_);
        }
        if (ctrl == editRawPreview_) {
            SetBkMode(hdc, OPAQUE);
            SetBkColor(hdc, theme_.termBg);
            SetTextColor(hdc, rawPayloadValid_ ? theme_.termValidText
                                               : theme_.termErrorText);
            return reinterpret_cast<LRESULT>(terminalBrush_);
        }

        SetBkMode(hdc, OPAQUE);
        SetBkColor(hdc, theme_.cardBg);

        if (ctrl == lblPresetHeader_) {
            SetTextColor(hdc, theme_.titleText);
        } else if (ctrl == lblPresetSubtitle_) {
            SetTextColor(hdc, theme_.mutedText);
        } else if (ctrl == lblPresetStatus_) {
            SetTextColor(hdc, theme_.accentText);
        } else if (ctrl == lblPresetMomentaryPreview_) {
            SetTextColor(hdc, momentaryValValid_ ? theme_.accentText
                                                 : theme_.errorText);
        } else if (ctrl == lblRawCount_) {
            SetTextColor(hdc, rawPayloadValid_ ? theme_.mutedText
                                               : theme_.errorText);
        } else {
            SetTextColor(hdc, theme_.bodyText);
        }
        return reinterpret_cast<LRESULT>(cardBrush_);
    }

    LRESULT HandleCtlColorBtn(HDC hdc) {
        SetBkMode(hdc, OPAQUE);
        SetBkColor(hdc, theme_.cardBg);
        SetTextColor(hdc, theme_.bodyText);
        return reinterpret_cast<LRESULT>(cardBrush_);
    }

    LRESULT HandleCtlColorEdit(HDC hdc) {
        SetBkMode(hdc, OPAQUE);
        SetBkColor(hdc, theme_.cardBg);
        SetTextColor(hdc, theme_.titleText);
        return reinterpret_cast<LRESULT>(cardBrush_);
    }

    LRESULT HandleTabPanelMessage(HWND panel, UINT msg, WPARAM wParam,
                                  LPARAM lParam) {
        switch (msg) {
            case WM_ERASEBKGND:
                return 1;

            case WM_PAINT: {
                PAINTSTRUCT ps{};
                HDC hdc = BeginPaint(panel, &ps);
                RECT rc{};
                GetClientRect(panel, &rc);
                const int w = rc.right - rc.left;
                const int h = rc.bottom - rc.top;
                if (w > 0 && h > 0) {
                    HDC memDc = CreateCompatibleDC(hdc);
                    HBITMAP memBmp = CreateCompatibleBitmap(hdc, w, h);
                    if (memDc && memBmp) {
                        HGDIOBJ oldBmp = SelectObject(memDc, memBmp);
                        PaintTabPanel(panel, memDc);
                        BitBlt(hdc, ps.rcPaint.left, ps.rcPaint.top,
                               ps.rcPaint.right - ps.rcPaint.left,
                               ps.rcPaint.bottom - ps.rcPaint.top, memDc,
                               ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
                        SelectObject(memDc, oldBmp);
                    } else {
                        PaintTabPanel(panel, hdc);
                    }
                    if (memBmp) DeleteObject(memBmp);
                    if (memDc) DeleteDC(memDc);
                }
                EndPaint(panel, &ps);
                return 0;
            }

            case WM_SETCURSOR:
                if (panel == tabPanelVcp_ &&
                    (draggingSplitterVcp_ || LOWORD(lParam) == HTCLIENT)) {
                    POINT pt{};
                    GetCursorPos(&pt);
                    ScreenToClient(panel, &pt);
                    if (draggingSplitterVcp_ ||
                        PtInRect(&rcSplitterVcp_, pt)) {
                        SetCursor(LoadCursorW(
                            nullptr, reinterpret_cast<LPCWSTR>(IDC_SIZEWE)));
                        return TRUE;
                    }
                }
                break;

            case WM_MOUSEMOVE:
                if (panel == tabPanelVcp_) {
                    const int mx = static_cast<short>(LOWORD(lParam));
                    const int my = static_cast<short>(HIWORD(lParam));
                    POINT pt{mx, my};
                    if (draggingSplitterVcp_) {
                        const int splitterW = Scale(12);
                        const int minLeft = Scale(260);
                        const int minRight = Scale(440);
                        const int maxLeft =
                            std::max(minLeft, vcpPanelW_ - splitterW - minRight);
                        int desiredLeft =
                            std::clamp(mx - splitterW / 2, minLeft, maxLeft);
                        double newRatio =
                            static_cast<double>(desiredLeft) /
                            static_cast<double>(std::max(1, vcpPanelW_));
                        newRatio = std::clamp(newRatio, 0.22, 0.62);
                        if (std::fabs(newRatio - layout_.vcpLeftRatio) > 1e-4) {
                            layout_.vcpLeftRatio = newRatio;
                            LayoutVcpTab(vcpPanelW_, vcpPanelH_);
                            InvalidateRect(tabPanelVcp_, nullptr, FALSE);
                            UpdateWindow(tabPanelVcp_);
                        }
                        return 0;
                    }
                    bool over = PtInRect(&rcSplitterVcp_, pt) != FALSE;
                    if (over && !trackingMouseVcp_) {
                        TRACKMOUSEEVENT tme{};
                        tme.cbSize = sizeof(tme);
                        tme.dwFlags = TME_LEAVE;
                        tme.hwndTrack = panel;
                        if (TrackMouseEvent(&tme)) {
                            trackingMouseVcp_ = true;
                        }
                    }
                    if (over != hoverSplitterVcp_) {
                        hoverSplitterVcp_ = over;
                        InvalidateRect(panel, &rcSplitterVcp_, FALSE);
                    }
                }
                break;

            case WM_MOUSELEAVE:
                if (panel == tabPanelVcp_) {
                    trackingMouseVcp_ = false;
                    if (hoverSplitterVcp_) {
                        hoverSplitterVcp_ = false;
                        InvalidateRect(panel, &rcSplitterVcp_, FALSE);
                    }
                    return 0;
                }
                break;

            case WM_LBUTTONDOWN:
                if (panel == tabPanelVcp_) {
                    POINT pt{static_cast<short>(LOWORD(lParam)),
                             static_cast<short>(HIWORD(lParam))};
                    if (PtInRect(&rcSplitterVcp_, pt)) {
                        draggingSplitterVcp_ = true;
                        dragStartRatio_ = layout_.vcpLeftRatio;
                        SetCapture(panel);
                        SetCursor(LoadCursorW(
                            nullptr, reinterpret_cast<LPCWSTR>(IDC_SIZEWE)));
                        InvalidateRect(panel, &rcSplitterVcp_, FALSE);
                        return 0;
                    }
                }
                break;

            case WM_LBUTTONUP:
                if (panel == tabPanelVcp_ && draggingSplitterVcp_) {
                    draggingSplitterVcp_ = false;
                    if (GetCapture() == panel) ReleaseCapture();
                    SaveLayout();
                    InvalidateRect(panel, &rcSplitterVcp_, FALSE);
                    return 0;
                }
                break;

            case WM_CAPTURECHANGED:
                if (panel == tabPanelVcp_ && draggingSplitterVcp_) {
                    draggingSplitterVcp_ = false;
                    InvalidateRect(panel, &rcSplitterVcp_, FALSE);
                    return 0;
                }
                break;

            case WM_LBUTTONDBLCLK:
                if (panel == tabPanelVcp_) {
                    POINT pt{static_cast<short>(LOWORD(lParam)),
                             static_cast<short>(HIWORD(lParam))};
                    if (PtInRect(&rcSplitterVcp_, pt)) {
                        layout_.vcpLeftRatio =
                            ddc::layout::DefaultConfig().vcpLeftRatio;
                        LayoutVcpTab(vcpPanelW_, vcpPanelH_);
                        InvalidateRect(tabPanelVcp_, nullptr, FALSE);
                        UpdateWindow(tabPanelVcp_);
                        SaveLayout();
                        AppendLog("[版面] 已重設預設清單寬度比例。\n");
                        return 0;
                    }
                }
                break;

            case WM_DRAWITEM:
                if (HandleDrawItem(
                        reinterpret_cast<const DRAWITEMSTRUCT*>(lParam))) {
                    return TRUE;
                }
                break;

            case WM_CTLCOLORSTATIC:
                return HandleCtlColorStatic(reinterpret_cast<HDC>(wParam),
                                            reinterpret_cast<HWND>(lParam));

            case WM_CTLCOLORBTN:
                return HandleCtlColorBtn(reinterpret_cast<HDC>(wParam));

            case WM_CTLCOLOREDIT:
                return HandleCtlColorEdit(reinterpret_cast<HDC>(wParam));

            case WM_COMMAND:
            case WM_NOTIFY:
            case WM_HSCROLL:
                return SendMessageW(hwnd_, msg, wParam, lParam);

            default:
                break;
        }
        return DefWindowProcW(panel, msg, wParam, lParam);
    }

    // -----------------------------------------------------------------------
    // State helpers
    // -----------------------------------------------------------------------

    std::string SelectedBackendFilter() const {
        LRESULT sel = SendMessageW(cbBackend_, CB_GETCURSEL, 0, 0);
        constexpr size_t kCount =
            sizeof(kBackendChoices) / sizeof(kBackendChoices[0]);
        if (sel >= 0 && static_cast<size_t>(sel) < kCount) {
            return kBackendChoices[sel].filter;
        }
        return "auto";
    }

    int SelectedDisplayIndex() const {
        LRESULT sel = SendMessageW(cbDisplay_, CB_GETCURSEL, 0, 0);
        if (sel == CB_ERR || sel < 0 ||
            static_cast<size_t>(sel) >= displays_.size()) {
            return -1;
        }
        return static_cast<int>(sel);
    }

    int SelectedPresetIndex() const {
        if (!listPresets_) return -1;
        int sel = ListView_GetNextItem(listPresets_, -1, LVNI_SELECTED);
        if (sel < 0 || static_cast<size_t>(sel) >= presets_.size()) {
            return -1;
        }
        return sel;
    }

    void SelectPresetRow(int index) {
        if (!listPresets_ || presets_.empty()) return;
        if (index < 0) index = 0;
        if (static_cast<size_t>(index) >= presets_.size()) {
            index = static_cast<int>(presets_.size()) - 1;
        }
        LVITEMW st{};
        st.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
        st.state = LVIS_SELECTED | LVIS_FOCUSED;
        SendMessageW(listPresets_, LVM_SETITEMSTATE,
                     static_cast<WPARAM>(index), reinterpret_cast<LPARAM>(&st));
        SendMessageW(listPresets_, LVM_ENSUREVISIBLE,
                     static_cast<WPARAM>(index), FALSE);
    }

    void RefreshPresetListView(int selectIndex) {
        if (!listPresets_) return;
        updatingPresetList_ = true;
        SendMessageW(listPresets_, LVM_DELETEALLITEMS, 0, 0);

        auto setSubItem = [this](int row, int sub, const wchar_t* text) {
            LVITEMW subItem{};
            subItem.iSubItem = sub;
            subItem.pszText = const_cast<wchar_t*>(text);
            SendMessageW(listPresets_, LVM_SETITEMTEXTW,
                         static_cast<WPARAM>(row),
                         reinterpret_cast<LPARAM>(&subItem));
        };

        for (size_t i = 0; i < presets_.size(); ++i) {
            const vcp::VcpPreset& p = presets_[i];
            std::wstring codeW = Utf8ToWide(FormatHex2(p.code));
            std::wstring nameW = Utf8ToWide(p.name);
            const wchar_t* typeW = PresetTypeShortLabel(p.type);

            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = static_cast<int>(i);
            item.iSubItem = 0;
            item.pszText = const_cast<wchar_t*>(codeW.c_str());
            SendMessageW(listPresets_, LVM_INSERTITEMW, 0,
                         reinterpret_cast<LPARAM>(&item));

            setSubItem(static_cast<int>(i), 1, nameW.c_str());
            setSubItem(static_cast<int>(i), 2, typeW);
        }

        if (!presets_.empty() && selectIndex >= 0) {
            SelectPresetRow(selectIndex);
        }
        updatingPresetList_ = false;
        SyncPresetDetailPanel();
    }

    void ConfigureTrackRange(uint16_t minVal, uint16_t maxVal) {
        if (maxVal < minVal) maxVal = minVal;
        SendMessageW(trackPreset_, TBM_SETRANGEMIN, FALSE,
                     static_cast<LPARAM>(minVal));
        SendMessageW(trackPreset_, TBM_SETRANGEMAX, TRUE,
                     static_cast<LPARAM>(maxVal));
        int span = static_cast<int>(maxVal) - static_cast<int>(minVal);
        int freq = (span > 20) ? std::max(1, span / 10) : 1;
        SendMessageW(trackPreset_, TBM_SETTICFREQ, static_cast<WPARAM>(freq), 0);
    }

    void UpdateMomentaryPreview() {
        uint16_t val = 0;
        std::string raw = WideToUtf8(GetWindowTextStr(editPresetMomentaryVal_));
        if (ParseUint16DecOrHex(raw, val)) {
            momentaryValValid_ = true;
            momentaryParsedVal_ = val;
            std::string preview =
                "= " + FormatHex4(val) + " (" + std::to_string(val) + ")";
            SetWindowTextW(lblPresetMomentaryPreview_,
                           Utf8ToWide(preview).c_str());
        } else {
            momentaryValValid_ = false;
            SetWindowTextW(lblPresetMomentaryPreview_,
                           L"格式無效 (0~65535)");
        }
        InvalidateRect(lblPresetMomentaryPreview_, nullptr, TRUE);
        UpdateActionStates();
    }

    void SyncPresetDetailPanel() {
        auto show = [](HWND h, bool visible) {
            if (h) ShowWindow(h, visible ? SW_SHOW : SW_HIDE);
        };

        int idx = SelectedPresetIndex();
        if (idx < 0) {
            SetWindowTextW(lblPresetHeader_, L"請先於左側選擇一筆 VCP 指令");
            SetWindowTextW(lblPresetSubtitle_, L"");
            show(trackPreset_, false);
            show(editPresetVal_, false);
            show(cbPresetEnum_, false);
            show(lblPresetStatus_, false);
            show(lblPresetMomentaryLabel_, false);
            show(editPresetMomentaryVal_, false);
            show(lblPresetMomentaryPreview_, false);
            show(btnPresetMomentarySaveDefault_, false);
            show(btnPresetGet_, true);
            SetWindowTextW(btnPresetSet_, L"套用 (Set)");
            InvalidateRect(btnPresetSet_, nullptr, FALSE);
            UpdateActionStates();
            return;
        }

        const vcp::VcpPreset& p = presets_[static_cast<size_t>(idx)];
        std::string codeHex = FormatHex2(p.code);
        std::string hero = "VCP " + codeHex + "  " + p.name;
        SetWindowTextW(lblPresetHeader_, Utf8ToWide(hero).c_str());

        if (p.type == vcp::PresetType::kRange) {
            std::string sub = "數值範圍 " + std::to_string(p.minVal) + " ~ " +
                              std::to_string(p.maxVal);
            SetWindowTextW(lblPresetSubtitle_, Utf8ToWide(sub).c_str());

            show(trackPreset_, true);
            show(editPresetVal_, true);
            show(lblPresetStatus_, true);
            show(cbPresetEnum_, false);
            show(lblPresetMomentaryLabel_, false);
            show(editPresetMomentaryVal_, false);
            show(lblPresetMomentaryPreview_, false);
            show(btnPresetMomentarySaveDefault_, false);
            show(btnPresetGet_, true);
            SetWindowTextW(btnPresetSet_, L"套用 (Set)");

            syncingRangeControls_ = true;
            ConfigureTrackRange(p.minVal, p.maxVal);
            SendMessageW(trackPreset_, TBM_SETPOS, TRUE,
                         static_cast<LPARAM>(p.minVal));
            SetWindowTextW(editPresetVal_, std::to_wstring(p.minVal).c_str());
            syncingRangeControls_ = false;
            SetWindowTextW(lblPresetStatus_, L"目前值：-- / 最大值：--");
        } else if (p.type == vcp::PresetType::kEnum) {
            std::string sub =
                "離散選項 · 共 " + std::to_string(p.options.size()) + " 項";
            SetWindowTextW(lblPresetSubtitle_, Utf8ToWide(sub).c_str());

            show(trackPreset_, false);
            show(editPresetVal_, false);
            show(cbPresetEnum_, true);
            show(lblPresetStatus_, true);
            show(lblPresetMomentaryLabel_, false);
            show(editPresetMomentaryVal_, false);
            show(lblPresetMomentaryPreview_, false);
            show(btnPresetMomentarySaveDefault_, false);
            show(btnPresetGet_, true);
            SetWindowTextW(btnPresetSet_, L"套用 (Set)");

            SendMessageW(cbPresetEnum_, CB_RESETCONTENT, 0, 0);
            for (const auto& opt : p.options) {
                std::string text = opt.label + " (" + FormatHexVal(opt.value) +
                                   " / " + std::to_string(opt.value) + ")";
                std::wstring wtext = Utf8ToWide(text);
                SendMessageW(cbPresetEnum_, CB_ADDSTRING, 0,
                             reinterpret_cast<LPARAM>(wtext.c_str()));
            }
            if (!p.options.empty()) {
                SendMessageW(cbPresetEnum_, CB_SETCURSEL, 0, 0);
            }
            SetWindowTextW(lblPresetStatus_, L"目前值：--");
        } else {
            SetWindowTextW(lblPresetSubtitle_, L"單次觸發指令");

            show(trackPreset_, false);
            show(editPresetVal_, false);
            show(cbPresetEnum_, false);
            show(lblPresetStatus_, false);
            show(lblPresetMomentaryLabel_, true);
            show(editPresetMomentaryVal_, true);
            show(lblPresetMomentaryPreview_, true);
            show(btnPresetMomentarySaveDefault_, true);
            show(btnPresetGet_, false);
            SetWindowTextW(btnPresetSet_, L"執行觸發");

            syncingMomentaryControls_ = true;
            SetWindowTextW(editPresetMomentaryVal_,
                           std::to_wstring(p.triggerValue).c_str());
            syncingMomentaryControls_ = false;
            UpdateMomentaryPreview();
        }

        InvalidateRect(btnPresetSet_, nullptr, FALSE);
        UpdateActionStates();
    }

    void ResetPresetReadoutStatus() {
        int idx = SelectedPresetIndex();
        if (idx < 0) return;
        const vcp::VcpPreset& p = presets_[static_cast<size_t>(idx)];
        if (p.type == vcp::PresetType::kRange) {
            SetWindowTextW(lblPresetStatus_, L"目前值：-- / 最大值：--");
        } else if (p.type == vcp::PresetType::kEnum) {
            SetWindowTextW(lblPresetStatus_, L"目前值：--");
        }
    }

    void UpdateActionStates() {
        const int dispIdx = SelectedDisplayIndex();
        const bool hasDisplay = (dispIdx >= 0);
        const bool supported =
            hasDisplay && displays_[static_cast<size_t>(dispIdx)].supported;
        const int presetIdx = SelectedPresetIndex();
        const bool hasPreset = (presetIdx >= 0);
        const bool isMomentary =
            hasPreset &&
            presets_[static_cast<size_t>(presetIdx)].type ==
                vcp::PresetType::kMomentary;

        const bool canDdc = !busy_ && hasDisplay && supported;
        const bool canEdid = !busy_ && hasDisplay;
        const bool canCrud = !busy_;

        EnableWindow(cbBackend_, !busy_);
        EnableWindow(btnRefresh_, !busy_);
        EnableWindow(cbDisplay_, !busy_ && hasDisplay);

        // Preset CRUD stays enabled when !busy_ regardless of display support
        EnableWindow(btnPresetAdd_, canCrud);
        EnableWindow(btnPresetEdit_, canCrud && hasPreset);
        EnableWindow(btnPresetDelete_, canCrud && hasPreset);
        EnableWindow(btnPresetReload_, canCrud);

        // Selected preset controls
        EnableWindow(editPresetMomentaryVal_, !busy_ && hasPreset);
        EnableWindow(btnPresetMomentarySaveDefault_,
                     !busy_ && hasPreset && momentaryValValid_);
        EnableWindow(btnPresetGet_, canDdc && hasPreset);
        EnableWindow(btnPresetSet_,
                     canDdc && hasPreset && (!isMomentary || momentaryValValid_));

        // Ad-hoc VCP & Caps
        EnableWindow(btnAdhocGet_, canDdc);
        EnableWindow(btnAdhocSet_, canDdc);
        EnableWindow(btnCaps_, canDdc);

        // EDID tools remain available even for unsupported displays
        EnableWindow(btnEdidDecode_, canEdid);
        EnableWindow(btnEdidDump_, canEdid);

        // Raw tab
        EnableWindow(btnRawSend_, canDdc && rawPayloadValid_);

        UpdateDisplayStatus();
    }

    void SetBusy(bool busy) {
        busy_ = busy;
        UpdateActionStates();
    }

    void UpdateDisplayStatus() {
        if (busy_) {
            statusTone_ = StatusTone::kBusy;
            SetWindowTextW(lblStatus_, L"執行中...");
            InvalidateRect(lblStatus_, nullptr, TRUE);
            return;
        }
        int idx = SelectedDisplayIndex();
        if (idx < 0) {
            statusTone_ = StatusTone::kError;
            SetWindowTextW(lblStatus_, L"未偵測到可用螢幕");
            InvalidateRect(lblStatus_, nullptr, TRUE);
            return;
        }
        const DisplayInfo& d = displays_[static_cast<size_t>(idx)];
        if (!d.supported) {
            statusTone_ = StatusTone::kWarn;
            SetWindowTextW(
                lblStatus_,
                L"此螢幕不在支援清單內，僅可使用 EDID 功能");
        } else if (d.writeNeedsAdmin) {
            statusTone_ = StatusTone::kWarn;
            SetWindowTextW(
                lblStatus_,
                L"注意：此後端寫入需要系統管理員權限（就緒：支援 DDC/CI）");
        } else if (d.isWindowsBackend) {
            statusTone_ = StatusTone::kReady;
            SetWindowTextW(
                lblStatus_,
                L"就緒：支援 DDC/CI（Windows API 後端僅支援 VCP 與 Capabilities）");
        } else {
            statusTone_ = StatusTone::kReady;
            SetWindowTextW(lblStatus_, L"就緒：支援 DDC/CI");
        }
        InvalidateRect(lblStatus_, nullptr, TRUE);
    }

    bool BuildSessionOptions(ddc::SessionOptions& out) {
        ddc::SessionOptions opts;

        uint8_t i2cAddr = ddcci::kAddrDdcCi;
        if (!ParseHexByte(WideToUtf8(GetWindowTextStr(editRawI2c_)), i2cAddr)) {
            MessageBoxW(
                hwnd_,
                L"I2C 位址格式無效，請在「Raw DDC/CI 指令」分頁輸入 00 至 FF 之間的十六進位數值（預設 6E）。",
                L"傳輸參數錯誤", MB_OK | MB_ICONWARNING);
            return false;
        }

        unsigned delayMs = ddcci::kDelayAfterWriteMs;
        if (!ParseDecimalUnsigned(WideToUtf8(GetWindowTextStr(editRawDelay_)),
                                  10000u, delayMs)) {
            MessageBoxW(
                hwnd_,
                L"寫讀延遲無效，請輸入 0 至 10000 之間的整數毫秒值（預設 50）。",
                L"傳輸參數錯誤", MB_OK | MB_ICONWARNING);
            return false;
        }

        opts.i2cAddr = i2cAddr;
        opts.delayMs = delayMs;
        opts.lenientChecksum =
            (SendMessageW(chkRawLenient_, BM_GETCHECK, 0, 0) == BST_CHECKED);
        opts.verbose =
            (SendMessageW(chkRawVerbose_, BM_GETCHECK, 0, 0) == BST_CHECKED);
        out = opts;
        return true;
    }

    void UpdateRawPreview() {
        std::string text = TrimAscii(WideToUtf8(GetWindowTextStr(editRawPayload_)));
        if (text.empty()) {
            rawPayloadValid_ = false;
            rawParsedPayload_.clear();
            SetWindowTextW(lblRawCount_,
                           L"Payload 長度：0 / 120 bytes（請輸入十六進位位元組）");
            SetWindowTextW(editRawPreview_, L"（尚未輸入 Payload）");
            InvalidateRect(lblRawCount_, nullptr, TRUE);
            InvalidateRect(editRawPreview_, nullptr, TRUE);
            UpdateActionStates();
            return;
        }

        std::vector<uint8_t> parsed;
        std::string parseErr;
        if (!ddcci::ParseHexBytes({text}, parsed, parseErr)) {
            rawPayloadValid_ = false;
            rawParsedPayload_.clear();
            SetWindowTextW(lblRawCount_,
                           Utf8ToWide("格式錯誤：" + parseErr).c_str());
            SetWindowTextW(editRawPreview_, L"無效的十六進位輸入");
            InvalidateRect(lblRawCount_, nullptr, TRUE);
            InvalidateRect(editRawPreview_, nullptr, TRUE);
            UpdateActionStates();
            return;
        }

        std::vector<uint8_t> frame;
        std::string frameErr;
        if (!ddcci::BuildFrame(parsed, frame, frameErr)) {
            rawPayloadValid_ = false;
            rawParsedPayload_.clear();
            std::string countMsg =
                "Payload 長度：" + std::to_string(parsed.size()) + " / " +
                std::to_string(ddcci::kMaxPayload) + " bytes（" + frameErr +
                "）";
            SetWindowTextW(lblRawCount_, Utf8ToWide(countMsg).c_str());
            SetWindowTextW(editRawPreview_, Utf8ToWide(frameErr).c_str());
            InvalidateRect(lblRawCount_, nullptr, TRUE);
            InvalidateRect(editRawPreview_, nullptr, TRUE);
            UpdateActionStates();
            return;
        }

        rawPayloadValid_ = true;
        rawParsedPayload_ = std::move(parsed);
        std::string countMsg = "Payload 長度：" +
                               std::to_string(rawParsedPayload_.size()) +
                               " / " + std::to_string(ddcci::kMaxPayload) +
                               " bytes";
        SetWindowTextW(lblRawCount_, Utf8ToWide(countMsg).c_str());
        SetWindowTextW(editRawPreview_, Utf8ToWide(ddcci::ToHex(frame)).c_str());
        InvalidateRect(lblRawCount_, nullptr, TRUE);
        InvalidateRect(editRawPreview_, nullptr, TRUE);
        UpdateActionStates();
    }

    void OnRawTemplateChanged() {
        LRESULT sel = SendMessageW(cbRawTemplate_, CB_GETCURSEL, 0, 0);
        constexpr size_t kCount =
            sizeof(kRawTemplates) / sizeof(kRawTemplates[0]);
        if (sel <= 0 || static_cast<size_t>(sel) >= kCount) return;

        const RawTemplate& tpl = kRawTemplates[sel];
        SetWindowTextW(editRawPayload_, tpl.payload);
        SendMessageW(chkRawRead_, BM_SETCHECK,
                     tpl.readReply ? BST_CHECKED : BST_UNCHECKED, 0);
        UpdateRawPreview();
    }

    // -----------------------------------------------------------------------
    // Preset CRUD & Momentary save-default handlers
    // -----------------------------------------------------------------------

    void OnPresetAdd() {
        if (busy_) return;
        vcp::VcpPreset preset;
        if (!ShowPresetDialog(hwnd_, hInst_, dpi_, theme_, uiFont_, uiBoldFont_,
                              monoFont_, false, preset)) {
            return;
        }

        std::vector<vcp::VcpPreset> next = presets_;
        next.push_back(preset);

        std::string err;
        if (!vcp::SavePresetsAtomic(presetsPath_, next, err)) {
            MessageBoxW(hwnd_, Utf8ToWide("無法儲存預設檔：" + err).c_str(),
                        L"儲存失敗", MB_OK | MB_ICONERROR);
            return;
        }

        presets_ = std::move(next);
        int newIdx = static_cast<int>(presets_.size()) - 1;
        RefreshPresetListView(newIdx);
        AppendLog("[預設檔] 已新增 VCP " + FormatHex2(preset.code) + " " +
                  preset.name + " 並儲存至 " + presetsPath_ + "\n");
    }

    void OnPresetEdit() {
        if (busy_) return;
        int idx = SelectedPresetIndex();
        if (idx < 0) return;

        vcp::VcpPreset edited = presets_[static_cast<size_t>(idx)];
        if (!ShowPresetDialog(hwnd_, hInst_, dpi_, theme_, uiFont_, uiBoldFont_,
                              monoFont_, true, edited)) {
            return;
        }

        std::vector<vcp::VcpPreset> next = presets_;
        next[static_cast<size_t>(idx)] = edited;

        std::string err;
        if (!vcp::SavePresetsAtomic(presetsPath_, next, err)) {
            MessageBoxW(hwnd_, Utf8ToWide("無法儲存預設檔：" + err).c_str(),
                        L"儲存失敗", MB_OK | MB_ICONERROR);
            return;
        }

        presets_ = std::move(next);
        RefreshPresetListView(idx);
        AppendLog("[預設檔] 已更新 VCP " + FormatHex2(edited.code) + " " +
                  edited.name + " 並儲存至 " + presetsPath_ + "\n");
    }

    void OnPresetDelete() {
        if (busy_) return;
        int idx = SelectedPresetIndex();
        if (idx < 0) return;

        const vcp::VcpPreset& target = presets_[static_cast<size_t>(idx)];
        std::wstring prompt = Utf8ToWide(
            "確定要刪除 VCP " + FormatHex2(target.code) + "「" + target.name +
            "」嗎？");
        if (MessageBoxW(hwnd_, prompt.c_str(), L"確認刪除預設指令",
                        MB_YESNO | MB_ICONQUESTION) != IDYES) {
            return;
        }

        std::vector<vcp::VcpPreset> next = presets_;
        std::string deletedLabel = FormatHex2(target.code) + " " + target.name;
        next.erase(next.begin() + idx);

        std::string err;
        if (!vcp::SavePresetsAtomic(presetsPath_, next, err)) {
            MessageBoxW(hwnd_, Utf8ToWide("無法儲存預設檔：" + err).c_str(),
                        L"儲存失敗", MB_OK | MB_ICONERROR);
            return;
        }

        presets_ = std::move(next);
        int nextSel =
            presets_.empty()
                ? -1
                : std::min(idx, static_cast<int>(presets_.size()) - 1);
        RefreshPresetListView(nextSel);
        AppendLog("[預設檔] 已刪除 VCP " + deletedLabel + " 並儲存至 " +
                  presetsPath_ + "\n");
    }

    void OnPresetReload() {
        if (busy_) return;
        vcp::LoadResult res = vcp::LoadOrInitPresets(presetsPath_);
        LogPresetLoadResult(res);
        presets_ = std::move(res.presets);
        RefreshPresetListView(presets_.empty() ? -1 : 0);
    }

    void OnPresetMomentarySaveDefault() {
        if (busy_) return;
        int idx = SelectedPresetIndex();
        if (idx < 0) return;

        const vcp::VcpPreset& cur = presets_[static_cast<size_t>(idx)];
        if (cur.type != vcp::PresetType::kMomentary) return;

        uint16_t value = 0;
        if (!ParseUint16DecOrHex(
                WideToUtf8(GetWindowTextStr(editPresetMomentaryVal_)), value)) {
            MessageBoxW(
                hwnd_,
                L"觸發數值無效，請輸入 0 至 65535 的十進位或 0x 十六進位數值。",
                L"輸入錯誤", MB_OK | MB_ICONWARNING);
            SetFocus(editPresetMomentaryVal_);
            return;
        }

        std::vector<vcp::VcpPreset> next = presets_;
        next[static_cast<size_t>(idx)].triggerValue = value;

        std::string err;
        if (!vcp::SavePresetsAtomic(presetsPath_, next, err)) {
            MessageBoxW(hwnd_, Utf8ToWide("無法儲存預設檔：" + err).c_str(),
                        L"儲存失敗", MB_OK | MB_ICONERROR);
            return;
        }

        presets_ = std::move(next);
        AppendLog("[預設檔] 已更新 VCP " + FormatHex2(cur.code) +
                  " 觸發預設值為 " + std::to_string(value) + " (" +
                  FormatHex4(value) + ")\n");
    }

    // -----------------------------------------------------------------------
    // DDC/CI & EDID command dispatchers
    // -----------------------------------------------------------------------

    void StartEnumerate(const std::string& backendFilter) {
        if (busy_) return;
        SetBusy(true);
        AppendLog("[掃描] 正在初始化後端 (" + backendFilter + ") 並掃描螢幕...\n");

        WorkerJob job;
        job.kind = JobKind::kEnumerate;
        job.backendFilter = backendFilter;
        worker_.Enqueue(std::move(job));
    }

    void OnPresetGet() {
        if (busy_) return;
        int dispIdx = SelectedDisplayIndex();
        int presetIdx = SelectedPresetIndex();
        if (dispIdx < 0 || presetIdx < 0) return;

        ddc::SessionOptions opts;
        if (!BuildSessionOptions(opts)) return;

        const vcp::VcpPreset& p = presets_[static_cast<size_t>(presetIdx)];
        SetBusy(true);
        AppendLog("[VCP] 讀取 " + FormatHex2(p.code) + "（" + p.name + "）...\n");

        WorkerJob job;
        job.kind = JobKind::kGetVcp;
        job.displayIdx = static_cast<size_t>(dispIdx);
        job.vcpCode = p.code;
        job.sessionOpts = opts;
        job.requestTag = kTagPresetGet;
        worker_.Enqueue(std::move(job));
    }

    void OnPresetSet() {
        if (busy_) return;
        int dispIdx = SelectedDisplayIndex();
        int presetIdx = SelectedPresetIndex();
        if (dispIdx < 0 || presetIdx < 0) return;

        const vcp::VcpPreset& p = presets_[static_cast<size_t>(presetIdx)];
        uint16_t value = 0;

        if (p.type == vcp::PresetType::kRange) {
            if (!ParseUint16DecOrHex(WideToUtf8(GetWindowTextStr(editPresetVal_)),
                                     value)) {
                MessageBoxW(
                    hwnd_,
                    L"請輸入有效的 0 至 65535 數值（支援十進位或 0x 十六進位）。",
                    L"輸入錯誤", MB_OK | MB_ICONWARNING);
                SetFocus(editPresetVal_);
                return;
            }
        } else if (p.type == vcp::PresetType::kEnum) {
            LRESULT sel = SendMessageW(cbPresetEnum_, CB_GETCURSEL, 0, 0);
            if (sel < 0 || static_cast<size_t>(sel) >= p.options.size()) {
                MessageBoxW(hwnd_, L"請先選擇一個有效選項。", L"輸入錯誤",
                            MB_OK | MB_ICONWARNING);
                return;
            }
            value = p.options[static_cast<size_t>(sel)].value;
        } else {
            if (!ParseUint16DecOrHex(
                    WideToUtf8(GetWindowTextStr(editPresetMomentaryVal_)),
                    value)) {
                MessageBoxW(
                    hwnd_,
                    L"觸發數值無效，請輸入 0 至 65535 的十進位或 0x 十六進位數值。",
                    L"輸入錯誤", MB_OK | MB_ICONWARNING);
                SetFocus(editPresetMomentaryVal_);
                return;
            }
            std::wstring msg = Utf8ToWide(
                "確定要對 VCP " + FormatHex2(p.code) + "「" + p.name +
                "」送出數值 " + std::to_string(value) + " (" +
                FormatHex4(value) + ") 嗎？");
            if (MessageBoxW(hwnd_, msg.c_str(), L"確認執行觸發指令",
                            MB_YESNO | MB_ICONQUESTION) != IDYES) {
                return;
            }
        }

        ddc::SessionOptions opts;
        if (!BuildSessionOptions(opts)) return;
        const bool saveAfter =
            (SendMessageW(chkSaveAfterSet_, BM_GETCHECK, 0, 0) == BST_CHECKED);

        SetBusy(true);
        AppendLog("[VCP] 設定 " + FormatHex2(p.code) + "（" + p.name + "）= " +
                  std::to_string(value) + " (" + FormatHexVal(value) + ")" +
                  (saveAfter ? " [+儲存]" : "") + "...\n");

        WorkerJob job;
        job.kind = JobKind::kSetVcp;
        job.displayIdx = static_cast<size_t>(dispIdx);
        job.vcpCode = p.code;
        job.vcpValue = value;
        job.saveAfterSet = saveAfter;
        job.sessionOpts = opts;
        worker_.Enqueue(std::move(job));
    }

    void OnAdhocGet() {
        if (busy_) return;
        int dispIdx = SelectedDisplayIndex();
        if (dispIdx < 0) return;

        uint8_t code = 0;
        if (!ParseHexByte(WideToUtf8(GetWindowTextStr(editAdhocCode_)), code)) {
            MessageBoxW(hwnd_,
                        L"VCP 代碼格式無效，請輸入 00 至 FF 之間的十六進位數值。",
                        L"輸入錯誤", MB_OK | MB_ICONWARNING);
            SetFocus(editAdhocCode_);
            return;
        }

        ddc::SessionOptions opts;
        if (!BuildSessionOptions(opts)) return;

        SetBusy(true);
        AppendLog("[VCP] 讀取自訂代碼 " + FormatHex2(code) + "...\n");

        WorkerJob job;
        job.kind = JobKind::kGetVcp;
        job.displayIdx = static_cast<size_t>(dispIdx);
        job.vcpCode = code;
        job.sessionOpts = opts;
        job.requestTag = kTagAdhocGet;
        worker_.Enqueue(std::move(job));
    }

    void OnAdhocSet() {
        if (busy_) return;
        int dispIdx = SelectedDisplayIndex();
        if (dispIdx < 0) return;

        uint8_t code = 0;
        if (!ParseHexByte(WideToUtf8(GetWindowTextStr(editAdhocCode_)), code)) {
            MessageBoxW(hwnd_,
                        L"VCP 代碼格式無效，請輸入 00 至 FF 之間的十六進位數值。",
                        L"輸入錯誤", MB_OK | MB_ICONWARNING);
            SetFocus(editAdhocCode_);
            return;
        }

        uint16_t value = 0;
        if (!ParseUint16DecOrHex(WideToUtf8(GetWindowTextStr(editAdhocVal_)),
                                 value)) {
            MessageBoxW(
                hwnd_,
                L"數值無效，請輸入 0 至 65535 的十進位或 0x 十六進位數值。",
                L"輸入錯誤", MB_OK | MB_ICONWARNING);
            SetFocus(editAdhocVal_);
            return;
        }

        ddc::SessionOptions opts;
        if (!BuildSessionOptions(opts)) return;
        const bool saveAfter =
            (SendMessageW(chkSaveAfterSet_, BM_GETCHECK, 0, 0) == BST_CHECKED);

        SetBusy(true);
        AppendLog("[VCP] 寫入自訂代碼 " + FormatHex2(code) + " = " +
                  std::to_string(value) + " (" + FormatHexVal(value) + ")" +
                  (saveAfter ? " [+儲存]" : "") + "...\n");

        WorkerJob job;
        job.kind = JobKind::kSetVcp;
        job.displayIdx = static_cast<size_t>(dispIdx);
        job.vcpCode = code;
        job.vcpValue = value;
        job.saveAfterSet = saveAfter;
        job.sessionOpts = opts;
        worker_.Enqueue(std::move(job));
    }

    void OnGetCaps() {
        if (busy_) return;
        int dispIdx = SelectedDisplayIndex();
        if (dispIdx < 0) return;

        ddc::SessionOptions opts;
        if (!BuildSessionOptions(opts)) return;

        SetBusy(true);
        AppendLog("[Capabilities] 正在讀取螢幕 Capabilities 字串...\n");

        WorkerJob job;
        job.kind = JobKind::kGetCaps;
        job.displayIdx = static_cast<size_t>(dispIdx);
        job.sessionOpts = opts;
        worker_.Enqueue(std::move(job));
    }

    void OnDecodeEdid() {
        if (busy_) return;
        int dispIdx = SelectedDisplayIndex();
        if (dispIdx < 0) return;

        SetBusy(true);
        AppendLog("[EDID] 正在解碼 EDID...\n");

        WorkerJob job;
        job.kind = JobKind::kDecodeEdid;
        job.displayIdx = static_cast<size_t>(dispIdx);
        worker_.Enqueue(std::move(job));
    }

    void OnDumpEdid() {
        if (busy_) return;
        int dispIdx = SelectedDisplayIndex();
        if (dispIdx < 0) return;

        const DisplayInfo& d = displays_[static_cast<size_t>(dispIdx)];
        ddc::Display tmp;
        tmp.backendName = d.backendName;
        tmp.pnpId = d.pnpId;
        std::wstring defaultName =
            Utf8ToWide(ddc::Engine::DefaultEdidFilename(d.index, tmp));

        wchar_t fileBuf[1024]{};
        size_t copyLen = std::min(defaultName.size(),
                                  (sizeof(fileBuf) / sizeof(fileBuf[0])) - 1);
        if (copyLen > 0) {
            std::memcpy(fileBuf, defaultName.data(), copyLen * sizeof(wchar_t));
        }

        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = hwnd_;
        ofn.lpstrFilter = L"EDID Binary (*.bin)\0*.bin\0All Files (*.*)\0*.*\0";
        ofn.lpstrFile = fileBuf;
        ofn.nMaxFile = static_cast<DWORD>(sizeof(fileBuf) / sizeof(fileBuf[0]));
        ofn.lpstrTitle = L"匯出 EDID 檔案";
        ofn.lpstrDefExt = L"bin";
        ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

        if (!GetSaveFileNameW(&ofn)) {
            return;
        }

        std::string dumpPath = WideToUtf8(fileBuf);
        SetBusy(true);
        AppendLog("[EDID] 正在匯出 EDID 至：" + dumpPath + "...\n");

        WorkerJob job;
        job.kind = JobKind::kDumpEdid;
        job.displayIdx = static_cast<size_t>(dispIdx);
        job.dumpPath = std::move(dumpPath);
        worker_.Enqueue(std::move(job));
    }

    void OnSendRaw() {
        if (busy_) return;
        int dispIdx = SelectedDisplayIndex();
        if (dispIdx < 0) return;

        if (!rawPayloadValid_ || rawParsedPayload_.empty()) {
            MessageBoxW(hwnd_, L"請先輸入有效的十六進位 Raw Payload。",
                        L"輸入錯誤", MB_OK | MB_ICONWARNING);
            return;
        }

        ddc::SessionOptions opts;
        if (!BuildSessionOptions(opts)) return;
        const bool readReply =
            (SendMessageW(chkRawRead_, BM_GETCHECK, 0, 0) == BST_CHECKED);

        SetBusy(true);
        AppendLog("[Raw] 送出 Payload (" +
                  std::to_string(rawParsedPayload_.size()) + " bytes)：" +
                  ddcci::ToHex(rawParsedPayload_) +
                  (readReply ? "（讀取回覆）" : "") + "...\n");

        WorkerJob job;
        job.kind = JobKind::kSendRaw;
        job.displayIdx = static_cast<size_t>(dispIdx);
        job.rawPayload = rawParsedPayload_;
        job.readReply = readReply;
        job.sessionOpts = opts;
        worker_.Enqueue(std::move(job));
    }

    // -----------------------------------------------------------------------
    // Worker reply handlers
    // -----------------------------------------------------------------------

    void LogWireLines(const std::vector<std::string>& lines) {
        for (const auto& line : lines) {
            AppendLog("  " + line + "\n");
        }
    }

    void OnJobDone(std::unique_ptr<WorkerReply> reply) {
        if (!reply) return;

        switch (reply->kind) {
            case JobKind::kEnumerate:
                HandleEnumerateReply(*reply);
                break;
            case JobKind::kGetVcp:
                HandleGetVcpReply(*reply);
                break;
            case JobKind::kSetVcp:
                HandleSetVcpReply(*reply);
                break;
            case JobKind::kGetCaps:
                HandleGetCapsReply(*reply);
                break;
            case JobKind::kSendRaw:
                HandleSendRawReply(*reply);
                break;
            case JobKind::kDecodeEdid:
                HandleDecodeEdidReply(*reply);
                break;
            case JobKind::kDumpEdid:
                HandleDumpEdidReply(*reply);
                break;
            case JobKind::kShutdown:
                break;
        }

        SetBusy(false);
    }

    void HandleEnumerateReply(const WorkerReply& reply) {
        for (const auto& line : reply.initReport.backendLogs) {
            AppendLog("  " + line + "\n");
        }
        if (!reply.initReport.error.empty()) {
            AppendLog("[錯誤] " + reply.initReport.error + "\n");
        }

        displays_ = reply.displays;
        SendMessageW(cbDisplay_, CB_RESETCONTENT, 0, 0);

        int firstSupported = -1;
        for (size_t i = 0; i < displays_.size(); ++i) {
            const DisplayInfo& d = displays_[i];
            std::string label = d.ComboLabel();
            std::wstring wlabel = Utf8ToWide(label);
            SendMessageW(cbDisplay_, CB_ADDSTRING, 0,
                         reinterpret_cast<LPARAM>(wlabel.c_str()));
            AppendLog("  " + label + "\n");
            if (!d.edidOk && !d.edidError.empty()) {
                AppendLog("    EDID 無法讀取：" + d.edidError + "\n");
            }
            if (firstSupported < 0 && d.supported) {
                firstSupported = static_cast<int>(i);
            }
        }

        if (displays_.empty()) {
            AppendLog("[掃描] 未偵測到任何螢幕。\n");
        } else {
            int selectIdx = (firstSupported >= 0) ? firstSupported : 0;
            SendMessageW(cbDisplay_, CB_SETCURSEL,
                         static_cast<WPARAM>(selectIdx), 0);
            AppendLog("[掃描] 完成，共偵測到 " +
                      std::to_string(displays_.size()) + " 台螢幕。\n");
        }
        ResetPresetReadoutStatus();
    }

    void HandleGetVcpReply(const WorkerReply& reply) {
        const ddc::VcpResult& r = reply.vcpResult;
        LogWireLines(r.wireLog);
        if (!r.warning.empty()) {
            AppendLog("[警告] " + r.warning + "\n");
        }
        if (!r.ok) {
            AppendLog("[錯誤] 讀取 VCP " + FormatHex2(r.code) + " 失敗：" +
                      r.error + "\n");
            return;
        }
        if (!r.vcpSupported) {
            AppendLog("[VCP] " + FormatHex2(r.code) +
                      "：螢幕回報不支援此 VCP 代碼。\n");
        } else {
            AppendLog("[VCP] " + FormatHex2(r.code) + "：目前值 = " +
                      std::to_string(r.current) + " (" +
                      FormatHexVal(r.current) + ")，最大值 = " +
                      std::to_string(r.maximum) + " (" +
                      FormatHexVal(r.maximum) + ")，類型 = " +
                      std::to_string(static_cast<unsigned>(r.type)) + "\n");
        }

        if (reply.requestTag == kTagPresetGet) {
            int selIdx = SelectedPresetIndex();
            if (selIdx >= 0 &&
                presets_[static_cast<size_t>(selIdx)].code == r.code) {
                const vcp::VcpPreset& p = presets_[static_cast<size_t>(selIdx)];
                if (!r.vcpSupported) {
                    SetWindowTextW(lblPresetStatus_, L"目前值：螢幕回報不支援");
                } else if (p.type == vcp::PresetType::kRange) {
                    uint16_t effMin = std::min(p.minVal, r.current);
                    uint16_t effMax = (r.maximum > 0) ? r.maximum : p.maxVal;
                    if (effMax < r.current) effMax = r.current;
                    syncingRangeControls_ = true;
                    ConfigureTrackRange(effMin, effMax);
                    SendMessageW(trackPreset_, TBM_SETPOS, TRUE,
                                 static_cast<LPARAM>(r.current));
                    SetWindowTextW(editPresetVal_,
                                   std::to_wstring(r.current).c_str());
                    syncingRangeControls_ = false;

                    std::string status = "目前值：" +
                                         std::to_string(r.current) +
                                         " / 最大值：" +
                                         std::to_string(r.maximum);
                    SetWindowTextW(lblPresetStatus_, Utf8ToWide(status).c_str());
                } else if (p.type == vcp::PresetType::kEnum) {
                    std::string matchedLabel;
                    for (size_t i = 0; i < p.options.size(); ++i) {
                        if (p.options[i].value == r.current) {
                            SendMessageW(cbPresetEnum_, CB_SETCURSEL,
                                         static_cast<WPARAM>(i), 0);
                            matchedLabel = p.options[i].label;
                            break;
                        }
                    }
                    std::string status = "目前值：" +
                                         std::to_string(r.current) + " (" +
                                         FormatHexVal(r.current) + ")";
                    if (!matchedLabel.empty()) {
                        status += " - " + matchedLabel;
                    }
                    SetWindowTextW(lblPresetStatus_, Utf8ToWide(status).c_str());
                }
            }
        }
    }

    void HandleSetVcpReply(const WorkerReply& reply) {
        const ddc::SetVcpResult& r = reply.setVcpResult;
        LogWireLines(r.wireLog);
        if (!r.ok) {
            AppendLog("[錯誤] 設定 VCP " + FormatHex2(reply.vcpCode) + " 失敗：" +
                      r.error + "\n");
            return;
        }
        AppendLog("[VCP] " + FormatHex2(reply.vcpCode) + " 已設為 " +
                  std::to_string(reply.vcpValue) + " (" +
                  FormatHexVal(reply.vcpValue) + ")" +
                  (r.saved ? "（已送出儲存設定 0x0C）" : "") + "\n");
    }

    void HandleGetCapsReply(const WorkerReply& reply) {
        const ddc::TextResult& r = reply.textResult;
        LogWireLines(r.wireLog);
        if (!r.warning.empty()) {
            AppendLog("[警告] " + r.warning + "\n");
        }
        if (!r.ok) {
            AppendLog("[錯誤] 讀取 Capabilities 失敗：" + r.error + "\n");
            return;
        }
        AppendLog("[Capabilities]\n" + r.text + "\n");
    }

    void HandleSendRawReply(const WorkerReply& reply) {
        const ddc::RawResult& r = reply.rawResult;
        LogWireLines(r.wireLog);
        if (!r.warning.empty()) {
            AppendLog("[警告] " + r.warning + "\n");
        }
        if (!r.ok) {
            AppendLog("[錯誤] Raw 指令失敗：" + r.error + "\n");
            return;
        }
        AppendLog("[Raw] 已送出 Payload (" +
                  std::to_string(r.sentPayload.size()) + " bytes)：" +
                  ddcci::ToHex(r.sentPayload) + "\n");
        if (r.readAttempted) {
            AppendLog("[Raw] 收到回覆 Payload (" +
                      std::to_string(r.replyPayload.size()) + " bytes)：" +
                      ddcci::ToHex(r.replyPayload) + "\n");
        }
    }

    void HandleDecodeEdidReply(const WorkerReply& reply) {
        const ddc::TextResult& r = reply.textResult;
        if (!r.ok) {
            AppendLog("[錯誤] 解碼 EDID 失敗：" + r.error + "\n");
            return;
        }
        AppendLog("[EDID 解碼]\n" + r.text + "\n");
    }

    void HandleDumpEdidReply(const WorkerReply& reply) {
        const ddc::DumpEdidResult& r = reply.dumpEdidResult;
        if (!r.ok) {
            AppendLog("[錯誤] 匯出 EDID 失敗：" + r.error + "\n");
            return;
        }
        AppendLog("[EDID 匯出] 已寫入 " + std::to_string(r.bytesWritten) +
                  " bytes 至：" + r.path + "\n");
    }

    void SelectTab(int tabIndex) {
        if (tabIndex < 0 || tabIndex > 1) return;
        activeTab_ = tabIndex;
        ShowWindow(tabPanelVcp_, (activeTab_ == 0) ? SW_SHOW : SW_HIDE);
        ShowWindow(tabPanelRaw_, (activeTab_ == 1) ? SW_SHOW : SW_HIDE);
        InvalidateRect(btnTabVcp_, nullptr, FALSE);
        InvalidateRect(btnTabRaw_, nullptr, FALSE);
    }

    void AppendLog(const std::string& utf8Text) {
        if (!editLog_ || utf8Text.empty()) return;

        std::wstring wide = NormalizeCrLf(Utf8ToWide(utf8Text));
        if (wide.empty()) return;

        int existingLen = GetWindowTextLengthW(editLog_);
        if (existingLen > 0 &&
            static_cast<size_t>(existingLen) + wide.size() > kLogMaxChars) {
            int trimLen = std::max(
                0, existingLen - static_cast<int>(kLogTrimTarget));
            SendMessageW(editLog_, EM_SETSEL, 0, trimLen);
            SendMessageW(editLog_, EM_REPLACESEL, FALSE,
                         reinterpret_cast<LPARAM>(L""));
            existingLen = GetWindowTextLengthW(editLog_);
        }

        SendMessageW(editLog_, EM_SETSEL, static_cast<WPARAM>(existingLen),
                     static_cast<LPARAM>(existingLen));
        SendMessageW(editLog_, EM_REPLACESEL, FALSE,
                     reinterpret_cast<LPARAM>(wide.c_str()));
        SendMessageW(editLog_, EM_SCROLLCARET, 0, 0);
    }

    void CopyLogToClipboard() {
        if (!editLog_) return;
        int len = GetWindowTextLengthW(editLog_);
        std::wstring text(static_cast<size_t>(std::max(0, len)) + 1, L'\0');
        if (len > 0) {
            GetWindowTextW(editLog_, &text[0], len + 1);
        }

        if (!OpenClipboard(hwnd_)) return;
        EmptyClipboard();
        const size_t bytes = (static_cast<size_t>(std::max(0, len)) + 1) *
                             sizeof(wchar_t);
        HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (hMem) {
            void* dst = GlobalLock(hMem);
            if (dst) {
                std::memcpy(dst, text.c_str(), bytes);
                GlobalUnlock(hMem);
                if (!SetClipboardData(CF_UNICODETEXT, hMem)) {
                    GlobalFree(hMem);
                }
            } else {
                GlobalFree(hMem);
            }
        }
        CloseClipboard();
    }

    void ClearLog() {
        if (editLog_) {
            SetWindowTextW(editLog_, L"");
        }
    }

    void DrainPendingReplies() {
        MSG msg{};
        while (PeekMessageW(&msg, hwnd_, kWmAppJobDone, kWmAppJobDone,
                            PM_REMOVE)) {
            delete reinterpret_cast<WorkerReply*>(msg.lParam);
        }
    }

    LRESULT HandleListCustomDraw(NMLVCUSTOMDRAW* lvcd) {
        if (!lvcd || theme_.highContrast) return CDRF_DODEFAULT;

        switch (lvcd->nmcd.dwDrawStage) {
            case CDDS_PREPAINT:
                return CDRF_NOTIFYITEMDRAW;

            case CDDS_ITEMPREPAINT:
                return CDRF_NOTIFYSUBITEMDRAW;

            case CDDS_ITEMPREPAINT | CDDS_SUBITEM: {
                const int row = static_cast<int>(lvcd->nmcd.dwItemSpec);
                lvcd->clrTextBk =
                    (row % 2 == 1) ? theme_.rowAltBg : theme_.cardBg;
                if (lvcd->iSubItem == 0) {
                    if (monoFont_) SelectObject(lvcd->nmcd.hdc, monoFont_);
                    lvcd->clrText = theme_.accentText;
                    return CDRF_NEWFONT;
                }
                if (lvcd->iSubItem == 2) {
                    if (uiFont_) SelectObject(lvcd->nmcd.hdc, uiFont_);
                    lvcd->clrText = theme_.mutedText;
                    return CDRF_NEWFONT;
                }
                if (uiFont_) SelectObject(lvcd->nmcd.hdc, uiFont_);
                lvcd->clrText = theme_.titleText;
                return CDRF_NEWFONT;
            }

            default:
                return CDRF_DODEFAULT;
        }
    }

    LRESULT WndProc(UINT msg, WPARAM wParam, LPARAM lParam) {
        switch (msg) {
            case WM_CREATE:
                OnCreate();
                return 0;

            case WM_ERASEBKGND:
                return 1;

            case WM_PAINT: {
                PAINTSTRUCT ps{};
                HDC hdc = BeginPaint(hwnd_, &ps);
                RECT rc{};
                GetClientRect(hwnd_, &rc);
                const int w = rc.right - rc.left;
                const int h = rc.bottom - rc.top;
                if (w > 0 && h > 0) {
                    HDC memDc = CreateCompatibleDC(hdc);
                    HBITMAP memBmp = CreateCompatibleBitmap(hdc, w, h);
                    if (memDc && memBmp) {
                        HGDIOBJ oldBmp = SelectObject(memDc, memBmp);
                        PaintMainWindow(memDc);
                        BitBlt(hdc, ps.rcPaint.left, ps.rcPaint.top,
                               ps.rcPaint.right - ps.rcPaint.left,
                               ps.rcPaint.bottom - ps.rcPaint.top, memDc,
                               ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
                        SelectObject(memDc, oldBmp);
                    } else {
                        PaintMainWindow(hdc);
                    }
                    if (memBmp) DeleteObject(memBmp);
                    if (memDc) DeleteDC(memDc);
                }
                EndPaint(hwnd_, &ps);
                return 0;
            }

            case WM_SETCURSOR:
                if (draggingSplitterLog_ || LOWORD(lParam) == HTCLIENT) {
                    POINT pt{};
                    GetCursorPos(&pt);
                    ScreenToClient(hwnd_, &pt);
                    if (draggingSplitterLog_ ||
                        PtInRect(&rcSplitterLog_, pt)) {
                        SetCursor(LoadCursorW(
                            nullptr, reinterpret_cast<LPCWSTR>(IDC_SIZENS)));
                        return TRUE;
                    }
                }
                break;

            case WM_MOUSEMOVE: {
                const int mx = static_cast<short>(LOWORD(lParam));
                const int my = static_cast<short>(HIWORD(lParam));
                POINT pt{mx, my};
                if (draggingSplitterLog_) {
                    RECT cr{};
                    GetClientRect(hwnd_, &cr);
                    const int clientW = cr.right - cr.left;
                    const int clientH = cr.bottom - cr.top;
                    const int margin = Scale(14);
                    const int splitterH = Scale(12);
                    const int minWorkH = Scale(260);
                    const int minLogH = Scale(120);
                    const int availH = std::max(1, tabPanelAvailH_);
                    const int maxLogH =
                        std::max(minLogH, availH - splitterH - minWorkH);
                    int desiredLogH =
                        clientH - margin - (my + splitterH / 2);
                    desiredLogH = std::clamp(desiredLogH, minLogH, maxLogH);
                    double newRatio = static_cast<double>(desiredLogH) /
                                      static_cast<double>(availH);
                    newRatio = std::clamp(newRatio, 0.14, 0.68);
                    if (std::fabs(newRatio - layout_.logHeightRatio) > 1e-4) {
                        layout_.logHeightRatio = newRatio;
                        Layout(clientW, clientH);
                        UpdateWindow(hwnd_);
                    }
                    return 0;
                }
                bool over = PtInRect(&rcSplitterLog_, pt) != FALSE;
                if (over && !trackingMouseMain_) {
                    TRACKMOUSEEVENT tme{};
                    tme.cbSize = sizeof(tme);
                    tme.dwFlags = TME_LEAVE;
                    tme.hwndTrack = hwnd_;
                    if (TrackMouseEvent(&tme)) {
                        trackingMouseMain_ = true;
                    }
                }
                if (over != hoverSplitterLog_) {
                    hoverSplitterLog_ = over;
                    InvalidateRect(hwnd_, &rcSplitterLog_, FALSE);
                }
                break;
            }

            case WM_MOUSELEAVE:
                trackingMouseMain_ = false;
                if (hoverSplitterLog_) {
                    hoverSplitterLog_ = false;
                    InvalidateRect(hwnd_, &rcSplitterLog_, FALSE);
                }
                return 0;

            case WM_LBUTTONDOWN: {
                POINT pt{static_cast<short>(LOWORD(lParam)),
                         static_cast<short>(HIWORD(lParam))};
                if (PtInRect(&rcSplitterLog_, pt)) {
                    draggingSplitterLog_ = true;
                    dragStartRatio_ = layout_.logHeightRatio;
                    SetCapture(hwnd_);
                    SetCursor(LoadCursorW(
                        nullptr, reinterpret_cast<LPCWSTR>(IDC_SIZENS)));
                    InvalidateRect(hwnd_, &rcSplitterLog_, FALSE);
                    return 0;
                }
                break;
            }

            case WM_LBUTTONUP:
                if (draggingSplitterLog_) {
                    draggingSplitterLog_ = false;
                    if (GetCapture() == hwnd_) ReleaseCapture();
                    SaveLayout();
                    InvalidateRect(hwnd_, &rcSplitterLog_, FALSE);
                    return 0;
                }
                break;

            case WM_CAPTURECHANGED:
                if (draggingSplitterLog_) {
                    draggingSplitterLog_ = false;
                    InvalidateRect(hwnd_, &rcSplitterLog_, FALSE);
                    return 0;
                }
                break;

            case WM_LBUTTONDBLCLK: {
                POINT pt{static_cast<short>(LOWORD(lParam)),
                         static_cast<short>(HIWORD(lParam))};
                if (PtInRect(&rcSplitterLog_, pt)) {
                    layout_.logHeightRatio =
                        ddc::layout::DefaultConfig().logHeightRatio;
                    RECT cr{};
                    GetClientRect(hwnd_, &cr);
                    Layout(cr.right - cr.left, cr.bottom - cr.top);
                    UpdateWindow(hwnd_);
                    SaveLayout();
                    AppendLog("[版面] 已重設紀錄區高度比例。\n");
                    return 0;
                }
                break;
            }

            case WM_SYSCOLORCHANGE:
            case WM_SETTINGCHANGE:
                ReloadThemeBrushes();
                if (listPresets_) {
                    ListView_SetBkColor(listPresets_, theme_.cardBg);
                    ListView_SetTextBkColor(listPresets_, theme_.cardBg);
                    ListView_SetTextColor(listPresets_, theme_.titleText);
                }
                RedrawWindow(hwnd_, nullptr, nullptr,
                             RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
                return 0;

            case WM_DRAWITEM:
                if (HandleDrawItem(
                        reinterpret_cast<const DRAWITEMSTRUCT*>(lParam))) {
                    return TRUE;
                }
                break;

            case WM_CTLCOLORSTATIC:
                return HandleCtlColorStatic(reinterpret_cast<HDC>(wParam),
                                            reinterpret_cast<HWND>(lParam));

            case WM_CTLCOLORBTN:
                return HandleCtlColorBtn(reinterpret_cast<HDC>(wParam));

            case WM_CTLCOLOREDIT:
                return HandleCtlColorEdit(reinterpret_cast<HDC>(wParam));

            case WM_GETMINMAXINFO: {
                auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
                mmi->ptMinTrackSize.x = Scale(kMinWindowW);
                mmi->ptMinTrackSize.y = Scale(kMinWindowH);
                return 0;
            }

            case WM_SIZE:
                if (wParam != SIZE_MINIMIZED) {
                    Layout(LOWORD(lParam), HIWORD(lParam));
                }
                return 0;

            case WM_DPICHANGED: {
                dpi_ = HIWORD(wParam);
                CreateFonts();
                ApplyFonts();
                ApplyListRowHeight();
                const auto* suggested = reinterpret_cast<const RECT*>(lParam);
                if (suggested) {
                    SetWindowPos(hwnd_, nullptr, suggested->left,
                                 suggested->top,
                                 suggested->right - suggested->left,
                                 suggested->bottom - suggested->top,
                                 SWP_NOZORDER | SWP_NOACTIVATE);
                }
                RECT rc{};
                GetClientRect(hwnd_, &rc);
                Layout(rc.right - rc.left, rc.bottom - rc.top);
                return 0;
            }

            case WM_HSCROLL: {
                if (reinterpret_cast<HWND>(lParam) == trackPreset_ &&
                    !syncingRangeControls_) {
                    LRESULT pos = SendMessageW(trackPreset_, TBM_GETPOS, 0, 0);
                    syncingRangeControls_ = true;
                    SetWindowTextW(editPresetVal_, std::to_wstring(pos).c_str());
                    syncingRangeControls_ = false;
                    return 0;
                }
                break;
            }

            case WM_COMMAND: {
                const int id = LOWORD(wParam);
                const int code = HIWORD(wParam);
                if (id == kIdTabVcpBtn && code == BN_CLICKED) {
                    SelectTab(0);
                    return 0;
                }
                if (id == kIdTabRawBtn && code == BN_CLICKED) {
                    SelectTab(1);
                    return 0;
                }
                if (id == kIdResetLayoutBtn && code == BN_CLICKED) {
                    OnResetLayout();
                    return 0;
                }
                if (id == kIdRefreshBtn && code == BN_CLICKED) {
                    StartEnumerate(SelectedBackendFilter());
                    return 0;
                }
                if (id == kIdBackendCombo && code == CBN_SELCHANGE) {
                    StartEnumerate(SelectedBackendFilter());
                    return 0;
                }
                if (id == kIdDisplayCombo && code == CBN_SELCHANGE) {
                    ResetPresetReadoutStatus();
                    UpdateActionStates();
                    return 0;
                }
                if (id == kIdCopyLogBtn && code == BN_CLICKED) {
                    CopyLogToClipboard();
                    return 0;
                }
                if (id == kIdClearLogBtn && code == BN_CLICKED) {
                    ClearLog();
                    return 0;
                }
                if (id == kIdPresetAddBtn && code == BN_CLICKED) {
                    OnPresetAdd();
                    return 0;
                }
                if (id == kIdPresetEditBtn && code == BN_CLICKED) {
                    OnPresetEdit();
                    return 0;
                }
                if (id == kIdPresetDeleteBtn && code == BN_CLICKED) {
                    OnPresetDelete();
                    return 0;
                }
                if (id == kIdPresetReloadBtn && code == BN_CLICKED) {
                    OnPresetReload();
                    return 0;
                }
                if (id == kIdPresetValEdit && code == EN_CHANGE &&
                    !syncingRangeControls_) {
                    uint16_t val = 0;
                    if (ParseUint16DecOrHex(
                            WideToUtf8(GetWindowTextStr(editPresetVal_)), val)) {
                        LRESULT rMin =
                            SendMessageW(trackPreset_, TBM_GETRANGEMIN, 0, 0);
                        LRESULT rMax =
                            SendMessageW(trackPreset_, TBM_GETRANGEMAX, 0, 0);
                        LRESULT clamped = std::clamp<LRESULT>(
                            static_cast<LRESULT>(val), rMin, rMax);
                        syncingRangeControls_ = true;
                        SendMessageW(trackPreset_, TBM_SETPOS, TRUE, clamped);
                        syncingRangeControls_ = false;
                    }
                    return 0;
                }
                if (id == kIdPresetMomentaryEdit && code == EN_CHANGE &&
                    !syncingMomentaryControls_) {
                    UpdateMomentaryPreview();
                    return 0;
                }
                if (id == kIdPresetMomentarySaveDefaultBtn &&
                    code == BN_CLICKED) {
                    OnPresetMomentarySaveDefault();
                    return 0;
                }
                if (id == kIdPresetGetBtn && code == BN_CLICKED) {
                    OnPresetGet();
                    return 0;
                }
                if (id == kIdPresetSetBtn && code == BN_CLICKED) {
                    OnPresetSet();
                    return 0;
                }
                if (id == kIdAdhocGetBtn && code == BN_CLICKED) {
                    OnAdhocGet();
                    return 0;
                }
                if (id == kIdAdhocSetBtn && code == BN_CLICKED) {
                    OnAdhocSet();
                    return 0;
                }
                if (id == kIdCapsBtn && code == BN_CLICKED) {
                    OnGetCaps();
                    return 0;
                }
                if (id == kIdEdidDecodeBtn && code == BN_CLICKED) {
                    OnDecodeEdid();
                    return 0;
                }
                if (id == kIdEdidDumpBtn && code == BN_CLICKED) {
                    OnDumpEdid();
                    return 0;
                }
                if (id == kIdRawTemplateCombo && code == CBN_SELCHANGE) {
                    OnRawTemplateChanged();
                    return 0;
                }
                if (id == kIdRawPayloadEdit && code == EN_CHANGE) {
                    UpdateRawPreview();
                    return 0;
                }
                if (id == kIdRawSendBtn && code == BN_CLICKED) {
                    OnSendRaw();
                    return 0;
                }
                break;
            }

            case WM_NOTIFY: {
                auto* hdr = reinterpret_cast<NMHDR*>(lParam);
                if (hdr && listPresets_ &&
                    hdr->hwndFrom == ListView_GetHeader(listPresets_)) {
                    if (hdr->code == HDN_ITEMCHANGINGW ||
                        hdr->code == HDN_ITEMCHANGINGA) {
                        auto* nmh = reinterpret_cast<NMHEADERW*>(lParam);
                        const int minColPx = Scale(48);
                        if (nmh && nmh->pitem &&
                            (nmh->pitem->mask & HDI_WIDTH) &&
                            nmh->pitem->cxy < minColPx) {
                            nmh->pitem->cxy = minColPx;
                        }
                        return FALSE;
                    }
                    if (hdr->code == HDN_ENDTRACKW ||
                        hdr->code == HDN_ENDTRACKA) {
                        auto* nmh = reinterpret_cast<NMHEADERW*>(lParam);
                        const int minColPx = Scale(48);
                        int w0 = ListView_GetColumnWidth(listPresets_, 0);
                        int w1 = ListView_GetColumnWidth(listPresets_, 1);
                        int w2 = ListView_GetColumnWidth(listPresets_, 2);
                        if (nmh && nmh->pitem &&
                            (nmh->pitem->mask & HDI_WIDTH)) {
                            int clamped = std::max(minColPx, nmh->pitem->cxy);
                            nmh->pitem->cxy = clamped;
                            if (nmh->iItem == 0) w0 = clamped;
                            if (nmh->iItem == 1) w1 = clamped;
                            if (nmh->iItem == 2) w2 = clamped;
                        }
                        layout_.colCodeW = Unscale(std::max(minColPx, w0));
                        layout_.colNameW = Unscale(std::max(minColPx, w1));
                        layout_.colTypeW = Unscale(std::max(minColPx, w2));
                        layout_.customColWidths = true;
                        SaveLayout();
                        return FALSE;
                    }
                }
                if (hdr && hdr->idFrom == kIdPresetList) {
                    if (hdr->code == NM_CUSTOMDRAW) {
                        return HandleListCustomDraw(
                            reinterpret_cast<NMLVCUSTOMDRAW*>(lParam));
                    }
                    if (hdr->code == LVN_ITEMCHANGED && !updatingPresetList_) {
                        auto* lv = reinterpret_cast<NMLISTVIEW*>(lParam);
                        if ((lv->uChanged & LVIF_STATE) &&
                            ((lv->uNewState ^ lv->uOldState) & LVIS_SELECTED)) {
                            SyncPresetDetailPanel();
                        }
                        return 0;
                    }
                    if (hdr->code == NM_DBLCLK && !busy_) {
                        if (SelectedPresetIndex() >= 0) {
                            OnPresetEdit();
                        }
                        return 0;
                    }
                }
                break;
            }

            case kWmAppJobDone: {
                std::unique_ptr<WorkerReply> reply(
                    reinterpret_cast<WorkerReply*>(lParam));
                OnJobDone(std::move(reply));
                return 0;
            }

            case WM_CLOSE:
                if (!IsIconic(hwnd_) && !IsZoomed(hwnd_)) {
                    RECT wr{};
                    if (GetWindowRect(hwnd_, &wr)) {
                        layout_.windowW = Unscale(wr.right - wr.left);
                        layout_.windowH = Unscale(wr.bottom - wr.top);
                    }
                }
                SaveLayout();
                worker_.Stop();
                DestroyWindow(hwnd_);
                return 0;

            case WM_DESTROY:
                worker_.Stop();
                DrainPendingReplies();
                PostQuitMessage(0);
                return 0;

            default:
                break;
        }
        return DefWindowProcW(hwnd_, msg, wParam, lParam);
    }

    HINSTANCE hInst_ = nullptr;
    HWND hwnd_ = nullptr;
    UINT dpi_ = 96;

    // Theme & GDI resources
    ThemeColors theme_;
    HBRUSH canvasBrush_ = nullptr;
    HBRUSH cardBrush_ = nullptr;
    HBRUSH terminalBrush_ = nullptr;

    HFONT uiFont_ = nullptr;
    HFONT uiBoldFont_ = nullptr;
    HFONT heroFont_ = nullptr;
    HFONT monoFont_ = nullptr;
    HIMAGELIST listImgList_ = nullptr;

    // Painted card layout rects
    RECT rcCardDevice_{};
    RECT rcSplitterLog_{};
    RECT rcCardLog_{};
    RECT rcLogFrame_{};
    int tabBaselineY_ = 0;
    int tabPanelTop_ = 0;
    int tabPanelAvailH_ = 0;

    RECT rcCardPresetList_{};
    RECT rcSplitterVcp_{};
    RECT rcListFrame_{};
    RECT rcCardPresetAction_{};
    RECT rcCardAdhoc_{};
    RECT rcCardEdid_{};
    int vcpPanelW_ = 0;
    int vcpPanelH_ = 0;
    int vcpCardHdrH_ = 30;
    int rawCardHdrH_ = 32;

    RECT rcCardRawInput_{};
    RECT rcRawPreviewFrame_{};
    RECT rcCardRawParams_{};

    // Layout persistence & splitter interaction state
    std::string layoutPath_;
    ddc::layout::Config layout_ = ddc::layout::DefaultConfig();
    bool hoverSplitterLog_ = false;
    bool hoverSplitterVcp_ = false;
    bool trackingMouseMain_ = false;
    bool trackingMouseVcp_ = false;
    bool draggingSplitterLog_ = false;
    bool draggingSplitterVcp_ = false;
    double dragStartRatio_ = 0.0;

    // Top bar controls
    HWND lblBackend_ = nullptr;
    HWND cbBackend_ = nullptr;
    HWND btnRefresh_ = nullptr;
    HWND lblDisplay_ = nullptr;
    HWND cbDisplay_ = nullptr;
    HWND lblStatus_ = nullptr;
    StatusTone statusTone_ = StatusTone::kBusy;

    // Custom segmented tab controls
    HWND btnTabVcp_ = nullptr;
    HWND btnTabRaw_ = nullptr;
    HWND btnResetLayout_ = nullptr;
    HWND tabPanelVcp_ = nullptr;
    HWND tabPanelRaw_ = nullptr;
    int activeTab_ = 0;

    // Tab 0: Left preset list & CRUD
    HWND listPresets_ = nullptr;
    HWND btnPresetAdd_ = nullptr;
    HWND btnPresetEdit_ = nullptr;
    HWND btnPresetDelete_ = nullptr;
    HWND btnPresetReload_ = nullptr;

    // Tab 0: Right selected preset action pane
    HWND lblPresetHeader_ = nullptr;
    HWND lblPresetSubtitle_ = nullptr;
    HWND trackPreset_ = nullptr;
    HWND editPresetVal_ = nullptr;
    HWND cbPresetEnum_ = nullptr;
    HWND lblPresetStatus_ = nullptr;
    HWND lblPresetMomentaryLabel_ = nullptr;
    HWND editPresetMomentaryVal_ = nullptr;
    HWND lblPresetMomentaryPreview_ = nullptr;
    HWND btnPresetMomentarySaveDefault_ = nullptr;
    HWND chkSaveAfterSet_ = nullptr;
    HWND btnPresetGet_ = nullptr;
    HWND btnPresetSet_ = nullptr;

    // Tab 0: Right ad-hoc VCP read/write
    HWND lblAdhocCode_ = nullptr;
    HWND editAdhocCode_ = nullptr;
    HWND lblAdhocVal_ = nullptr;
    HWND editAdhocVal_ = nullptr;
    HWND btnAdhocGet_ = nullptr;
    HWND btnAdhocSet_ = nullptr;

    // Tab 0: Right display info & EDID tools
    HWND btnCaps_ = nullptr;
    HWND btnEdidDecode_ = nullptr;
    HWND btnEdidDump_ = nullptr;

    // Tab 1: Raw DDC/CI
    HWND lblRawTemplate_ = nullptr;
    HWND cbRawTemplate_ = nullptr;
    HWND lblRawPayload_ = nullptr;
    HWND editRawPayload_ = nullptr;
    HWND lblRawCount_ = nullptr;
    HWND lblRawPreview_ = nullptr;
    HWND editRawPreview_ = nullptr;

    HWND chkRawRead_ = nullptr;
    HWND chkRawLenient_ = nullptr;
    HWND chkRawVerbose_ = nullptr;
    HWND lblRawI2c_ = nullptr;
    HWND editRawI2c_ = nullptr;
    HWND lblRawDelay_ = nullptr;
    HWND editRawDelay_ = nullptr;
    HWND btnRawSend_ = nullptr;

    // Bottom log controls
    HWND editLog_ = nullptr;
    HWND btnCopyLog_ = nullptr;
    HWND btnClearLog_ = nullptr;

    // App state
    WorkerThread worker_;
    bool busy_ = false;
    bool updatingPresetList_ = false;
    bool syncingRangeControls_ = false;
    bool syncingMomentaryControls_ = false;
    bool momentaryValValid_ = true;
    uint16_t momentaryParsedVal_ = 1;
    bool rawPayloadValid_ = false;
    std::vector<uint8_t> rawParsedPayload_;
    std::vector<DisplayInfo> displays_;
    std::string presetsPath_;
    std::vector<vcp::VcpPreset> presets_;
};

bool RegisterWindowClasses(HINSTANCE hInst) {
    WNDCLASSEXW mainWc{};
    mainWc.cbSize = sizeof(mainWc);
    mainWc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    mainWc.lpfnWndProc = MainWindow::StaticWndProc;
    mainWc.hInstance = hInst;
    mainWc.hIcon = LoadIconW(nullptr, reinterpret_cast<LPCWSTR>(IDI_APPLICATION));
    mainWc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    mainWc.hbrBackground = nullptr;
    mainWc.lpszClassName = kMainWindowClass;
    mainWc.hIconSm = LoadIconW(nullptr, reinterpret_cast<LPCWSTR>(IDI_APPLICATION));
    if (!RegisterClassExW(&mainWc)) {
        if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    }

    WNDCLASSEXW panelWc{};
    panelWc.cbSize = sizeof(panelWc);
    panelWc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    panelWc.lpfnWndProc = MainWindow::TabPanelWndProc;
    panelWc.hInstance = hInst;
    panelWc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    panelWc.hbrBackground = nullptr;
    panelWc.lpszClassName = kTabPanelClass;
    if (!RegisterClassExW(&panelWc)) {
        if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    }

    return true;
}

}  // namespace

int Run() {
    EnableDpiAwareness();

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_WIN95_CLASSES | ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES;
    InitCommonControlsEx(&icc);

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    if (!RegisterWindowClasses(hInst)) {
        return 1;
    }

    MainWindow window(hInst);
    if (!window.Create()) {
        return 1;
    }

    ShowWindow(window.Handle(), SW_SHOWNORMAL);
    UpdateWindow(window.Handle());

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (window.HandleAppAccelerator(msg)) {
            continue;
        }
        if (!IsDialogMessageW(window.Handle(), &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    return static_cast<int>(msg.wParam);
}

}  // namespace gui
}  // namespace ddc
