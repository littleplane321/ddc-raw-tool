// backend_adl.cpp - AMD raw DDC/CI via the AMD Display Library (ADL).
//
// atiadlxx.dll ships with the Radeon driver and exports plain C symbols, so
// entry points come from GetProcAddress. As with the other two backends the
// DLL is loaded at run time, so this costs nothing on a machine with no AMD
// graphics.
//
// Why DDCBlockAccess rather than the I2C entry points
// ---------------------------------------------------
// ADL exposes two ways down to the wire, and only one of them can aim at a
// particular monitor:
//
//   ADL_Display_WriteAndReadI2C          picks a *hardware I2C line* (iLine),
//                                        not a display, and caps a write at
//                                        ADL_DL_I2C_MAXWRITEDATASIZE = 12
//                                        bytes - far under our 120.
//   ADL_Display_WriteAndReadI2CLargePayload
//                                        lifts the size cap but still selects
//                                        a line, and nothing in ADL maps a
//                                        display to its line.
//   ADL_Display_DDCBlockAccess_Get       takes (adapter index, display index)
//                                        and carries a whole DDC block both
//                                        ways. This is the one that can
//                                        address one monitor, so it is what
//                                        this backend uses.
//
// AMD's DDC block includes the destination address byte at the head of the
// buffer, unlike NVAPI and IGCL where the address is a separate field. That
// difference is absorbed here so the shared code above sees the same
// interface for all three vendors.
//
// Struct layouts and constants mirror third_party/adl/adl_structures.h and
// adl_defines.h.

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

#include "backend.h"
#include "ddcci.h"
#include "edid.h"

