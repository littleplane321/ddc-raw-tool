// backend_windows.cpp - last-resort DDC/CI fallback via Windows' own Monitor
// Configuration API (Dxva2.dll), used only when none of NVAPI, IGCL or ADL
// can talk to this machine's GPU driver.
//
// Windows' public API is far more restricted than the three vendor paths:
// it exposes no raw I2C at all. lowlevelmonitorconfigurationapi.h gives
// exactly four DDC/CI operations, each a fixed-shape structured call rather
// than a byte stream (confirmed against Microsoft Learn - there is no
// public SendDDCCIData/ReceiveDDCCIData or equivalent):
//
//   SetVCPFeature                           -> VCP Set              (0x03)
//   GetVCPFeatureAndVCPFeatureReply         -> VCP Request + Reply  (0x01/0x02)
//   CapabilitiesRequestAndCapabilitiesReply -> Capabilities         (0xF3/0xE3)
//   SaveCurrentSettings                     -> Save Current Settings(0x0C)
//
// There is no raw-payload send/receive and no raw I2C read, so EDID at 0xA0
// is not reachable this way either; a display's identity instead comes from
// QueryDisplayConfig, which reports a monitor's EDID manufacturer/product
// ID and connector type directly (see Enumerate() below) without ever
// touching the wire.
//
// To slot into the same Backend::I2cWrite/I2cRead interface the shared
// ddcci frame layer already builds and parses, this backend decodes the
// DDC/CI opcode out of the wire frame handed to I2cWrite, dispatches to the
// one matching Win32 call, and - for a read - hands back a synthetic but
// wire-accurate reply frame built with ddcci::BuildReplyFrame. That means
// CmdGetVcp/CmdSetVcp/CmdCaps in main.cpp need no changes at all to run
// against Windows instead of a vendor DLL. Anything Windows cannot express
// this way - a `raw` payload with any other opcode, a payload of the wrong
// length for its opcode, or a non-DDC/CI address - is rejected with an
// explicit, specific error rather than silently mishandled or truncated;
// this is also where the payload-length ceiling this backend imposes (far
// tighter than the tool's general 120-byte cap) is enforced.
//
// The Dxva2.dll and lowlevelmonitorconfigurationapi.h entry points are
// declared by hand below rather than by including that header, so this
// file builds against <windows.h> alone - the same reasoning the three
// vendor backends use for not depending on a header that might not ship
// with every toolchain. QueryDisplayConfig and the DISPLAYCONFIG_* types
// are different: they live in winuser.h/wingdi.h, which every Windows.h
// already carries, so those are used as Microsoft ships them.

#ifndef NOMINMAX
#define NOMINMAX  // don't let <windows.h> macro-clobber std::min/std::max below
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601  // QueryDisplayConfig needs Windows 7 or later.
#endif

#include <windows.h>
#include <setupapi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

#include "backend.h"
#include "ddcci.h"
#include "edid.h"

