// gui_preset_dialog.cpp - Shared GDI theme primitives and modal Win32
// wide-char Add/Edit dialog for VCP presets.

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "gui_preset_dialog.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace ddc {
namespace gui {
namespace {

constexpr wchar_t kPresetDialogClass[] = L"DdcToolPresetDialog";
constexpr wchar_t kHoverStateProp[] = L"DdcToolHoverState";

struct HoverState {
    WNDPROC origProc = nullptr;
    bool hovered = false;
    bool tracking = false;
};

int ScalePx(int px, UINT dpi) {
    return MulDiv(px, static_cast<int>(dpi >= 72 ? dpi : 96), 96);
}

LRESULT CALLBACK HoverControlProc(HWND hwnd, UINT msg, WPARAM wParam,
                                  LPARAM lParam) {
    auto* state = reinterpret_cast<HoverState*>(GetPropW(hwnd, kHoverStateProp));
    if (!state || !state->origProc) {
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    WNDPROC orig = state->origProc;

    switch (msg) {
        case WM_MOUSEMOVE:
            if (!state->hovered) {
                state->hovered = true;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            if (!state->tracking) {
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                if (TrackMouseEvent(&tme)) {
                    state->tracking = true;
                }
            }
            break;

        case WM_MOUSELEAVE:
            state->tracking = false;
            if (state->hovered) {
                state->hovered = false;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;

        case WM_ENABLE:
            if (!wParam && state->hovered) {
                state->hovered = false;
                state->tracking = false;
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            break;

        case WM_SETCURSOR:
            if (IsWindowEnabled(hwnd)) {
                SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_HAND)));
                return TRUE;
            }
            break;

        case WM_ERASEBKGND:
            return 1;

        case WM_NCDESTROY:
            RemovePropW(hwnd, kHoverStateProp);
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC,
                              reinterpret_cast<LONG_PTR>(orig));
            delete state;
            return CallWindowProcW(orig, hwnd, msg, wParam, lParam);

        default:
            break;
    }

    return CallWindowProcW(orig, hwnd, msg, wParam, lParam);
}

enum DialogControlId : int {
    kIdEditCode = 2001,
    kIdEditName = 2002,
    kIdComboType = 2003,
    kIdEditMin = 2004,
    kIdEditMax = 2005,
    kIdEditEnum = 2006,
    kIdEditTrigger = 2007,
};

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

std::wstring FormatHexByteWide(uint8_t value) {
    wchar_t buf[8];
    std::swprintf(buf, sizeof(buf) / sizeof(buf[0]), L"%02X",
                  static_cast<unsigned>(value));
    return buf;
}

class PresetDialog {
public:
    PresetDialog(HWND parent, HINSTANCE hInst, UINT dpi,
                 const ThemeColors& theme, HFONT uiFont, HFONT uiBoldFont,
                 HFONT monoFont, bool isEdit, vcp::VcpPreset& inOutPreset)
        : parent_(parent),
          hInst_(hInst),
          dpi_(dpi >= 72 ? dpi : 96),
          theme_(theme),
          uiFont_(uiFont),
          uiBoldFont_(uiBoldFont),
          monoFont_(monoFont),
          isEdit_(isEdit),
          inOutPreset_(inOutPreset) {
        canvasBrush_ = CreateSolidBrush(theme_.canvasBg);
        cardBrush_ = CreateSolidBrush(theme_.cardBg);
    }

    ~PresetDialog() {
        if (canvasBrush_) DeleteObject(canvasBrush_);
        if (cardBrush_) DeleteObject(cardBrush_);
    }

