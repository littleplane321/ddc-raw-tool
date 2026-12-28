// backend_igcl.cpp - Intel raw I2C over the DDC line via the Intel Graphics
// Control Library (IGCL).
//
// ControlLib.dll ships with the Intel graphics driver and exports plain C
// symbols, so entry points come from GetProcAddress. As with the NVIDIA
// backend the DLL is loaded at run time, so this code costs nothing on a
// machine that has no Intel graphics.
//
// Struct layouts and enum values mirror third_party/igcl/igcl_api.h. Note
// that IGCL requires the process to be elevated for I2C *writes*; reads work
// unelevated.

#include <windows.h>

#include <cstdio>
#include <cstring>

#include "backend.h"
#include "ddcci.h"
#include "edid.h"

namespace ddc {
namespace {

// ---- Minimal IGCL type surface, matching igcl_api.h ----

typedef uint32_t ctl_result_t;
constexpr ctl_result_t CTL_RESULT_SUCCESS = 0x00000000;

// A handful of ctl_result_t values worth explaining in plain language when
// they show up, taken from igcl_api.h's full enum. Confirmed on real
// hardware: an 11th Gen (Tiger Lake) Iris Xe iGPU returns
// PLATFORM_NOT_SUPPORTED from ctlInit itself, before any device is even
// enumerated - this is the driver's own platform gate, not something this
// tool's call arguments can work around.
constexpr ctl_result_t CTL_RESULT_ERROR_UNSUPPORTED_VERSION = 0x40000009;
constexpr ctl_result_t CTL_RESULT_ERROR_PLATFORM_NOT_SUPPORTED = 0x40000020;
constexpr ctl_result_t CTL_RESULT_ERROR_INSUFFICIENT_PERMISSIONS = 0x40000006;

typedef void* ctl_api_handle_t;
typedef void* ctl_device_adapter_handle_t;
typedef void* ctl_display_output_handle_t;

constexpr uint32_t CTL_I2C_MAX_DATA_SIZE = 0x0080;  // 128 bytes
constexpr uint32_t CTL_MAX_DEVICE_NAME_LEN = 100;

// ctl_operation_type_t
constexpr uint32_t CTL_OPERATION_TYPE_READ = 1;
constexpr uint32_t CTL_OPERATION_TYPE_WRITE = 2;

// ctl_display_config_flag_t
constexpr uint32_t CTL_DISPLAY_CONFIG_FLAG_DISPLAY_ACTIVE = 1u << 0;
constexpr uint32_t CTL_DISPLAY_CONFIG_FLAG_DISPLAY_ATTACHED = 1u << 1;

// ctl_display_output_types_t
const char* OutputTypeName(uint32_t t) {
    switch (t) {
        case 0: return "INVALID";
        case 1: return "DP";
        case 2: return "HDMI";
        case 3: return "DVI";
        case 4: return "MIPI";
        case 5: return "CRT";
        default: return "UNKNOWN";
    }
}

#pragma pack(push, 1)

struct ctl_application_id_t {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t Data4[8];
};

struct ctl_init_args_t {
    uint32_t Size;
    uint8_t Version;
    uint32_t AppVersion;
    uint32_t flags;            // ctl_init_flags_t
    uint32_t SupportedVersion; // [out]
    ctl_application_id_t ApplicationUID;
};

struct ctl_i2c_access_args_t {
    uint32_t Size;
    uint8_t Version;
    uint32_t DataSize;
    uint32_t Address;
    uint32_t OpType;
    uint32_t Offset;
    uint32_t Flags;
    uint64_t RAD;
    uint8_t Data[CTL_I2C_MAX_DATA_SIZE];
};

#pragma pack(pop)

// Only the leading fields of ctl_display_properties_t are read here; the
// struct is passed by pointer with its full declared size, so the tail is
// reserved space the driver may write into.
struct ctl_display_properties_head_t {
    uint32_t Size;
    uint8_t Version;
    uint32_t Os_display_encoder_handle;
    uint32_t Type;
    uint32_t AttachedDisplayMuxType;
    uint32_t ProtocolConverterOutput;
    uint32_t SupportedSpec;
    uint32_t SupportedOutputBPCFlags;
    uint32_t ProtocolConverterType;
    uint32_t DisplayConfigFlags;
};
// Generous upper bound so the driver never writes past our buffer.
constexpr size_t kDisplayPropsBufSize = 1024;

struct ctl_device_adapter_properties_head_t {
    void* pDeviceID;
    uint32_t device_id_size;
    uint32_t device_type;
    uint32_t supported_subfunction_flags;
    uint64_t driver_version;
};
constexpr size_t kAdapterPropsBufSize = 2048;

typedef ctl_result_t(__cdecl* PFN_ctlInit)(ctl_init_args_t*, ctl_api_handle_t*);
typedef ctl_result_t(__cdecl* PFN_ctlClose)(ctl_api_handle_t);
typedef ctl_result_t(__cdecl* PFN_ctlEnumerateDevices)(ctl_api_handle_t, uint32_t*,
                                                       ctl_device_adapter_handle_t*);
typedef ctl_result_t(__cdecl* PFN_ctlEnumerateDisplayOutputs)(
    ctl_device_adapter_handle_t, uint32_t*, ctl_display_output_handle_t*);
typedef ctl_result_t(__cdecl* PFN_ctlGetDisplayProperties)(
    ctl_display_output_handle_t, void*);
typedef ctl_result_t(__cdecl* PFN_ctlI2CAccess)(ctl_display_output_handle_t,
                                                ctl_i2c_access_args_t*);

bool IsProcessElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation = {};
    DWORD size = sizeof(elevation);
    bool ok = GetTokenInformation(token, TokenElevation, &elevation,
                                  sizeof(elevation), &size) != 0;
    CloseHandle(token);
    return ok && elevation.TokenIsElevated != 0;
}

class IgclBackend : public Backend {
public:
    ~IgclBackend() override {
        if (close_ && api_) close_(api_);
        if (dll_) FreeLibrary(dll_);
    }

