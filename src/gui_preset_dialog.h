// gui_preset_dialog.h - Shared GUI theme tokens, owner-draw helpers, and modal
// Add/Edit dialog for VCP presets (Traditional Chinese).

#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "vcp_presets.h"

namespace ddc {
namespace gui {

struct ThemeColors {
    bool highContrast = false;

    COLORREF canvasBg = RGB(241, 245, 249);
    COLORREF cardBg = RGB(255, 255, 255);
    COLORREF cardBorder = RGB(203, 213, 225);
    COLORREF cardDivider = RGB(226, 232, 240);

    COLORREF titleText = RGB(15, 23, 42);
    COLORREF bodyText = RGB(51, 65, 85);
    COLORREF mutedText = RGB(100, 116, 139);
    COLORREF accentText = RGB(29, 78, 216);
    COLORREF errorText = RGB(185, 28, 28);

    // Primary button
    COLORREF primaryBg = RGB(37, 99, 235);
    COLORREF primaryHover = RGB(29, 78, 216);
    COLORREF primaryPressed = RGB(30, 64, 175);
    COLORREF primaryText = RGB(255, 255, 255);
    COLORREF primaryDisabledBg = RGB(226, 232, 240);

    // Secondary button
    COLORREF secBg = RGB(255, 255, 255);
    COLORREF secBorder = RGB(203, 213, 225);
    COLORREF secText = RGB(15, 23, 42);
    COLORREF secHoverBg = RGB(248, 250, 252);
    COLORREF secHoverBorder = RGB(148, 163, 184);
    COLORREF secPressedBg = RGB(226, 232, 240);

    // Success button
    COLORREF okBg = RGB(240, 253, 244);
    COLORREF okBorder = RGB(134, 239, 172);
    COLORREF okText = RGB(21, 128, 61);
    COLORREF okHoverBg = RGB(220, 252, 231);
    COLORREF okHoverBorder = RGB(74, 222, 128);
    COLORREF okPressedBg = RGB(187, 247, 208);

    // Destructive button
    COLORREF dangerBg = RGB(254, 242, 242);
    COLORREF dangerBorder = RGB(252, 165, 165);
    COLORREF dangerText = RGB(185, 28, 28);
    COLORREF dangerHoverBg = RGB(254, 226, 226);
    COLORREF dangerHoverBorder = RGB(248, 113, 113);
    COLORREF dangerPressedBg = RGB(254, 202, 202);

    // Disabled button
    COLORREF disabledBg = RGB(248, 250, 252);
    COLORREF disabledBorder = RGB(226, 232, 240);
    COLORREF disabledText = RGB(148, 163, 184);

    // Focus ring & segmented tab
    COLORREF focusRing = RGB(37, 99, 235);
    COLORREF tabHoverBg = RGB(226, 232, 240);
    COLORREF tabIndicator = RGB(37, 99, 235);

    // Dark code / terminal surface
    COLORREF termBg = RGB(15, 23, 42);
    COLORREF termBorder = RGB(51, 65, 85);
    COLORREF termText = RGB(226, 232, 240);
    COLORREF termValidText = RGB(74, 222, 128);
    COLORREF termErrorText = RGB(252, 165, 165);

    // ListView alternating row
    COLORREF rowAltBg = RGB(248, 250, 252);

    // Semantic status pills
    COLORREF pillReadyBg = RGB(220, 252, 231);
    COLORREF pillReadyDot = RGB(22, 163, 74);
    COLORREF pillReadyText = RGB(22, 101, 52);

    COLORREF pillBusyBg = RGB(219, 234, 254);
    COLORREF pillBusyDot = RGB(37, 99, 235);
    COLORREF pillBusyText = RGB(30, 64, 175);

    COLORREF pillWarnBg = RGB(254, 243, 199);
    COLORREF pillWarnDot = RGB(217, 119, 6);
    COLORREF pillWarnText = RGB(146, 64, 14);

    COLORREF pillErrBg = RGB(254, 226, 226);
    COLORREF pillErrDot = RGB(220, 38, 38);
    COLORREF pillErrText = RGB(153, 27, 27);
};

enum class ButtonVariant {
    kPrimary,
    kSecondary,
    kSuccess,
    kDestructive,
};

// Queries Windows High Contrast mode and returns either system colors or the
// Slate/Blue developer-tool theme palette.
ThemeColors LoadThemeColors();

// Subclasses an owner-drawn button or tab for smooth hover repaint and hand cursor.
void AttachHoverControl(HWND hwnd);
bool IsControlHovered(HWND hwnd);

// Draws a rounded white card with 1px border, header title, and thin divider.
void PaintCardSurface(HDC hdc, const RECT& rc, const wchar_t* title,
                      HFONT titleFont, const ThemeColors& theme, UINT dpi,
                      int headerHeight);

// Draws a crisp 1px flat frame outside a child rect (e.g. ListView or terminal).
void PaintFlatFrame(HDC hdc, const RECT& innerRc, COLORREF borderColor);

// Draws an owner-drawn rounded button with hover, pressed, disabled, and focus states.
void PaintThemedButton(const DRAWITEMSTRUCT* dis, ButtonVariant variant,
                       const ThemeColors& theme, HFONT font, COLORREF parentBg,
                       UINT dpi);

bool ShowPresetDialog(HWND parent, HINSTANCE hInst, UINT dpi,
                      const ThemeColors& theme, HFONT uiFont, HFONT uiBoldFont,
                      HFONT monoFont, bool isEdit, vcp::VcpPreset& inOutPreset);

}  // namespace gui
}  // namespace ddc
