// backend_nvapi.cpp - NVIDIA raw I2C over the DDC line via NVAPI.
//
// nvapi64.dll exports exactly one symbol, nvapi_QueryInterface, and every
// other entry point is fetched from it by numeric id. Those ids come from
// NVIDIA's own nvapi_interface.h (third_party/), so nothing here is guessed.
// Loading this way means the .exe has no link-time dependency on NVIDIA and
// still starts on an Intel-only machine.

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <map>

#include "backend.h"
#include "ddcci.h"
#include "edid.h"

namespace ddc {
namespace {

// ---- Minimal NVAPI type surface, matching third_party/nvapi.h ----

typedef int NvAPI_Status;
constexpr NvAPI_Status NVAPI_OK = 0;

typedef unsigned int NvU32;
typedef unsigned char NvU8;
typedef void* NvPhysicalGpuHandle;

constexpr NvU32 NVAPI_MAX_PHYSICAL_GPUS = 64;
constexpr NvU32 NVAPI_SHORT_STRING_MAX = 64;
constexpr NvU32 NV_EDID_DATA_SIZE = 256;
constexpr NvU32 NVAPI_I2C_SPEED_DEPRECATED = 0xFFFF;
constexpr NvU32 NVAPI_I2C_SPEED_100KHZ = 4;  // NV_I2C_SPEED enum ordinal

// MAKE_NVAPI_VERSION(t, v) == sizeof(t) | (v << 16)
constexpr NvU32 MakeVersion(size_t structSize, NvU32 ver) {
    return static_cast<NvU32>(structSize) | (ver << 16);
}

struct NV_I2C_INFO_V3 {
    NvU32 version;
    NvU32 displayMask;
    NvU8 bIsDDCPort;
    NvU8 i2cDevAddress;
    NvU8* pbI2cRegAddress;
    NvU32 regAddrSize;
    NvU8* pbData;
    NvU32 cbSize;
    NvU32 i2cSpeed;
    NvU32 i2cSpeedKhz;  // NV_I2C_SPEED enum
    NvU8 portId;
    NvU32 bIsPortIdSet;
};

struct NV_GPU_DISPLAYIDS {
    NvU32 version;
    NvU32 connectorType;
    NvU32 displayId;
    NvU32 flags;  // bitfield: isDynamic, ..., isConnected at bit 6
};

struct NV_EDID_V3 {
    NvU32 version;
    NvU8 EDID_Data[NV_EDID_DATA_SIZE];
    NvU32 sizeofEDID;
    NvU32 edidId;
    NvU32 offset;
};

// Bit positions inside NV_GPU_DISPLAYIDS::flags.
constexpr NvU32 kFlagIsActive = 1u << 2;
constexpr NvU32 kFlagIsConnected = 1u << 6;

// NV_MONITOR_CONN_TYPE values we care to name.
const char* ConnectorName(NvU32 t) {
    switch (t) {
        case 0: return "UNINITIALIZED";
        case 1: return "VGA";
        case 2: return "COMPONENT";
        case 3: return "SVIDEO";
        case 4: return "HDMI";
        case 5: return "DVI";
        case 6: return "LVDS";
        case 7: return "DP";
        case 8: return "COMPOSITE";
        default: return "UNKNOWN";
    }
}

// ---- Function pointer types ----

typedef void* (*PFN_QueryInterface)(NvU32 id);
typedef NvAPI_Status (*PFN_Initialize)();
typedef NvAPI_Status (*PFN_Unload)();
typedef NvAPI_Status (*PFN_GetErrorMessage)(NvAPI_Status, char*);
typedef NvAPI_Status (*PFN_EnumPhysicalGPUs)(NvPhysicalGpuHandle*, NvU32*);
typedef NvAPI_Status (*PFN_GPU_GetFullName)(NvPhysicalGpuHandle, char*);
typedef NvAPI_Status (*PFN_GPU_GetConnectedDisplayIds)(NvPhysicalGpuHandle,
                                                       NV_GPU_DISPLAYIDS*, NvU32*,
                                                       NvU32);
typedef NvAPI_Status (*PFN_GPU_GetEDID)(NvPhysicalGpuHandle, NvU32, NV_EDID_V3*);
typedef NvAPI_Status (*PFN_I2CRead)(NvPhysicalGpuHandle, NV_I2C_INFO_V3*);
typedef NvAPI_Status (*PFN_I2CWrite)(NvPhysicalGpuHandle, NV_I2C_INFO_V3*);

// Ids straight out of third_party/nvapi_interface.h.
constexpr NvU32 kIdInitialize = 0x0150E828;
constexpr NvU32 kIdUnload = 0xD22BDD7E;
constexpr NvU32 kIdGetErrorMessage = 0x6C2D048C;
constexpr NvU32 kIdEnumPhysicalGPUs = 0xE5AC921F;
constexpr NvU32 kIdGpuGetFullName = 0xCEEE8E9F;
constexpr NvU32 kIdGpuGetConnectedDisplayIds = 0x0078DBA2;
constexpr NvU32 kIdGpuGetEDID = 0x37D32E69;
constexpr NvU32 kIdI2CRead = 0x2FDE12C5;
constexpr NvU32 kIdI2CWrite = 0xE812EB07;

class NvapiBackend : public Backend {
public:
    ~NvapiBackend() override {
        if (unload_) unload_();
        if (dll_) FreeLibrary(dll_);
    }

