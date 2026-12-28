// backend.h - Vendor-independent view of "a display I can push I2C bytes to".
//
// Both backends load their vendor DLL at run time rather than linking to it,
// so one .exe runs on an NVIDIA box, an Intel box, or a machine with both.
// A backend that finds no DLL simply reports itself unavailable.

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ddc {

enum class Vendor { kNvidia, kIntel, kAmd, kWindows };

// One physical display reachable through one backend.
struct Display {
    Vendor vendor = Vendor::kNvidia;
    std::string backendName;  // "NVAPI" / "IGCL" / "ADL"
    std::string connector;    // "DP", "HDMI", ... as reported by the driver
    std::string adapter;      // GPU/adapter description

    // Backend-private addressing.
    uint32_t gpuIndex = 0;
    uint32_t displayId = 0;   // NVAPI display id
    void* handle = nullptr;   // IGCL ctl_display_output_handle_t

    // Filled in from the monitor's EDID.
    std::string pnpId;
    std::string model;
    std::string serial;
    bool edidOk = false;
    std::string edidError;

    // The raw EDID block exactly as read from the display, kept alongside
    // the parsed fields above so `dumpedid` can save it even when edidOk is
    // false (parsing a malformed EDID is a good reason to want the raw
    // bytes, not a reason to withhold them) or when the monitor's PNPID is
    // not on the support list - reading EDID is never gated by that list
    // (see supportlist.h), and neither is this.
    std::vector<uint8_t> edidRaw;

    std::string Label() const {
        std::string s = backendName + " " + connector;
        if (!pnpId.empty()) s += " " + pnpId;
        if (!model.empty()) s += " (" + model + ")";
        return s;
    }
};

class Backend {
public:
    virtual ~Backend() = default;

    virtual const char* Name() const = 0;

    // Loads the vendor DLL and initialises the SDK. Returns false with a
    // human-readable reason when the vendor's stack is not present, which is
    // the normal case for the other vendor's machine.
    virtual bool Init(std::string& err) = 0;

    // Lists connected displays, EDID already read and parsed.
    virtual bool Enumerate(std::vector<Display>& out, std::string& err) = 0;

    // Raw I2C transfers. `addr8` is the slave address shifted left by one
    // (0x6E for DDC/CI, 0xA0 for EDID), matching both vendors' conventions.
    virtual bool I2cWrite(const Display& d, uint8_t addr8, const uint8_t* data,
                          size_t len, std::string& err) = 0;
    virtual bool I2cRead(const Display& d, uint8_t addr8, uint8_t* buf, size_t len,
                         std::string& err) = 0;

    // True when writes need an elevated process on this backend.
    virtual bool WriteNeedsAdmin() const { return false; }
};

std::unique_ptr<Backend> MakeNvapiBackend();
std::unique_ptr<Backend> MakeIgclBackend();
std::unique_ptr<Backend> MakeAdlBackend();

// Last-resort fallback used only when none of the three vendor backends can
// reach this machine's GPU driver. Talks to Windows' own Monitor
// Configuration API (Dxva2.dll) instead of a vendor SDK - see
// backend_windows.cpp for exactly what that API can and cannot do.
std::unique_ptr<Backend> MakeWindowsBackend();

}  // namespace ddc