    const char* Name() const override { return "IGCL"; }

    bool WriteNeedsAdmin() const override { return true; }

    bool Init(std::string& err) override {
        // The loader normally sits next to the Intel driver in System32; try
        // the plain name first so the standard search path applies.
        dll_ = LoadLibraryA("ControlLib.dll");
        if (!dll_) dll_ = LoadLibraryA("ControlLib");
        if (!dll_) {
            err = "ControlLib.dll not found (no Intel graphics driver, or the "
                  "driver predates the Intel Graphics Control Library)";
            return false;
        }

        init_ = reinterpret_cast<PFN_ctlInit>(
            reinterpret_cast<void*>(GetProcAddress(dll_, "ctlInit")));
        close_ = reinterpret_cast<PFN_ctlClose>(
            reinterpret_cast<void*>(GetProcAddress(dll_, "ctlClose")));
        enumDevices_ = reinterpret_cast<PFN_ctlEnumerateDevices>(
            reinterpret_cast<void*>(GetProcAddress(dll_, "ctlEnumerateDevices")));
        enumOutputs_ = reinterpret_cast<PFN_ctlEnumerateDisplayOutputs>(
            reinterpret_cast<void*>(GetProcAddress(dll_, "ctlEnumerateDisplayOutputs")));
        getDisplayProps_ = reinterpret_cast<PFN_ctlGetDisplayProperties>(
            reinterpret_cast<void*>(GetProcAddress(dll_, "ctlGetDisplayProperties")));
        i2cAccess_ = reinterpret_cast<PFN_ctlI2CAccess>(
            reinterpret_cast<void*>(GetProcAddress(dll_, "ctlI2CAccess")));

        if (!init_ || !enumDevices_ || !enumOutputs_ || !i2cAccess_) {
            err = "ControlLib.dll is missing the I2C entry points";
            return false;
        }

        ctl_init_args_t args = {};
        args.Size = sizeof(args);
        args.Version = 0;
        // CTL_MAKE_VERSION(major, minor) == (major << 16) | minor
        args.AppVersion = (1u << 16) | 0u;
        ctl_result_t r = init_(&args, &api_);
        if (r != CTL_RESULT_SUCCESS) {
            err = "ctlInit failed: " + ResultText(r);
            return false;
        }
        return true;
    }