namespace ddc {
namespace {

// ---- Minimal ADL type surface, matching the official headers ----

constexpr int ADL_OK = 0;
constexpr int ADL_MAX_PATH = 256;
constexpr int ADL_MAX_EDIDDATA_SIZE = 256;
constexpr int ADL_DISPLAY_DISPLAYINFO_DISPLAYCONNECTED = 0x00000001;

// iOption values for ADL_Display_DDCBlockAccess_Get.
constexpr int ADL_DDC_OPTION_SWITCHDDC2 = 0x00000001;
constexpr int ADL_DDC_OPTION_COMBOWRITEREAD = 0x00000010;

// ADL_DISPLAY_CONTYPE_*
const char* ConnectorName(int t) {
    switch (t) {
        case 1: return "VGA";
        case 2: return "DVI-D";
        case 3: return "DVI-I";
        case 10: return "HDMI";
        case 11: return "HDMI-B";
        case 15: return "DP";
        default: return "UNKNOWN";
    }
}

struct ADLDisplayID {
    int iDisplayLogicalIndex;
    int iDisplayPhysicalIndex;
    int iDisplayLogicalAdapterIndex;
    int iDisplayPhysicalAdapterIndex;
};

struct ADLDisplayInfo {
    ADLDisplayID displayID;
    int iDisplayControllerIndex;
    char strDisplayName[ADL_MAX_PATH];
    char strDisplayManufacturerName[ADL_MAX_PATH];
    int iDisplayType;
    int iDisplayOutputType;
    int iDisplayConnector;
    int iDisplayInfoMask;
    int iDisplayInfoValue;
};

struct AdapterInfo {
    int iSize;
    int iAdapterIndex;
    char strUDID[ADL_MAX_PATH];
    int iBusNumber;
    int iDeviceNumber;
    int iFunctionNumber;
    int iVendorID;
    char strAdapterName[ADL_MAX_PATH];
    char strDisplayName[ADL_MAX_PATH];
    int iPresent;
    int iExist;
    char strDriverPath[ADL_MAX_PATH];
    char strDriverPathExt[ADL_MAX_PATH];
    char strPNPString[ADL_MAX_PATH];
    int iOSDisplayIndex;
};

struct ADLDisplayEDIDData {
    int iSize;
    int iFlag;
    int iEDIDSize;
    int iBlockIndex;
    char cEDIDData[ADL_MAX_EDIDDATA_SIZE];
    int iReserved[4];
};

typedef void* ADL_CONTEXT_HANDLE;
typedef void*(__stdcall* ADL_MAIN_MALLOC_CALLBACK)(int);

void* __stdcall AdlAlloc(int size) { return std::malloc(static_cast<size_t>(size)); }

// ADL2_* is the context-based, thread-safe half of the API; prefer it and
// fall back to the legacy ADL_* entry points on older drivers.
typedef int(__stdcall* PFN_ADL2_Main_Control_Create)(ADL_MAIN_MALLOC_CALLBACK, int,
                                                     ADL_CONTEXT_HANDLE*);
typedef int(__stdcall* PFN_ADL2_Main_Control_Destroy)(ADL_CONTEXT_HANDLE);
typedef int(__stdcall* PFN_ADL2_Adapter_NumberOfAdapters_Get)(ADL_CONTEXT_HANDLE,
                                                              int*);
typedef int(__stdcall* PFN_ADL2_Adapter_AdapterInfo_Get)(ADL_CONTEXT_HANDLE,
                                                         AdapterInfo*, int);
typedef int(__stdcall* PFN_ADL2_Display_DisplayInfo_Get)(ADL_CONTEXT_HANDLE, int,
                                                         int*, ADLDisplayInfo**,
                                                         int);
typedef int(__stdcall* PFN_ADL2_Display_EdidData_Get)(ADL_CONTEXT_HANDLE, int, int,
                                                      ADLDisplayEDIDData*);
typedef int(__stdcall* PFN_ADL2_Display_DDCBlockAccess_Get)(ADL_CONTEXT_HANDLE, int,
                                                            int, int, int, int,
                                                            char*, int*, char*);

typedef int(__stdcall* PFN_ADL_Main_Control_Create)(ADL_MAIN_MALLOC_CALLBACK, int);
typedef int(__stdcall* PFN_ADL_Main_Control_Destroy)();
typedef int(__stdcall* PFN_ADL_Adapter_NumberOfAdapters_Get)(int*);
typedef int(__stdcall* PFN_ADL_Adapter_AdapterInfo_Get)(AdapterInfo*, int);
typedef int(__stdcall* PFN_ADL_Display_DisplayInfo_Get)(int, int*, ADLDisplayInfo**,
                                                        int);
typedef int(__stdcall* PFN_ADL_Display_EdidData_Get)(int, int, ADLDisplayEDIDData*);
typedef int(__stdcall* PFN_ADL_Display_DDCBlockAccess_Get)(int, int, int, int, int,
                                                           char*, int*, char*);

// Per-display addressing for this backend, packed into Display::displayId so
// the shared structure needs no AMD-specific field.
inline uint32_t PackIds(int adapterIndex, int displayIndex) {
    return (static_cast<uint32_t>(adapterIndex & 0xFFFF) << 16) |
           static_cast<uint32_t>(displayIndex & 0xFFFF);
}
inline int UnpackAdapter(uint32_t v) { return static_cast<int>(v >> 16); }
inline int UnpackDisplay(uint32_t v) { return static_cast<int>(v & 0xFFFF); }

class AdlBackend : public Backend {
public:
    ~AdlBackend() override {
        if (destroy2_ && context_) destroy2_(context_);
        else if (destroy_) destroy_();
        if (dll_) FreeLibrary(dll_);
    }

    const char* Name() const override { return "ADL"; }