namespace ddc {
namespace {

// ---- Minimal Dxva2.dll type surface, matching Microsoft's published
// lowlevelmonitorconfigurationapi.h / physicalmonitorenumerationapi.h. See
// the file header above for why these are hand-declared instead of pulling
// in that header. ----

constexpr size_t kPhysicalMonitorDescriptionSize = 128;

struct PHYSICAL_MONITOR {
    HANDLE hPhysicalMonitor;
    WCHAR szPhysicalMonitorDescription[kPhysicalMonitorDescriptionSize];
};

// Confirmed via Microsoft Learn: MC_MOMENTARY = 0, MC_SET_PARAMETER = 1.
// This is the OPPOSITE sense from the DDC/CI wire byte this tool already
// uses everywhere else (0 = Set Parameter, 1 = Momentary, per ddcci::VcpReply
// and CmdGetVcp's own "momentary"/"set-parameter" label) - I2cRead() below
// flips it back so the printed label stays correct regardless of backend.
enum MC_VCP_CODE_TYPE { MC_MOMENTARY = 0, MC_SET_PARAMETER = 1 };

extern "C" {
BOOL WINAPI GetNumberOfPhysicalMonitorsFromHMONITOR(HMONITOR hMonitor,
                                                    LPDWORD pdwNumberOfPhysicalMonitors);
BOOL WINAPI GetPhysicalMonitorsFromHMONITOR(HMONITOR hMonitor,
                                            DWORD dwPhysicalMonitorArraySize,
                                            PHYSICAL_MONITOR* pPhysicalMonitorArray);
BOOL WINAPI DestroyPhysicalMonitors(DWORD dwPhysicalMonitorArraySize,
                                    PHYSICAL_MONITOR* pPhysicalMonitorArray);
BOOL WINAPI GetVCPFeatureAndVCPFeatureReply(HANDLE hMonitor, BYTE bVCPCode,
                                            MC_VCP_CODE_TYPE* pvct,
                                            LPDWORD pdwCurrentValue,
                                            LPDWORD pdwMaximumValue);
BOOL WINAPI SetVCPFeature(HANDLE hMonitor, BYTE bVCPCode, DWORD dwNewValue);
BOOL WINAPI GetCapabilitiesStringLength(HANDLE hMonitor, LPDWORD pdwLength);
BOOL WINAPI CapabilitiesRequestAndCapabilitiesReply(
    HANDLE hMonitor, LPSTR pszASCIICapabilitiesString,
    DWORD dwCapabilitiesStringLengthInCharacters);
BOOL WINAPI SaveCurrentSettings(HANDLE hMonitor);
}  // extern "C"

// A capabilities string over this is treated as a broken driver answer
// rather than something worth allocating for. Real strings are at most a
// few KB; this is a generous sanity ceiling, not a protocol limit.
constexpr DWORD kMaxCapsStringChars = 65536;

// GUID_DEVINTERFACE_MONITOR. Normally declared in Ntddvdeo.h, a WDK
// (Windows Driver Kit) header that is not guaranteed to ship with a plain
// SDK/MinGW toolchain the way <setupapi.h> itself is - so, matching this
// file's own reasoning for hand-declaring the Dxva2 entry points above, the
// value is hardcoded here instead. Confirmed via Microsoft Learn:
// https://learn.microsoft.com/windows-hardware/drivers/install/guid-devinterface-monitor
constexpr GUID kGuidMonitorInterface = {
    0xE6F07B5F, 0xEE97, 0x4a90, {0xB0, 0x76, 0x33, 0xF5, 0x7B, 0xF4, 0xEA, 0xA7}};

std::string Hex2(uint8_t b) {
    char buf[4];
    std::snprintf(buf, sizeof(buf), "%02X", b);
    return buf;
}

std::string Win32ErrorText(DWORD code) {
    // Every other error string in this tool is a plain-ASCII, English
    // literal (see e.g. backend_nvapi.cpp/backend_adl.cpp) - a system
    // message table pulled in the OS's own UI language (the default
    // FormatMessageA would use) can come back in an arbitrary script and
    // multi-byte encoding, which the rest of this tool has no console
    // encoding machinery to print correctly. Forcing US English keeps this
    // backend's errors consistent with every other backend's, and simply
    // falls back to the bare hex code below if that language isn't
    // installed - the same "no text, just the number" fallback the other
    // backends already use when they have nothing better.
    char buf[256] = {};
    DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             nullptr, code, MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US),
                             buf, sizeof(buf), nullptr);
    std::string s;
    if (n > 0) {
        s.assign(buf, n);
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n')) s.pop_back();
    }
    char num[32];
    std::snprintf(num, sizeof(num), " (0x%08lX)", static_cast<unsigned long>(code));
    return (s.empty() ? std::string("Win32 error") : s) + num;
}