    bool RunModal() {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = StaticWndProc;
        wc.hInstance = hInst_;
        wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        wc.hbrBackground = nullptr;
        wc.lpszClassName = kPresetDialogClass;
        if (!RegisterClassExW(&wc) &&
            GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return false;
        }

        const int clientW = Scale(484);
        const int clientH = Scale(388);
        DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
        DWORD exStyle = WS_EX_DLGMODALFRAME;

        RECT rc{0, 0, clientW, clientH};
        AdjustWindowRectEx(&rc, style, FALSE, exStyle);
        const int winW = rc.right - rc.left;
        const int winH = rc.bottom - rc.top;

        RECT workArea{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
        int x = workArea.left + (workArea.right - workArea.left - winW) / 2;
        int y = workArea.top + (workArea.bottom - workArea.top - winH) / 2;
        if (parent_ && IsWindow(parent_)) {
            RECT prc{};
            if (GetWindowRect(parent_, &prc)) {
                x = prc.left + ((prc.right - prc.left) - winW) / 2;
                y = prc.top + ((prc.bottom - prc.top) - winH) / 2;
            }
        }
        x = std::clamp(x, static_cast<int>(workArea.left),
                       std::max(static_cast<int>(workArea.left),
                                static_cast<int>(workArea.right) - winW));
        y = std::clamp(y, static_cast<int>(workArea.top),
                       std::max(static_cast<int>(workArea.top),
                                static_cast<int>(workArea.bottom) - winH));

        const wchar_t* title =
            isEdit_ ? L"編輯 VCP 預設指令" : L"新增 VCP 預設指令";
        hwnd_ = CreateWindowExW(exStyle, kPresetDialogClass, title, style, x, y,
                                winW, winH, parent_, nullptr, hInst_, this);
        if (!hwnd_) return false;

        if (parent_ && IsWindow(parent_)) {
            EnableWindow(parent_, FALSE);
        }

        ShowWindow(hwnd_, SW_SHOWNORMAL);
        UpdateWindow(hwnd_);
        SetFocus(editCode_);
        if (isEdit_) {
            SendMessageW(editCode_, EM_SETSEL, 0, -1);
        }

        MSG msg{};
        while (!done_ && GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (!IsDialogMessageW(hwnd_, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        if (msg.message == WM_QUIT) {
            PostQuitMessage(static_cast<int>(msg.wParam));
        }

        if (parent_ && IsWindow(parent_)) {
            EnableWindow(parent_, TRUE);
            SetForegroundWindow(parent_);
        }
        if (hwnd_ && IsWindow(hwnd_)) {
            DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
        return accepted_;
    }

private:
    int Scale(int px) const { return ScalePx(px, dpi_); }

    HWND CreateChild(DWORD exStyle, const wchar_t* cls, const wchar_t* text,
                     DWORD style, int x, int y, int w, int h, int id,
                     HFONT font = nullptr) {
        HWND child = CreateWindowExW(
            exStyle, cls, text, style, x, y, w, h, hwnd_,
            reinterpret_cast<HMENU>(static_cast<intptr_t>(id)), hInst_, nullptr);
        HFONT useFont = font ? font : uiFont_;
        if (child && useFont) {
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(useFont),
                         FALSE);
        }
        return child;
    }

    void OnCreate() {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        const int cw = rc.right - rc.left;
        const int ch = rc.bottom - rc.top;

        const int outerMargin = Scale(14);
        const int btnH = Scale(30);
        const int btnW = Scale(96);
        const int btnY = ch - outerMargin - btnH;

        cardHeaderH_ = Scale(34);
        rcCard_ = {outerMargin, outerMargin, cw - outerMargin,
                   btnY - Scale(12)};

        const int innerPad = Scale(16);
        const int leftX = rcCard_.left + innerPad;
        const int rightX = rcCard_.right - innerPad;
        const int innerW = std::max(Scale(200), rightX - leftX);
        const int gap = Scale(10);
        const int rowH = Scale(28);
        const int labelW = Scale(172);
        const int fieldX = leftX + labelW + Scale(8);
        const int fieldW = std::max(Scale(120), rightX - fieldX);

        int y = rcCard_.top + cardHeaderH_ + Scale(12);

        // Row 1: VCP code
        CreateChild(0, L"STATIC", L"VCP 代碼 (Hex，例如 E0)：",
                    WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, leftX, y, labelW,
                    rowH, 0);
        editCode_ = CreateChild(
            WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | ES_UPPERCASE,
            fieldX, y, Scale(112), rowH, kIdEditCode, monoFont_);
        y += rowH + gap;

        // Row 2: Display name
        CreateChild(0, L"STATIC", L"顯示名稱：",
                    WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, leftX, y, labelW,
                    rowH, 0);
        editName_ = CreateChild(
            WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, fieldX, y,
            fieldW, rowH, kIdEditName);
        y += rowH + gap;

        // Row 3: Type combo
        CreateChild(0, L"STATIC", L"類型：",
                    WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, leftX, y, labelW,
                    rowH, 0);
        cbType_ = CreateChild(
            0, L"COMBOBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
            fieldX, y, fieldW, Scale(150), kIdComboType);
        SendMessageW(cbType_, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(L"數值範圍 (range)"));
        SendMessageW(cbType_, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(L"離散選項 (enum)"));
        SendMessageW(cbType_, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(L"單次觸發 (momentary)"));
        y += rowH + Scale(14);

        const int sectionY = y;
        const int sectionBottom = rcCard_.bottom - Scale(14);

        // Dynamic section: range
        lblMin_ = CreateChild(0, L"STATIC", L"最小值 (0-65535)：",
                              WS_CHILD | SS_CENTERIMAGE, leftX, sectionY,
                              labelW, rowH, 0);
        editMin_ = CreateChild(
            WS_EX_CLIENTEDGE, L"EDIT", L"0",
            WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL, fieldX, sectionY,
            Scale(120), rowH, kIdEditMin, monoFont_);

        const int maxY = sectionY + rowH + gap;
        lblMax_ = CreateChild(0, L"STATIC", L"最大值 (0-65535)：",
                              WS_CHILD | SS_CENTERIMAGE, leftX, maxY, labelW,
                              rowH, 0);
        editMax_ = CreateChild(
            WS_EX_CLIENTEDGE, L"EDIT", L"100",
            WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL, fieldX, maxY, Scale(120),
            rowH, kIdEditMax, monoFont_);

        // Dynamic section: enum
        const int enumLblH = Scale(20);
        lblEnum_ = CreateChild(
            0, L"STATIC",
            L"選項清單（每行一組：名稱=數值，支援十進位或 0x 十六進位）：",
            WS_CHILD | SS_LEFT, leftX, sectionY, innerW, enumLblH, 0);
        const int enumEditY = sectionY + enumLblH + Scale(6);
        const int enumEditH = std::max(Scale(84), sectionBottom - enumEditY);
        editEnum_ = CreateChild(
            WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_TABSTOP | ES_MULTILINE | ES_WANTRETURN |
                ES_AUTOVSCROLL | WS_VSCROLL,
            leftX, enumEditY, innerW, enumEditH, kIdEditEnum, monoFont_);

        // Dynamic section: momentary
        lblTrigger_ = CreateChild(0, L"STATIC", L"觸發數值 (0-65535)：",
                                  WS_CHILD | SS_CENTERIMAGE, leftX, sectionY,
                                  labelW, rowH, 0);
        editTrigger_ = CreateChild(
            WS_EX_CLIENTEDGE, L"EDIT", L"1",
            WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL, fieldX, sectionY,
            Scale(120), rowH, kIdEditTrigger, monoFont_);

        // Owner-drawn OK / Cancel buttons
        const int cancelX = cw - outerMargin - btnW;
        const int okX = cancelX - Scale(8) - btnW;
        btnOk_ = CreateChild(0, L"BUTTON", L"確定",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                             okX, btnY, btnW, btnH, IDOK, uiBoldFont_);
        btnCancel_ = CreateChild(
            0, L"BUTTON", L"取消",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, cancelX, btnY,
            btnW, btnH, IDCANCEL, uiFont_);
        AttachHoverControl(btnOk_);
        AttachHoverControl(btnCancel_);

        // Populate initial field values
        if (isEdit_) {
            SetWindowTextW(editCode_, FormatHexByteWide(inOutPreset_.code).c_str());
            SetWindowTextW(editName_, Utf8ToWide(inOutPreset_.name).c_str());
            SetWindowTextW(editMin_,
                           std::to_wstring(inOutPreset_.minVal).c_str());
            SetWindowTextW(editMax_,
                           std::to_wstring(inOutPreset_.maxVal).c_str());
            SetWindowTextW(
                editEnum_,
                Utf8ToWide(vcp::FormatEnumOptionsLines(inOutPreset_.options))
                    .c_str());
            SetWindowTextW(editTrigger_,
                           std::to_wstring(inOutPreset_.triggerValue).c_str());

            int sel = 0;
            if (inOutPreset_.type == vcp::PresetType::kEnum) sel = 1;
            if (inOutPreset_.type == vcp::PresetType::kMomentary) sel = 2;
            SendMessageW(cbType_, CB_SETCURSEL, static_cast<WPARAM>(sel), 0);
        } else {
            SendMessageW(cbType_, CB_SETCURSEL, 0, 0);
        }

        UpdateTypeSection();
    }

    void UpdateTypeSection() {
        LRESULT sel = SendMessageW(cbType_, CB_GETCURSEL, 0, 0);
        const bool isRange = (sel == 0);
        const bool isEnum = (sel == 1);
        const bool isMomentary = (sel == 2);

        auto show = [](HWND h, bool visible) {
            if (h) ShowWindow(h, visible ? SW_SHOW : SW_HIDE);
        };

        show(lblMin_, isRange);
        show(editMin_, isRange);
        show(lblMax_, isRange);
        show(editMax_, isRange);

        show(lblEnum_, isEnum);
        show(editEnum_, isEnum);

        show(lblTrigger_, isMomentary);
        show(editTrigger_, isMomentary);
    }

    void ShowValidationError(const std::wstring& msg, HWND focusTarget) {
        MessageBoxW(hwnd_, msg.c_str(), L"輸入驗證失敗", MB_OK | MB_ICONWARNING);
        if (focusTarget && IsWindow(focusTarget)) {
            SetFocus(focusTarget);
        }
    }

    void OnOk() {
        vcp::VcpPreset candidate;

        std::string codeStr = WideToUtf8(GetWindowTextStr(editCode_));
        if (!ParseHexByte(codeStr, candidate.code)) {
            ShowValidationError(
                L"VCP 代碼格式無效，請輸入 00 至 FF 之間的十六進位數值（例如 10 或 E0）。",
                editCode_);
            return;
        }

        candidate.name = TrimAscii(WideToUtf8(GetWindowTextStr(editName_)));
        if (candidate.name.empty()) {
            ShowValidationError(L"顯示名稱不可為空。", editName_);
            return;
        }

        LRESULT sel = SendMessageW(cbType_, CB_GETCURSEL, 0, 0);
        if (sel == 0) {
            candidate.type = vcp::PresetType::kRange;
            if (!ParseUint16DecOrHex(WideToUtf8(GetWindowTextStr(editMin_)),
                                     candidate.minVal)) {
                ShowValidationError(
                    L"最小值無效，請輸入 0 至 65535 的十進位或 0x 十六進位數值。",
                    editMin_);
                return;
            }
            if (!ParseUint16DecOrHex(WideToUtf8(GetWindowTextStr(editMax_)),
                                     candidate.maxVal)) {
                ShowValidationError(
                    L"最大值無效，請輸入 0 至 65535 的十進位或 0x 十六進位數值。",
                    editMax_);
                return;
            }
        } else if (sel == 1) {
            candidate.type = vcp::PresetType::kEnum;
            std::string parseErr;
            if (!vcp::ParseEnumOptionsLines(
                    WideToUtf8(GetWindowTextStr(editEnum_)), candidate.options,
                    parseErr)) {
                ShowValidationError(Utf8ToWide("選項清單格式錯誤：" + parseErr),
                                    editEnum_);
                return;
            }
        } else if (sel == 2) {
            candidate.type = vcp::PresetType::kMomentary;
            if (!ParseUint16DecOrHex(WideToUtf8(GetWindowTextStr(editTrigger_)),
                                     candidate.triggerValue)) {
                ShowValidationError(
                    L"觸發數值無效，請輸入 0 至 65535 的十進位或 0x 十六進位數值。",
                    editTrigger_);
                return;
            }
        } else {
            ShowValidationError(L"請選擇有效的 VCP 指令類型。", cbType_);
            return;
        }

        std::string valErr;
        if (!vcp::ValidatePreset(candidate, valErr)) {
            ShowValidationError(Utf8ToWide(valErr), editName_);
            return;
        }

        inOutPreset_ = std::move(candidate);
        accepted_ = true;
        done_ = true;
    }

    LRESULT WndProc(UINT msg, WPARAM wParam, LPARAM lParam) {
        switch (msg) {
            case WM_CREATE:
                OnCreate();
                return 0;

            case DM_GETDEFID:
                return MAKELRESULT(IDOK, DC_HASDEFID);

            case WM_ERASEBKGND: {
                HDC hdc = reinterpret_cast<HDC>(wParam);
                RECT rc{};
                GetClientRect(hwnd_, &rc);
                FillRect(hdc, &rc, canvasBrush_);
                return 1;
            }

            case WM_PAINT: {
                PAINTSTRUCT ps{};
                HDC hdc = BeginPaint(hwnd_, &ps);
                RECT rc{};
                GetClientRect(hwnd_, &rc);
                FillRect(hdc, &rc, canvasBrush_);
                const wchar_t* cardTitle =
                    isEdit_ ? L"編輯 VCP 預設指令" : L"新增 VCP 預設指令";
                PaintCardSurface(hdc, rcCard_, cardTitle, uiBoldFont_, theme_,
                                 dpi_, cardHeaderH_);
                EndPaint(hwnd_, &ps);
                return 0;
            }

            case WM_CTLCOLORSTATIC: {
                HDC hdc = reinterpret_cast<HDC>(wParam);
                SetBkMode(hdc, OPAQUE);
                SetBkColor(hdc, theme_.cardBg);
                SetTextColor(hdc, theme_.bodyText);
                return reinterpret_cast<LRESULT>(cardBrush_);
            }

            case WM_CTLCOLOREDIT: {
                HDC hdc = reinterpret_cast<HDC>(wParam);
                SetBkMode(hdc, OPAQUE);
                SetBkColor(hdc, theme_.cardBg);
                SetTextColor(hdc, theme_.titleText);
                return reinterpret_cast<LRESULT>(cardBrush_);
            }

            case WM_DRAWITEM: {
                auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
                if (dis && dis->CtlType == ODT_BUTTON) {
                    if (dis->CtlID == IDOK) {
                        PaintThemedButton(dis, ButtonVariant::kPrimary, theme_,
                                          uiBoldFont_, theme_.canvasBg, dpi_);
                        return TRUE;
                    }
                    if (dis->CtlID == IDCANCEL) {
                        PaintThemedButton(dis, ButtonVariant::kSecondary,
                                          theme_, uiFont_, theme_.canvasBg,
                                          dpi_);
                        return TRUE;
                    }
                }
                break;
            }

            case WM_COMMAND: {
                const int id = LOWORD(wParam);
                const int code = HIWORD(wParam);
                if (id == kIdComboType && code == CBN_SELCHANGE) {
                    UpdateTypeSection();
                    return 0;
                }
                if (id == IDOK && code == BN_CLICKED) {
                    OnOk();
                    return 0;
                }
                if (id == IDCANCEL && code == BN_CLICKED) {
                    accepted_ = false;
                    done_ = true;
                    return 0;
                }
                break;
            }

            case WM_CLOSE:
                accepted_ = false;
                done_ = true;
                return 0;

            default:
                break;
        }
        return DefWindowProcW(hwnd_, msg, wParam, lParam);
    }

    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam,
                                          LPARAM lParam) {
        PresetDialog* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<PresetDialog*>(cs->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<PresetDialog*>(
                GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self) {
            return self->WndProc(msg, wParam, lParam);
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    HWND parent_ = nullptr;
    HINSTANCE hInst_ = nullptr;
    UINT dpi_ = 96;
    const ThemeColors& theme_;
    HFONT uiFont_ = nullptr;
    HFONT uiBoldFont_ = nullptr;
    HFONT monoFont_ = nullptr;
    bool isEdit_ = false;
    vcp::VcpPreset& inOutPreset_;

    HBRUSH canvasBrush_ = nullptr;
    HBRUSH cardBrush_ = nullptr;
    RECT rcCard_{};
    int cardHeaderH_ = 34;

    HWND hwnd_ = nullptr;
    HWND editCode_ = nullptr;
    HWND editName_ = nullptr;
    HWND cbType_ = nullptr;

    HWND lblMin_ = nullptr;
    HWND editMin_ = nullptr;
    HWND lblMax_ = nullptr;
    HWND editMax_ = nullptr;

    HWND lblEnum_ = nullptr;
    HWND editEnum_ = nullptr;

    HWND lblTrigger_ = nullptr;
    HWND editTrigger_ = nullptr;

    HWND btnOk_ = nullptr;
    HWND btnCancel_ = nullptr;

    bool accepted_ = false;
    bool done_ = false;
};

}  // namespace

ThemeColors LoadThemeColors() {
    ThemeColors t;
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) &&
        (hc.dwFlags & HCF_HIGHCONTRASTON)) {
        t.highContrast = true;
        const COLORREF winBg = GetSysColor(COLOR_WINDOW);
        const COLORREF btnFace = GetSysColor(COLOR_BTNFACE);
        const COLORREF winText = GetSysColor(COLOR_WINDOWTEXT);
        const COLORREF btnText = GetSysColor(COLOR_BTNTEXT);
        const COLORREF grayText = GetSysColor(COLOR_GRAYTEXT);
        const COLORREF hiBg = GetSysColor(COLOR_HIGHLIGHT);
        const COLORREF hiText = GetSysColor(COLOR_HIGHLIGHTTEXT);
        const COLORREF frame = GetSysColor(COLOR_WINDOWFRAME);

        t.canvasBg = btnFace;
        t.cardBg = winBg;
        t.cardBorder = frame;
        t.cardDivider = frame;

        t.titleText = winText;
        t.bodyText = winText;
        t.mutedText = grayText;
        t.accentText = hiBg;
        t.errorText = winText;

        t.primaryBg = hiBg;
        t.primaryHover = hiBg;
        t.primaryPressed = hiBg;
        t.primaryText = hiText;
        t.primaryDisabledBg = btnFace;

        t.secBg = btnFace;
        t.secBorder = frame;
        t.secText = btnText;
        t.secHoverBg = hiBg;
        t.secHoverBorder = hiText;
        t.secPressedBg = hiBg;

        t.okBg = btnFace;
        t.okBorder = frame;
        t.okText = btnText;
        t.okHoverBg = hiBg;
        t.okHoverBorder = hiText;
        t.okPressedBg = hiBg;

        t.dangerBg = btnFace;
        t.dangerBorder = frame;
        t.dangerText = btnText;
        t.dangerHoverBg = hiBg;
        t.dangerHoverBorder = hiText;
        t.dangerPressedBg = hiBg;

        t.disabledBg = btnFace;
        t.disabledBorder = grayText;
        t.disabledText = grayText;

        t.focusRing = hiBg;
        t.tabHoverBg = hiBg;
        t.tabIndicator = hiBg;

        t.termBg = winBg;
        t.termBorder = frame;
        t.termText = winText;
        t.termValidText = winText;
        t.termErrorText = winText;

        t.rowAltBg = winBg;

        t.pillReadyBg = winBg;
        t.pillReadyDot = winText;
        t.pillReadyText = winText;
        t.pillBusyBg = winBg;
        t.pillBusyDot = hiBg;
        t.pillBusyText = winText;
        t.pillWarnBg = winBg;
        t.pillWarnDot = winText;
        t.pillWarnText = winText;
        t.pillErrBg = winBg;
        t.pillErrDot = winText;
        t.pillErrText = winText;
    }
    return t;
}

void AttachHoverControl(HWND hwnd) {
    if (!hwnd || GetPropW(hwnd, kHoverStateProp)) return;
    auto* state = new HoverState();
    state->origProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
        hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(HoverControlProc)));
    SetPropW(hwnd, kHoverStateProp, state);
}

bool IsControlHovered(HWND hwnd) {
    if (!hwnd) return false;
    auto* state = reinterpret_cast<HoverState*>(GetPropW(hwnd, kHoverStateProp));
    return state ? state->hovered : false;
}

void PaintCardSurface(HDC hdc, const RECT& rc, const wchar_t* title,
                      HFONT titleFont, const ThemeColors& theme, UINT dpi,
                      int headerHeight) {
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;

    const int radius = ScalePx(8, dpi);
    HBRUSH fillBrush = CreateSolidBrush(theme.cardBg);
    HPEN borderPen = CreatePen(PS_SOLID, 1, theme.cardBorder);
    HGDIOBJ oldBrush = SelectObject(hdc, fillBrush);
    HGDIOBJ oldPen = SelectObject(hdc, borderPen);

    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, radius * 2,
              radius * 2);