    bool Init(std::string& err) override {
#ifdef _WIN64
        const char* primary = "atiadlxx.dll";
        const char* secondary = "atiadlxy.dll";
#else
        const char* primary = "atiadlxy.dll";
        const char* secondary = "atiadlxx.dll";
#endif
        dll_ = LoadLibraryA(primary);
        if (!dll_) dll_ = LoadLibraryA(secondary);
        if (!dll_) {
            err = std::string(primary) +
                  " not found (no AMD Radeon driver on this machine)";
            return false;
        }

        auto sym = [&](const char* n) -> void* {
            return reinterpret_cast<void*>(GetProcAddress(dll_, n));
        };

        create2_ = reinterpret_cast<PFN_ADL2_Main_Control_Create>(
            sym("ADL2_Main_Control_Create"));
        destroy2_ = reinterpret_cast<PFN_ADL2_Main_Control_Destroy>(
            sym("ADL2_Main_Control_Destroy"));
        numAdapters2_ = reinterpret_cast<PFN_ADL2_Adapter_NumberOfAdapters_Get>(
            sym("ADL2_Adapter_NumberOfAdapters_Get"));
        adapterInfo2_ = reinterpret_cast<PFN_ADL2_Adapter_AdapterInfo_Get>(
            sym("ADL2_Adapter_AdapterInfo_Get"));
        displayInfo2_ = reinterpret_cast<PFN_ADL2_Display_DisplayInfo_Get>(
            sym("ADL2_Display_DisplayInfo_Get"));
        edid2_ = reinterpret_cast<PFN_ADL2_Display_EdidData_Get>(
            sym("ADL2_Display_EdidData_Get"));
        ddc2_ = reinterpret_cast<PFN_ADL2_Display_DDCBlockAccess_Get>(
            sym("ADL2_Display_DDCBlockAccess_Get"));

        create_ = reinterpret_cast<PFN_ADL_Main_Control_Create>(
            sym("ADL_Main_Control_Create"));
        destroy_ = reinterpret_cast<PFN_ADL_Main_Control_Destroy>(
            sym("ADL_Main_Control_Destroy"));
        numAdapters_ = reinterpret_cast<PFN_ADL_Adapter_NumberOfAdapters_Get>(
            sym("ADL_Adapter_NumberOfAdapters_Get"));
        adapterInfo_ = reinterpret_cast<PFN_ADL_Adapter_AdapterInfo_Get>(
            sym("ADL_Adapter_AdapterInfo_Get"));
        displayInfo_ = reinterpret_cast<PFN_ADL_Display_DisplayInfo_Get>(
            sym("ADL_Display_DisplayInfo_Get"));
        edid_ = reinterpret_cast<PFN_ADL_Display_EdidData_Get>(
            sym("ADL_Display_EdidData_Get"));
        ddc_ = reinterpret_cast<PFN_ADL_Display_DDCBlockAccess_Get>(
            sym("ADL_Display_DDCBlockAccess_Get"));

        // Pass 1 so ADL enumerates only adapters that are actually present.
        if (create2_ && numAdapters2_ && displayInfo2_ && ddc2_) {
            int r = create2_(AdlAlloc, 1, &context_);
            if (r != ADL_OK) {
                err = "ADL2_Main_Control_Create failed: " + ResultText(r);
                return false;
            }
            useAdl2_ = true;
            return true;
        }
        if (create_ && numAdapters_ && displayInfo_ && ddc_) {
            int r = create_(AdlAlloc, 1);
            if (r != ADL_OK) {
                err = "ADL_Main_Control_Create failed: " + ResultText(r);
                return false;
            }
            useAdl2_ = false;
            return true;
        }
        err = "atiadlxx.dll is missing the DDC block access entry points";
        return false;
    }