    bool Enumerate(std::vector<Display>& out, std::string& err) override {
        uint32_t adapterCount = 0;
        ctl_result_t r = enumDevices_(api_, &adapterCount, nullptr);
        if (r != CTL_RESULT_SUCCESS || adapterCount == 0) {
            err = "ctlEnumerateDevices found no Intel adapter: " + ResultText(r);
            return false;
        }

        std::vector<ctl_device_adapter_handle_t> adapters(adapterCount, nullptr);
        r = enumDevices_(api_, &adapterCount, adapters.data());
        if (r != CTL_RESULT_SUCCESS) {
            err = "ctlEnumerateDevices failed: " + ResultText(r);
            return false;
        }

        for (uint32_t a = 0; a < adapterCount; ++a) {
            uint32_t outputCount = 0;
            r = enumOutputs_(adapters[a], &outputCount, nullptr);
            if (r != CTL_RESULT_SUCCESS || outputCount == 0) continue;

            std::vector<ctl_display_output_handle_t> outputs(outputCount, nullptr);
            r = enumOutputs_(adapters[a], &outputCount, outputs.data());
            if (r != CTL_RESULT_SUCCESS) continue;

            for (uint32_t i = 0; i < outputCount; ++i) {
                if (!outputs[i]) continue;

                uint32_t type = 0, cfgFlags = 0;
                if (!QueryDisplayProps(outputs[i], type, cfgFlags)) continue;
                if (!(cfgFlags & CTL_DISPLAY_CONFIG_FLAG_DISPLAY_ATTACHED))
                    continue;

                Display d;
                d.vendor = Vendor::kIntel;
                d.backendName = "IGCL";
                d.connector = OutputTypeName(type);
                d.adapter = "Intel Graphics";
                d.gpuIndex = a;
                d.handle = outputs[i];

                std::vector<uint8_t> raw;
                std::string edidErr;
                if (ReadEdidOverI2c(d, raw, edidErr)) {
                    d.edidRaw = raw;  // kept for `dumpedid` even if parsing below fails
                    edid::Info info;
                    if (edid::Parse(raw, info, edidErr)) {
                        d.pnpId = info.pnpId;
                        d.model = info.modelName;
                        d.serial = info.serial;
                        d.edidOk = true;
                    }
                }
                if (!d.edidOk) d.edidError = edidErr;

                out.push_back(d);
            }
        }
        return true;
    }

    bool I2cWrite(const Display& d, uint8_t addr8, const uint8_t* data, size_t len,
                  std::string& err) override {
        if (len > CTL_I2C_MAX_DATA_SIZE) {
            err = "transfer larger than the 128-byte IGCL I2C buffer";
            return false;
        }
        if (!IsProcessElevated()) {
            err = "IGCL I2C writes require an elevated process; run this from "
                  "an Administrator prompt";
            return false;
        }

        ctl_i2c_access_args_t args = {};
        args.Size = sizeof(args);
        args.Version = 0;
        args.OpType = CTL_OPERATION_TYPE_WRITE;
        args.Address = addr8;
        args.Offset = 0;
        args.Flags = 0;
        args.DataSize = static_cast<uint32_t>(len);
        std::memcpy(args.Data, data, len);

        ctl_result_t r = i2cAccess_(
            static_cast<ctl_display_output_handle_t>(d.handle), &args);
        if (r != CTL_RESULT_SUCCESS) {
            err = "ctlI2CAccess write failed: " + ResultText(r);
            return false;
        }
        return true;
    }