    SelectObject(hdc, oldBrush);
    SelectObject(hdc, oldPen);
    DeleteObject(fillBrush);
    DeleteObject(borderPen);

    if (title && title[0] != L'\0' && headerHeight > 0) {
        const int padX = ScalePx(14, dpi);
        RECT titleRc{rc.left + padX, rc.top + ScalePx(2, dpi),
                     rc.right - padX, rc.top + headerHeight};
        HGDIOBJ oldFont = titleFont ? SelectObject(hdc, titleFont) : nullptr;
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, theme.titleText);
        DrawTextW(hdc, title, -1, &titleRc,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (oldFont) SelectObject(hdc, oldFont);

        HPEN divPen = CreatePen(PS_SOLID, 1, theme.cardDivider);
        HGDIOBJ prevPen = SelectObject(hdc, divPen);
        MoveToEx(hdc, rc.left + 1, rc.top + headerHeight, nullptr);
        LineTo(hdc, rc.right - 1, rc.top + headerHeight);
        SelectObject(hdc, prevPen);
        DeleteObject(divPen);
    }
}

void PaintFlatFrame(HDC hdc, const RECT& innerRc, COLORREF borderColor) {
    if (innerRc.right <= innerRc.left || innerRc.bottom <= innerRc.top) return;
    RECT frameRc{innerRc.left - 1, innerRc.top - 1, innerRc.right + 1,
                 innerRc.bottom + 1};
    HBRUSH frameBrush = CreateSolidBrush(borderColor);
    FrameRect(hdc, &frameRc, frameBrush);
    DeleteObject(frameBrush);
}

void PaintThemedButton(const DRAWITEMSTRUCT* dis, ButtonVariant variant,
                       const ThemeColors& theme, HFONT font, COLORREF parentBg,
                       UINT dpi) {
    if (!dis) return;
    HDC hdc = dis->hDC;
    const RECT& rc = dis->rcItem;
    const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    const bool pressed = (dis->itemState & ODS_SELECTED) != 0;
    const bool focused = (dis->itemState & ODS_FOCUS) != 0 &&
                         (dis->itemState & ODS_NOFOCUSRECT) == 0;
    const bool hovered = !disabled && IsControlHovered(dis->hwndItem);

    COLORREF bg = theme.secBg;
    COLORREF border = theme.secBorder;
    COLORREF text = theme.secText;

    if (disabled) {
        bg = (variant == ButtonVariant::kPrimary) ? theme.primaryDisabledBg
                                                  : theme.disabledBg;
        border = theme.disabledBorder;
        text = theme.disabledText;
    } else {
        switch (variant) {
            case ButtonVariant::kPrimary:
                bg = pressed ? theme.primaryPressed
                             : (hovered ? theme.primaryHover : theme.primaryBg);
                border = bg;
                text = theme.primaryText;
                break;
            case ButtonVariant::kSecondary:
                bg = pressed ? theme.secPressedBg
                             : (hovered ? theme.secHoverBg : theme.secBg);
                border = (hovered || pressed) ? theme.secHoverBorder
                                              : theme.secBorder;
                text = (theme.highContrast && (hovered || pressed))
                           ? theme.primaryText
                           : theme.secText;
                break;
            case ButtonVariant::kSuccess:
                bg = pressed ? theme.okPressedBg
                             : (hovered ? theme.okHoverBg : theme.okBg);
                border = (hovered || pressed) ? theme.okHoverBorder
                                              : theme.okBorder;
                text = (theme.highContrast && (hovered || pressed))
                           ? theme.primaryText
                           : theme.okText;
                break;
            case ButtonVariant::kDestructive:
                bg = pressed ? theme.dangerPressedBg
                             : (hovered ? theme.dangerHoverBg : theme.dangerBg);
                border = (hovered || pressed) ? theme.dangerHoverBorder
                                              : theme.dangerBorder;
                text = (theme.highContrast && (hovered || pressed))
                           ? theme.primaryText
                           : theme.dangerText;
                break;
        }
    }

    // Clear corners with parent surface color so rounded edges stay crisp.
    HBRUSH parentBrush = CreateSolidBrush(parentBg);
    FillRect(hdc, &rc, parentBrush);
    DeleteObject(parentBrush);

    const int radius = ScalePx(6, dpi);
    HBRUSH fillBrush = CreateSolidBrush(bg);
    HPEN borderPen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ oldBrush = SelectObject(hdc, fillBrush);
    HGDIOBJ oldPen = SelectObject(hdc, borderPen);

    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, radius * 2,
              radius * 2);