    bool Enumerate(std::vector<Display>& out, std::string& err) override {
        int adapterCount = 0;
        int r = useAdl2_ ? numAdapters2_(context_, &adapterCount)
                         : numAdapters_(&adapterCount);
        if (r != ADL_OK || adapterCount <= 0) {
            err = "no AMD adapters reported: " + ResultText(r);
            return false;
        }

        std::vector<AdapterInfo> adapters(adapterCount);
        std::memset(adapters.data(), 0, sizeof(AdapterInfo) * adapterCount);
        for (auto& a : adapters) a.iSize = sizeof(AdapterInfo);
        const int infoBytes =
            static_cast<int>(sizeof(AdapterInfo) * adapterCount);
        r = useAdl2_ ? adapterInfo2_(context_, adapters.data(), infoBytes)
                     : adapterInfo_(adapters.data(), infoBytes);
        if (r != ADL_OK) {
            err = "ADL_Adapter_AdapterInfo_Get failed: " + ResultText(r);
            return false;
        }

        // A monitor shows up once per adapter that can see it. Only the
        // adapter it is physically wired to may talk DDC to it, and dropping
        // the rest also stops the same panel appearing several times.
        for (int a = 0; a < adapterCount; ++a) {
            if (!adapters[a].iPresent) continue;

            int displayCount = 0;
            ADLDisplayInfo* infos = nullptr;
            r = useAdl2_ ? displayInfo2_(context_, adapters[a].iAdapterIndex,
                                         &displayCount, &infos, 0)
                         : displayInfo_(adapters[a].iAdapterIndex, &displayCount,
                                        &infos, 0);
            if (r != ADL_OK || !infos) continue;

            for (int i = 0; i < displayCount; ++i) {
                const ADLDisplayInfo& di = infos[i];
                if (!(di.iDisplayInfoValue &
                      ADL_DISPLAY_DISPLAYINFO_DISPLAYCONNECTED))
                    continue;
                if (di.displayID.iDisplayPhysicalAdapterIndex !=
                    adapters[a].iAdapterIndex)
                    continue;  // seen from a non-local adapter

                Display d;
                d.vendor = Vendor::kAmd;
                d.backendName = "ADL";
                d.connector = ConnectorName(di.iDisplayConnector);
                d.adapter = adapters[a].strAdapterName;
                d.gpuIndex = static_cast<uint32_t>(a);
                d.displayId = PackIds(adapters[a].iAdapterIndex,
                                      di.displayID.iDisplayLogicalIndex);

                std::vector<uint8_t> raw;
                std::string edidErr;
                if (ReadEdidBlock(adapters[a].iAdapterIndex,
                                  di.displayID.iDisplayLogicalIndex, raw,
                                  edidErr)) {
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
            std::free(infos);
        }
        return true;
    }

    // Confirmed against AMD's own public sample (GPUOpen-LibrariesAndSDKs/
    // display-library, Sample/DDCBlockAccess): DDCBlockAccess_Get's send
    // buffer is raw bytes for the I2C write phase, address byte included -
    // ADL does not take an address as a separate parameter the way NVAPI and
    // IGCL do. A plain write is [0x6E][0x51][0x80|len][payload][checksum]:
    // the destination address (0x6E) prepended to the standard DDC/CI frame.
    bool I2cWrite(const Display& d, uint8_t addr8, const uint8_t* data, size_t len,
                  std::string& err) override {
        std::vector<char> send;
        BuildSendBuffer(addr8, data, len, send);

        int recvLen = 0;
        int r = BlockAccess(d, static_cast<int>(send.size()), send.data(),
                            &recvLen, nullptr, 0);
        if (r != ADL_OK) {
            err = "ADL_Display_DDCBlockAccess_Get write failed: " + ResultText(r);
            return false;
        }
        return true;
    }

    // A DDC/CI read is its own separate I2C transaction, not a resend of the
    // request: per AMD's sample, the "write phase" of a read is a single
    // byte - the address with its read bit set (addr8 | 1, so 0x6E becomes
    // 0x6F) - which is what actually puts the bus into read mode; the real
    // request was already written by the I2cWrite() the shared layer issued
    // moments earlier. iOption is 0 throughout (the sample never sets
    // ADL_DDC_OPTION_COMBOWRITEREAD for either call).
    bool I2cRead(const Display& d, uint8_t addr8, uint8_t* buf, size_t len,
                 std::string& err) override {
        const char readTrigger = static_cast<char>(addr8 | 0x01);

        std::vector<char> recv(len, 0);
        int recvLen = static_cast<int>(len);
        int r = BlockAccess(d, 1, const_cast<char*>(&readTrigger), &recvLen,
                            recv.data(), 0);
        if (r != ADL_OK) {
            err = "ADL_Display_DDCBlockAccess_Get read failed: " + ResultText(r);
            return false;
        }
        if (recvLen <= 0) {
            err = "monitor returned no DDC data";
            return false;
        }

        size_t copied = static_cast<size_t>(recvLen);
        if (copied > len) copied = len;
        std::memcpy(buf, recv.data(), copied);
        if (copied < len) std::memset(buf + copied, 0, len - copied);
        return true;
    }

private:
    // Prepends the destination address byte ADL expects at the front of the
    // I2C write phase - see the comment on I2cWrite above.
    void BuildSendBuffer(uint8_t addr8, const uint8_t* data, size_t len,
                         std::vector<char>& send) {
        send.clear();
        send.reserve(len + 1);
        send.push_back(static_cast<char>(addr8));
        for (size_t i = 0; i < len; ++i) send.push_back(static_cast<char>(data[i]));
    }


    int BlockAccess(const Display& d, int sendLen, char* sendBuf, int* recvLen,
                    char* recvBuf, int option) {
        const int adapterIndex = UnpackAdapter(d.displayId);
        const int displayIndex = UnpackDisplay(d.displayId);
        const int commandIndex = 0; // only meaningful with RESTORECOMMAND
        if (useAdl2_) {
            return ddc2_(context_, adapterIndex, displayIndex, option,
                         commandIndex, sendLen, sendBuf, recvLen, recvBuf);
        }
        return ddc_(adapterIndex, displayIndex, option, commandIndex, sendLen,
                    sendBuf, recvLen, recvBuf);
    }

    bool ReadEdidBlock(int adapterIndex, int displayIndex,
                       std::vector<uint8_t>& out, std::string& err) {
        if (!edid2_ && !edid_) {
            err = "ADL_Display_EdidData_Get unavailable";
            return false;
        }
        ADLDisplayEDIDData data = {};
        data.iSize = sizeof(data);
        data.iFlag = 0;
        data.iBlockIndex = 0;
        int r = useAdl2_ && edid2_
                    ? edid2_(context_, adapterIndex, displayIndex, &data)
                    : edid_(adapterIndex, displayIndex, &data);
        if (r != ADL_OK) {
            err = "ADL_Display_EdidData_Get failed: " + ResultText(r);
            return false;
        }
        size_t n = data.iEDIDSize > 0 ? static_cast<size_t>(data.iEDIDSize)
                                      : ADL_MAX_EDIDDATA_SIZE;
        if (n > ADL_MAX_EDIDDATA_SIZE) n = ADL_MAX_EDIDDATA_SIZE;
        out.assign(data.cEDIDData, data.cEDIDData + n);
        return true;
    }

    std::string ResultText(int r) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "ADL error %d", r);
        return buf;
    }