std::string NarrowUtf16(const wchar_t* w) {
    if (!w || !w[0]) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string s(static_cast<size_t>(n - 1), '\0');  // n counts the NUL terminator
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

const char* ConnectorName(DISPLAYCONFIG_VIDEO_OUTPUT_TECHNOLOGY t) {
    switch (t) {
        case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HD15: return "VGA";
        case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DVI: return "DVI";
        case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI: return "HDMI";
        case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_LVDS: return "LVDS";
        case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL:
        case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED: return "DP";
        case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_SDI: return "SDI";
        case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL: return "INTERNAL";
        default: return "UNKNOWN";
    }
}

// Reads a monitor's raw EDID block straight out of the registry, via the
// same device interface path (`\\?\DISPLAY#...#{GUID}`) that
// DISPLAYCONFIG_TARGET_DEVICE_NAME::monitorDevicePath already gives
// Enumerate(). This is how Windows itself keeps the EDID it read from the
// monitor at plug-in time (HKLM\...\Enum\DISPLAY\...\Device Parameters\
// EDID) - a well-established technique, used because there is no DDC/CI
// I2C path to read EDID over in this fallback backend (see the file
// header). Used only for `dumpedid`; nothing else in this backend needs
// the raw bytes.
bool ReadEdidFromDevicePath(const wchar_t* devicePath, std::vector<uint8_t>& out,
                            std::string& err) {
    HDEVINFO devInfo = SetupDiGetClassDevsW(&kGuidMonitorInterface, nullptr, nullptr,
                                            DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
    if (devInfo == INVALID_HANDLE_VALUE) {
        err = "SetupDiGetClassDevs failed: " + Win32ErrorText(GetLastError());
        return false;
    }

    bool found = false;
    SP_DEVICE_INTERFACE_DATA ifaceData = {};
    ifaceData.cbSize = sizeof(ifaceData);
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(devInfo, nullptr, &kGuidMonitorInterface, i,
                                                  &ifaceData);
        ++i) {
        DWORD needed = 0;
        SetupDiGetDeviceInterfaceDetailW(devInfo, &ifaceData, nullptr, 0, &needed, nullptr);
        if (needed == 0) continue;

        std::vector<uint8_t> detailBuf(needed);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(detailBuf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        SP_DEVINFO_DATA devInfoData = {};
        devInfoData.cbSize = sizeof(devInfoData);
        if (!SetupDiGetDeviceInterfaceDetailW(devInfo, &ifaceData, detail, needed, nullptr,
                                              &devInfoData))
            continue;
        if (_wcsicmp(detail->DevicePath, devicePath) != 0) continue;

        HKEY hKey = SetupDiOpenDevRegKey(devInfo, &devInfoData, DICS_FLAG_GLOBAL, 0, DIREG_DEV,
                                         KEY_READ);
        if (hKey == INVALID_HANDLE_VALUE) {
            err = "SetupDiOpenDevRegKey failed: " + Win32ErrorText(GetLastError());
            break;
        }
        BYTE edidBuf[512] = {};
        DWORD size = sizeof(edidBuf);
        DWORD type = 0;
        LONG r = RegQueryValueExW(hKey, L"EDID", nullptr, &type, edidBuf, &size);
        RegCloseKey(hKey);
        if (r != ERROR_SUCCESS) {
            err = "reading the EDID registry value failed: " +
                  Win32ErrorText(static_cast<DWORD>(r));
            break;
        }
        out.assign(edidBuf, edidBuf + size);
        found = true;
        break;
    }

    SetupDiDestroyDeviceInfoList(devInfo);
    if (!found && err.empty())
        err = "no monitor device interface in the registry matched this display's device path";
    return found;
}

BOOL CALLBACK MonitorEnumProc(HMONITOR hMon, HDC, LPRECT, LPARAM lp) {
    auto* out = reinterpret_cast<std::vector<std::pair<std::wstring, HMONITOR>>*>(lp);
    MONITORINFOEXW mi = {};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(hMon, reinterpret_cast<MONITORINFO*>(&mi)))
        out->emplace_back(mi.szDevice, hMon);
    return TRUE;
}

class WindowsBackend : public Backend {
public:
    ~WindowsBackend() override {
        for (auto& arr : physMonitorArrays_)
            DestroyPhysicalMonitors(static_cast<DWORD>(arr.size()), arr.data());
    }

    const char* Name() const override { return "WINAPI"; }

    bool Init(std::string& /*err*/) override {
        // Dxva2.dll and User32.dll ship with every Windows install since
        // Vista - unlike a vendor DLL there is nothing here to detect, so
        // this always succeeds. A genuinely unsupported environment (no
        // WDDM driver) surfaces as a specific error from Enumerate().
        return true;
    }

    bool Enumerate(std::vector<Display>& out, std::string& err) override {
        UINT32 numPaths = 0, numModes = 0;
        LONG r = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &numPaths, &numModes);
        if (r != ERROR_SUCCESS) {
            err = "GetDisplayConfigBufferSizes failed: " + Win32ErrorText(static_cast<DWORD>(r));
            return false;
        }
        if (numPaths == 0) {
            err = "Windows reports no active display paths";
            return false;
        }

        std::vector<DISPLAYCONFIG_PATH_INFO> paths(numPaths);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(numModes);
        r = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &numPaths, paths.data(), &numModes,
                               modes.data(), nullptr);
        if (r != ERROR_SUCCESS) {
            err = "QueryDisplayConfig failed: " + Win32ErrorText(static_cast<DWORD>(r));
            return false;
        }

        std::vector<std::pair<std::wstring, HMONITOR>> monitors;
        EnumDisplayMonitors(nullptr, nullptr, &MonitorEnumProc,
                            reinterpret_cast<LPARAM>(&monitors));

        for (UINT32 i = 0; i < numPaths; ++i) {
            const auto& path = paths[i];

            DISPLAYCONFIG_SOURCE_DEVICE_NAME src = {};
            src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            src.header.size = sizeof(src);
            src.header.adapterId = path.sourceInfo.adapterId;
            src.header.id = path.sourceInfo.id;
            if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS) continue;

            DISPLAYCONFIG_TARGET_DEVICE_NAME tgt = {};
            tgt.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
            tgt.header.size = sizeof(tgt);
            tgt.header.adapterId = path.targetInfo.adapterId;
            tgt.header.id = path.targetInfo.id;
            if (DisplayConfigGetDeviceInfo(&tgt.header) != ERROR_SUCCESS) continue;

            HMONITOR hMon = nullptr;
            for (auto& mp : monitors) {
                if (mp.first == src.viewGdiDeviceName) {
                    hMon = mp.second;
                    break;
                }
            }
            if (!hMon) continue;  // path has no on-desktop presence (e.g. mirrored off)

            DWORD numPhys = 0;
            if (!GetNumberOfPhysicalMonitorsFromHMONITOR(hMon, &numPhys) || numPhys == 0)
                continue;
            std::vector<PHYSICAL_MONITOR> phys(numPhys);
            if (!GetPhysicalMonitorsFromHMONITOR(hMon, numPhys, phys.data())) continue;
            physMonitorArrays_.push_back(phys);  // kept alive for DestroyPhysicalMonitors

            for (DWORD p = 0; p < numPhys; ++p) {
                Display d;
                d.vendor = Vendor::kWindows;
                d.backendName = "WINAPI";
                d.connector = ConnectorName(tgt.outputTechnology);
                d.adapter = "(Windows Monitor Configuration API)";
                d.handle = phys[p].hPhysicalMonitor;

                if (numPhys == 1) {
                    // The common case: this HMONITOR maps to exactly one
                    // physical monitor, so the target's own identity applies.
                    d.model = NarrowUtf16(tgt.monitorFriendlyDeviceName);
                    if (tgt.flags.edidIdsValid) {
                        // Empirically verified against real hardware (ADL's
                        // own EDID read on the same monitor as ground
                        // truth): edidManufactureId comes back byte-swapped
                        // relative to the EDID's own big-endian packing -
                        // Windows evidently hands back a native (little-
                        // endian) machine-word read of the two EDID bytes
                        // rather than the spec's big-endian order. Swapping
                        // it back here reproduces the exact same PNPID the
                        // raw-EDID path computes. edidProductCodeId needs no
                        // such correction: the EDID's product code is
                        // little-endian to begin with, so a native read
                        // already matches (confirmed: the product-code half
                        // of the PNPID matched ADL's before this fix, only
                        // the manufacturer letters were wrong).
                        const uint16_t mfg = static_cast<uint16_t>(
                            (tgt.edidManufactureId << 8) | (tgt.edidManufactureId >> 8));
                        std::string decodeErr;
                        if (edid::DecodePnpId(mfg, tgt.edidProductCodeId, d.pnpId,
                                              decodeErr)) {
                            d.edidOk = true;
                        } else {
                            d.edidError = decodeErr;
                        }
                    } else {
                        d.edidError =
                            "Windows did not report EDID manufacturer/product IDs for "
                            "this display";
                    }

                    // Best-effort only: `dumpedid` wants the raw block too,
                    // but a failure here doesn't touch d.edidError above -
                    // that field is specifically about identity, and PNPID
                    // identification already succeeded via
                    // DISPLAYCONFIG_TARGET_DEVICE_NAME without needing this.
                    std::string rawErr;
                    ReadEdidFromDevicePath(tgt.monitorDevicePath, d.edidRaw, rawErr);
                } else {
                    // Rare (legacy multi-monitor-over-one-output hardware):
                    // Windows gives no supported way to say which of these N
                    // physical-monitor handles is *this* QueryDisplayConfig
                    // target - there is no query that maps a handle back to
                    // a target id - so none of them get an EDID-based
                    // identity here rather than guessing silently wrong.
                    // They still fall through the support list exactly like
                    // any other EDID-unreadable monitor.
                    d.model = NarrowUtf16(phys[p].szPhysicalMonitorDescription);
                    d.edidError = std::to_string(numPhys) +
                                  " physical monitors share this output - Windows "
                                  "cannot say which is which, so none get an identity";
                }

                out.push_back(d);
            }
        }

        if (out.empty()) {
            err = "no displays could be matched to a physical monitor handle";
            return false;
        }
        return true;
    }

    bool I2cWrite(const Display& d, uint8_t addr8, const uint8_t* data, size_t len,
                  std::string& err) override {
        pending_.valid = false;

        if (addr8 != ddcci::kAddrDdcCi) {
            err = "the Windows Monitor Configuration API only exposes the DDC/CI "
                  "command channel (I2C 0x6E); raw I2C at 0x" + Hex2(addr8) +
                  " (e.g. EDID at 0xA0) has no equivalent here - this display's "
                  "identity already came from Windows' own display configuration, "
                  "not a raw EDID read";
            return false;
        }

        std::vector<uint8_t> frame(data, data + len);
        std::vector<uint8_t> payload;
        std::string parseErr;
        if (!ddcci::ParseFrame(frame, payload, parseErr)) {
            err = "malformed outgoing frame: " + parseErr;
            return false;
        }

        const uint8_t opcode = payload[0];
        HANDLE h = static_cast<HANDLE>(d.handle);

        if (opcode == ddcci::kOpVcpSet) {
            if (payload.size() != 4) {
                err = "VCP Set payload is " + std::to_string(payload.size()) +
                      " bytes, but SetVCPFeature only carries a fixed 4-byte shape "
                      "(opcode, VCP code, value hi/lo) - the Windows fallback "
                      "backend cannot send anything longer or shorter";
                return false;
            }
            uint8_t vcpCode = payload[1];
            uint16_t value = static_cast<uint16_t>((payload[2] << 8) | payload[3]);
            if (!SetVCPFeature(h, vcpCode, value)) {
                err = "SetVCPFeature failed: " + Win32ErrorText(GetLastError());
                return false;
            }
            return true;
        }

        if (opcode == ddcci::kOpSaveSettings) {
            if (payload.size() != 1) {
                err = "Save Current Settings payload is " + std::to_string(payload.size()) +
                      " bytes, expected exactly 1 (the opcode alone)";
                return false;
            }
            if (!SaveCurrentSettings(h)) {
                err = "SaveCurrentSettings failed: " + Win32ErrorText(GetLastError());
                return false;
            }
            return true;
        }

        if (opcode == ddcci::kOpVcpRequest) {
            if (payload.size() != 2) {
                err = "VCP Request payload is " + std::to_string(payload.size()) +
                      " bytes, expected exactly 2 (opcode, VCP code)";
                return false;
            }
            pending_.valid = true;
            pending_.opcode = opcode;
            pending_.offset = 0;
            pending_.payload = payload;
            return true;
        }

        if (opcode == ddcci::kOpCapabilitiesRequest) {
            if (payload.size() != 3) {
                err = "Capabilities Request payload is " + std::to_string(payload.size()) +
                      " bytes, expected exactly 3 (opcode, offset hi/lo)";
                return false;
            }
            pending_.valid = true;
            pending_.opcode = opcode;
            pending_.offset = static_cast<uint16_t>((payload[1] << 8) | payload[2]);
            pending_.payload = payload;
            return true;
        }

        // Everything else - including a `raw` command with any other opcode,
        // or one of the four known opcodes at the wrong length - is exactly
        // the situation the Windows fallback cannot carry: there is no Win32
        // call that takes an arbitrary DDC/CI payload. Reported explicitly
        // rather than silently dropped, truncated, or mis-sent.
        err = "opcode 0x" + Hex2(opcode) + " with a " + std::to_string(payload.size()) +
              "-byte payload has no equivalent in the Windows Monitor Configuration "
              "API - it only exposes getvcp, setvcp, caps and --save; use "
              "--backend nvapi/igcl/adl (on a machine where one of them works) to "
              "send an arbitrary raw DDC/CI payload";
        return false;
    }

    bool I2cRead(const Display& d, uint8_t addr8, uint8_t* buf, size_t len,
                 std::string& err) override {
        if (addr8 != ddcci::kAddrDdcCi) {
            err = "the Windows Monitor Configuration API only exposes the DDC/CI "
                  "command channel (I2C 0x6E)";
            return false;
        }
        if (!pending_.valid) {
            err = "internal error: no pending Windows request to read a reply for";
            return false;
        }
        PendingRequest req = pending_;
        pending_.valid = false;
        HANDLE h = static_cast<HANDLE>(d.handle);

        std::vector<uint8_t> payload;
        if (req.opcode == ddcci::kOpVcpRequest) {
            uint8_t vcpCode = req.payload[1];
            MC_VCP_CODE_TYPE type = MC_SET_PARAMETER;
            DWORD current = 0, maximum = 0;
            if (!GetVCPFeatureAndVCPFeatureReply(h, vcpCode, &type, &current, &maximum)) {
                // Windows does not distinguish "monitor says unsupported"
                // from "any other I/O failure" the way the raw DDC/CI result
                // code does - both come back as GetLastError() here.
                err = "GetVCPFeatureAndVCPFeatureReply failed: " + Win32ErrorText(GetLastError());
                return false;
            }
            // See the MC_VCP_CODE_TYPE comment near its declaration: the
            // Win32 enum's sense is the opposite of the wire byte's.
            uint8_t wireType = (type == MC_SET_PARAMETER) ? 0 : 1;
            payload = {ddcci::kOpVcpReply,
                      0x00,
                      vcpCode,
                      wireType,
                      static_cast<uint8_t>(maximum >> 8),
                      static_cast<uint8_t>(maximum & 0xFF),
                      static_cast<uint8_t>(current >> 8),
                      static_cast<uint8_t>(current & 0xFF)};
        } else if (req.opcode == ddcci::kOpCapabilitiesRequest) {
            if (!EnsureCapsCached(h, err)) return false;
            const std::string& full = capsCache_[h];
            // Windows hands back the whole capabilities string in one call,
            // but the synthetic reply still has to fit the same 120-byte
            // DDC/CI payload cap a real monitor's own fragments do (3 bytes
            // of which are this reply's own opcode+offset header) - a real
            // monitor would never send a single fragment longer than that
            // either. So this chunks the cached string exactly the way a
            // real monitor's fragments would arrive, letting CmdCaps's
            // existing offset-driven loop in main.cpp reassemble it over
            // several reads instead of failing the whole command on a
            // string that is simply longer than one fragment can carry.
            constexpr size_t kMaxChunk = ddcci::kMaxPayload - 3;
            std::string chunk;
            if (req.offset < full.size())
                chunk = full.substr(req.offset, kMaxChunk);
            // else: leaving `chunk` empty signals "end of string" to
            // CmdCaps's fragment loop, exactly like a real monitor's final,
            // empty capabilities fragment would.
            payload = {ddcci::kOpCapabilitiesReply, static_cast<uint8_t>(req.offset >> 8),
                      static_cast<uint8_t>(req.offset & 0xFF)};
            payload.insert(payload.end(), chunk.begin(), chunk.end());
        } else {
            err = "internal error: unexpected pending Windows opcode";
            return false;
        }

        std::vector<uint8_t> frame;
        std::string buildErr;
        if (!ddcci::BuildReplyFrame(payload, frame, buildErr)) {
            err = "internal error building the synthetic reply: " + buildErr;
            return false;
        }
        size_t n = std::min(frame.size(), len);
        std::memcpy(buf, frame.data(), n);
        if (n < len) std::memset(buf + n, 0, len - n);
        return true;
    }