    const char* Name() const override { return "NVAPI"; }

    bool Init(std::string& err) override {
#ifdef _WIN64
        const char* dllName = "nvapi64.dll";
#else
        const char* dllName = "nvapi.dll";
#endif
        dll_ = LoadLibraryA(dllName);
        if (!dll_) {
            err = std::string(dllName) +
                  " not found (no NVIDIA driver on this machine)";
            return false;
        }

        auto query = reinterpret_cast<PFN_QueryInterface>(
            reinterpret_cast<void*>(GetProcAddress(dll_, "nvapi_QueryInterface")));
        if (!query) {
            err = "nvapi_QueryInterface missing from the NVIDIA DLL";
            return false;
        }

        init_ = reinterpret_cast<PFN_Initialize>(query(kIdInitialize));
        unload_ = reinterpret_cast<PFN_Unload>(query(kIdUnload));
        getErrorMessage_ =
            reinterpret_cast<PFN_GetErrorMessage>(query(kIdGetErrorMessage));
        enumGpus_ =
            reinterpret_cast<PFN_EnumPhysicalGPUs>(query(kIdEnumPhysicalGPUs));
        getFullName_ =
            reinterpret_cast<PFN_GPU_GetFullName>(query(kIdGpuGetFullName));
        getDisplayIds_ = reinterpret_cast<PFN_GPU_GetConnectedDisplayIds>(
            query(kIdGpuGetConnectedDisplayIds));
        getEdid_ = reinterpret_cast<PFN_GPU_GetEDID>(query(kIdGpuGetEDID));
        i2cRead_ = reinterpret_cast<PFN_I2CRead>(query(kIdI2CRead));
        i2cWrite_ = reinterpret_cast<PFN_I2CWrite>(query(kIdI2CWrite));

        if (!init_ || !enumGpus_ || !getDisplayIds_ || !i2cRead_ || !i2cWrite_) {
            err = "this NVIDIA driver does not export the I2C entry points";
            return false;
        }

        NvAPI_Status st = init_();
        if (st != NVAPI_OK) {
            err = "NvAPI_Initialize failed: " + StatusText(st);
            return false;
        }
        return true;
    }