    bool I2cRead(const Display& d, uint8_t addr8, uint8_t* buf, size_t len,
                 std::string& err) override {
        return I2cReadOffset(d, addr8, 0, buf, len, err);
    }

private:
    bool I2cReadOffset(const Display& d, uint8_t addr8, uint32_t offset,
                       uint8_t* buf, size_t len, std::string& err) {
        if (len > CTL_I2C_MAX_DATA_SIZE) {
            err = "transfer larger than the 128-byte IGCL I2C buffer";
            return false;
        }

        ctl_i2c_access_args_t args = {};
        args.Size = sizeof(args);
        args.Version = 0;
        args.OpType = CTL_OPERATION_TYPE_READ;
        args.Address = addr8;
        args.Offset = offset;
        args.Flags = 0;
        args.DataSize = static_cast<uint32_t>(len);

        ctl_result_t r = i2cAccess_(
            static_cast<ctl_display_output_handle_t>(d.handle), &args);
        if (r != CTL_RESULT_SUCCESS) {
            err = "ctlI2CAccess read failed: " + ResultText(r);
            return false;
        }
        size_t got = args.DataSize < len ? args.DataSize : len;
        std::memcpy(buf, args.Data, got);
        if (got < len) {
            err = "short I2C read";
            return false;
        }
        return true;
    }

    bool QueryDisplayProps(ctl_display_output_handle_t h, uint32_t& type,
                           uint32_t& cfgFlags) {
        if (!getDisplayProps_) return false;
        std::vector<uint8_t> buf(kDisplayPropsBufSize, 0);
        auto* head = reinterpret_cast<ctl_display_properties_head_t*>(buf.data());
        head->Size = static_cast<uint32_t>(buf.size());
        head->Version = 0;
        if (getDisplayProps_(h, buf.data()) != CTL_RESULT_SUCCESS) return false;
        type = head->Type;
        cfgFlags = head->DisplayConfigFlags;
        return true;
    }

    // EDID lives at I2C 0xA0 and is addressed by a one-byte offset, so it is
    // read with the args' Offset field rather than a separate write.
    bool ReadEdidOverI2c(const Display& d, std::vector<uint8_t>& out,
                         std::string& err) {
        out.assign(128, 0);
        return I2cReadOffset(d, ddcci::kAddrEdid, 0, out.data(), out.size(), err);
    }

    std::string ResultText(ctl_result_t r) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "0x%08X", r);
        std::string s = buf;
        if (r == CTL_RESULT_ERROR_PLATFORM_NOT_SUPPORTED) {
            s += " (PLATFORM_NOT_SUPPORTED - this Intel GPU generation is not "
                 "supported by the installed Intel Graphics Control Library; "
                 "IGCL's I2C access is documented as available on Alder Lake "
                 "(12th Gen) and later, so an 11th-Gen-or-older iGPU such as "
                 "Tiger Lake/Iris Xe is expected to fail here regardless of "
                 "driver version. Not something this tool can work around.)";
        } else if (r == CTL_RESULT_ERROR_UNSUPPORTED_VERSION) {
            s += " (UNSUPPORTED_VERSION - the installed Intel graphics driver's "
                 "ControlLib.dll does not implement the IGCL version this tool "
                 "asked for; try updating the Intel graphics driver.)";
        } else if (r == CTL_RESULT_ERROR_INSUFFICIENT_PERMISSIONS) {
            s += " (INSUFFICIENT_PERMISSIONS - re-run from an Administrator "
                 "prompt.)";
        }
        return s;
    }

    HMODULE dll_ = nullptr;
    ctl_api_handle_t api_ = nullptr;
    PFN_ctlInit init_ = nullptr;
    PFN_ctlClose close_ = nullptr;
    PFN_ctlEnumerateDevices enumDevices_ = nullptr;
    PFN_ctlEnumerateDisplayOutputs enumOutputs_ = nullptr;
    PFN_ctlGetDisplayProperties getDisplayProps_ = nullptr;
    PFN_ctlI2CAccess i2cAccess_ = nullptr;
};

}  // namespace

std::unique_ptr<Backend> MakeIgclBackend() {
    return std::unique_ptr<Backend>(new IgclBackend());
}

}  // namespace ddc