private:
    struct PendingRequest {
        bool valid = false;
        uint8_t opcode = 0;
        uint16_t offset = 0;  // capabilities request only
        std::vector<uint8_t> payload;
    };

    // Fetches and caches the whole capabilities string for one physical
    // monitor on first use. Windows hands back the complete string in one
    // call rather than fragment-by-fragment like real DDC/CI, so this
    // backend only ever needs to ask once per display.
    bool EnsureCapsCached(HANDLE h, std::string& err) {
        if (capsCache_.count(h)) return true;

        DWORD lenChars = 0;
        if (!GetCapabilitiesStringLength(h, &lenChars)) {
            err = "GetCapabilitiesStringLength failed: " + Win32ErrorText(GetLastError());
            return false;
        }
        if (lenChars == 0 || lenChars > kMaxCapsStringChars) {
            err = "monitor capabilities string length is " + std::to_string(lenChars) +
                  " characters, outside the 1-" + std::to_string(kMaxCapsStringChars) +
                  " sanity range this fallback backend accepts";
            return false;
        }

        std::vector<char> raw(lenChars, 0);
        if (!CapabilitiesRequestAndCapabilitiesReply(h, raw.data(), lenChars)) {
            err = "CapabilitiesRequestAndCapabilitiesReply failed: " +
                  Win32ErrorText(GetLastError());
            return false;
        }
        size_t n = 0;
        while (n < raw.size() && raw[n] != '\0') ++n;  // strip the trailing NUL(s)
        capsCache_[h] = std::string(raw.data(), n);
        return true;
    }

    PendingRequest pending_;
    std::map<HANDLE, std::string> capsCache_;
    std::vector<std::vector<PHYSICAL_MONITOR>> physMonitorArrays_;
};

}  // namespace

std::unique_ptr<Backend> MakeWindowsBackend() {
    return std::unique_ptr<Backend>(new WindowsBackend());
}

}  // namespace ddc
