// ddc_engine.h - Backend lifecycle and supportlist-gated DDC/CI & EDID engine.
//
// Shared by the CLI and the Win32 GUI so both surfaces enforce the exact same
// backend discovery, PNPID support-list gating, DDC/CI framing, retries, and
// bus timing delays.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "backend.h"
#include "ddcci.h"

namespace ddc {

struct SessionOptions {
    uint8_t i2cAddr = ddcci::kAddrDdcCi;
    unsigned delayMs = ddcci::kDelayAfterWriteMs;
    bool verbose = false;
    bool lenientChecksum = false;
};

struct DisplayEntry {
    Display display;
    Backend* backend = nullptr;
    bool supported = false;
};

struct InitReport {
    std::vector<std::string> backendLogs;
    bool fellBackToWinApi = false;
    int liveBackends = 0;
    std::string error;
};

struct VcpResult {
    bool ok = false;
    bool gatedUnsupported = false;
    bool vcpSupported = false;
    uint8_t code = 0;
    uint16_t current = 0;
    uint16_t maximum = 0;
    uint8_t type = 0;
    std::vector<std::string> wireLog;
    std::string warning;
    std::string error;
};

struct SetVcpResult {
    bool ok = false;
    bool gatedUnsupported = false;
    bool saved = false;
    std::vector<std::string> wireLog;
    std::string error;
};

struct RawResult {
    bool ok = false;
    bool gatedUnsupported = false;
    std::vector<uint8_t> sentPayload;
    std::vector<uint8_t> replyPayload;
    bool readAttempted = false;
    std::vector<std::string> wireLog;
    std::string warning;
    std::string error;
};

struct TextResult {
    bool ok = false;
    bool gatedUnsupported = false;
    std::string text;
    std::vector<std::string> wireLog;
    std::string warning;
    std::string error;
};

struct DumpEdidResult {
    bool ok = false;
    std::string path;
    size_t bytesWritten = 0;
    std::string error;
};

class Engine {
public:
    InitReport InitAndEnumerate(const std::string& backendFilter);
    const std::vector<DisplayEntry>& Displays() const;

    VcpResult GetVcp(size_t displayIdx, uint8_t code, const SessionOptions& opts);
    SetVcpResult SetVcp(size_t displayIdx, uint8_t code, uint16_t value, bool save,
                        const SessionOptions& opts);
    SetVcpResult SaveSettings(size_t displayIdx, const SessionOptions& opts);
    TextResult GetCapabilities(size_t displayIdx, const SessionOptions& opts);
    RawResult SendRaw(size_t displayIdx, const std::vector<uint8_t>& payload,
                      bool readReply, const SessionOptions& opts);

    TextResult DecodeEdid(size_t displayIdx) const;
    DumpEdidResult DumpEdid(size_t displayIdx,
                            const std::string& explicitPath = "") const;

    static std::string DefaultEdidFilename(size_t index, const Display& d);
    static std::vector<size_t> MatchByPnpId(const std::vector<DisplayEntry>& displays,
                                            const std::string& pnpIdFilter);

private:
    std::vector<std::unique_ptr<Backend>> backends_;
    std::vector<DisplayEntry> displays_;
};

}  // namespace ddc