    HMODULE dll_ = nullptr;
    ADL_CONTEXT_HANDLE context_ = nullptr;
    bool useAdl2_ = false;

    PFN_ADL2_Main_Control_Create create2_ = nullptr;
    PFN_ADL2_Main_Control_Destroy destroy2_ = nullptr;
    PFN_ADL2_Adapter_NumberOfAdapters_Get numAdapters2_ = nullptr;
    PFN_ADL2_Adapter_AdapterInfo_Get adapterInfo2_ = nullptr;
    PFN_ADL2_Display_DisplayInfo_Get displayInfo2_ = nullptr;
    PFN_ADL2_Display_EdidData_Get edid2_ = nullptr;
    PFN_ADL2_Display_DDCBlockAccess_Get ddc2_ = nullptr;

    PFN_ADL_Main_Control_Create create_ = nullptr;
    PFN_ADL_Main_Control_Destroy destroy_ = nullptr;
    PFN_ADL_Adapter_NumberOfAdapters_Get numAdapters_ = nullptr;
    PFN_ADL_Adapter_AdapterInfo_Get adapterInfo_ = nullptr;
    PFN_ADL_Display_DisplayInfo_Get displayInfo_ = nullptr;
    PFN_ADL_Display_EdidData_Get edid_ = nullptr;
    PFN_ADL_Display_DDCBlockAccess_Get ddc_ = nullptr;
};

}  // namespace

std::unique_ptr<Backend> MakeAdlBackend() {
    return std::unique_ptr<Backend>(new AdlBackend());
}

}  // namespace ddc