    bool Enumerate(std::vector<Display>& out, std::string& err) override {
        NvPhysicalGpuHandle gpus[NVAPI_MAX_PHYSICAL_GPUS] = {};
        NvU32 gpuCount = 0;
        NvAPI_Status st = enumGpus_(gpus, &gpuCount);
        if (st != NVAPI_OK) {
            err = "NvAPI_EnumPhysicalGPUs failed: " + StatusText(st);
            return false;
        }

        for (NvU32 g = 0; g < gpuCount; ++g) {
            std::string gpuName = "NVIDIA GPU";
            if (getFullName_) {
                char nameBuf[NVAPI_SHORT_STRING_MAX] = {};
                if (getFullName_(gpus[g], nameBuf) == NVAPI_OK) gpuName = nameBuf;
            }

            // First call with a null array asks for the count.
            NvU32 idCount = 0;
            st = getDisplayIds_(gpus[g], nullptr, &idCount, 0);
            if (st != NVAPI_OK || idCount == 0) continue;

            std::vector<NV_GPU_DISPLAYIDS> ids(idCount);
            for (auto& d : ids)
                d.version = MakeVersion(sizeof(NV_GPU_DISPLAYIDS), 3);
            st = getDisplayIds_(gpus[g], ids.data(), &idCount, 0);
            if (st != NVAPI_OK) continue;

            for (NvU32 i = 0; i < idCount; ++i) {
                if (!(ids[i].flags & kFlagIsConnected)) continue;

                Display d;
                d.vendor = Vendor::kNvidia;
                d.backendName = "NVAPI";
                d.connector = ConnectorName(ids[i].connectorType);
                d.adapter = gpuName;
                d.gpuIndex = g;
                d.displayId = ids[i].displayId;
                gpuHandles_[g] = gpus[g];

                std::vector<uint8_t> raw;
                std::string edidErr;
                if (ReadEdidBlock(gpus[g], ids[i].displayId, raw, edidErr)) {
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
        NV_I2C_INFO_V3 info = {};
        FillCommon(info, d, addr8);
        info.pbData = const_cast<NvU8*>(data);
        info.cbSize = static_cast<NvU32>(len);

        NvAPI_Status st = i2cWrite_(GpuFor(d), &info);
        if (st != NVAPI_OK) {
            err = "NvAPI_I2CWrite failed: " + StatusText(st);
            return false;
        }
        return true;
    }

    bool I2cRead(const Display& d, uint8_t addr8, uint8_t* buf, size_t len,
                 std::string& err) override {
        NV_I2C_INFO_V3 info = {};
        FillCommon(info, d, addr8);
        info.pbData = buf;
        info.cbSize = static_cast<NvU32>(len);

        NvAPI_Status st = i2cRead_(GpuFor(d), &info);
        if (st != NVAPI_OK) {
            err = "NvAPI_I2CRead failed: " + StatusText(st);
            return false;
        }
        return true;
    }

private:
    void FillCommon(NV_I2C_INFO_V3& info, const Display& d, uint8_t addr8) {
        info.version = MakeVersion(sizeof(NV_I2C_INFO_V3), 3);
        info.displayMask = d.displayId;
        info.bIsDDCPort = 1;  // required: the DDC line, not the aux port
        info.i2cDevAddress = addr8;
        // No register address, so transfers larger than 16 bytes are allowed.
        info.pbI2cRegAddress = nullptr;
        info.regAddrSize = 0;
        info.i2cSpeed = NVAPI_I2C_SPEED_DEPRECATED;
        info.i2cSpeedKhz = NVAPI_I2C_SPEED_100KHZ;
        info.portId = 0;
        info.bIsPortIdSet = 0;
    }

    NvPhysicalGpuHandle GpuFor(const Display& d) {
        auto it = gpuHandles_.find(d.gpuIndex);
        return it == gpuHandles_.end() ? nullptr : it->second;
    }

    bool ReadEdidBlock(NvPhysicalGpuHandle gpu, NvU32 displayId,
                       std::vector<uint8_t>& out, std::string& err) {
        if (!getEdid_) {
            err = "NvAPI_GPU_GetEDID unavailable";
            return false;
        }
        NV_EDID_V3 e = {};
        e.version = MakeVersion(sizeof(NV_EDID_V3), 3);
        e.offset = 0;
        NvAPI_Status st = getEdid_(gpu, displayId, &e);
        if (st != NVAPI_OK) {
            err = "NvAPI_GPU_GetEDID failed: " + StatusText(st);
            return false;
        }
        size_t n = e.sizeofEDID ? e.sizeofEDID : NV_EDID_DATA_SIZE;
        if (n > NV_EDID_DATA_SIZE) n = NV_EDID_DATA_SIZE;
        out.assign(e.EDID_Data, e.EDID_Data + n);
        return true;
    }

    std::string StatusText(NvAPI_Status st) {
        char buf[NVAPI_SHORT_STRING_MAX] = {};
        if (getErrorMessage_ && getErrorMessage_(st, buf) == NVAPI_OK && buf[0])
            return std::string(buf);
        char num[32];
        std::snprintf(num, sizeof(num), "status %d", st);
        return num;
    }

    HMODULE dll_ = nullptr;
    PFN_Initialize init_ = nullptr;
    PFN_Unload unload_ = nullptr;
    PFN_GetErrorMessage getErrorMessage_ = nullptr;
    PFN_EnumPhysicalGPUs enumGpus_ = nullptr;
    PFN_GPU_GetFullName getFullName_ = nullptr;
    PFN_GPU_GetConnectedDisplayIds getDisplayIds_ = nullptr;
    PFN_GPU_GetEDID getEdid_ = nullptr;
    PFN_I2CRead i2cRead_ = nullptr;
    PFN_I2CWrite i2cWrite_ = nullptr;
    std::map<uint32_t, NvPhysicalGpuHandle> gpuHandles_;
};

}  // namespace

std::unique_ptr<Backend> MakeNvapiBackend() {
    return std::unique_ptr<Backend>(new NvapiBackend());
}

}  // namespace ddc