    SelectObject(hdc, oldBrush);
    SelectObject(hdc, oldPen);
    DeleteObject(fillBrush);
    DeleteObject(borderPen);

    if (focused) {
        RECT fRc = rc;
        InflateRect(&fRc, -2, -2);
        COLORREF ringColor = (variant == ButtonVariant::kPrimary && !disabled)
                                 ? theme.primaryText
                                 : theme.focusRing;
        HPEN focusPen = CreatePen(PS_SOLID, 1, ringColor);
        HGDIOBJ prevBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        HGDIOBJ prevPen = SelectObject(hdc, focusPen);
        const int innerRad = std::max(2, radius - 2);
        RoundRect(hdc, fRc.left, fRc.top, fRc.right, fRc.bottom, innerRad * 2,
                  innerRad * 2);
        SelectObject(hdc, prevBrush);
        SelectObject(hdc, prevPen);
        DeleteObject(focusPen);
    }

    std::wstring label = GetWindowTextStr(dis->hwndItem);
    RECT textRc = rc;
    if (pressed && !disabled) {
        OffsetRect(&textRc, 0, 1);
    }
    HGDIOBJ oldFont = font ? SelectObject(hdc, font) : nullptr;
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, text);
    DrawTextW(hdc, label.c_str(), -1, &textRc,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (oldFont) SelectObject(hdc, oldFont);
}

bool ShowPresetDialog(HWND parent, HINSTANCE hInst, UINT dpi,
                      const ThemeColors& theme, HFONT uiFont, HFONT uiBoldFont,
                      HFONT monoFont, bool isEdit,
                      vcp::VcpPreset& inOutPreset) {
    PresetDialog dlg(parent, hInst, dpi, theme, uiFont, uiBoldFont, monoFont,
                     isEdit, inOutPreset);
    return dlg.RunModal();
}

}  // namespace gui
}  // namespace ddc
