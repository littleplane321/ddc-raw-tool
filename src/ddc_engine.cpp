// ddc_engine.cpp - Implementation of ddc::Engine.

#ifdef _MSC_VER
#define _CRT_SECURE_NO_WARNINGS  // _wfopen is intentional for UTF-16 paths
#endif

#include "ddc_engine.h"

#include <windows.h>

#include <cctype>
#include <climits>
#include <cstdio>

#include "edid.h"
#include "supportlist.h"

namespace ddc {
namespace {

std::string FormatBackendPrefix(const char* name) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "Backend %-5s ", name);
    return buf;
}

std::string SanitizeForFilename(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_';
        out += safe ? c : '_';
    }
    return out;
}

bool Utf8ToWide(const std::string& path, std::wstring& out) {
    out.clear();
    if (path.empty() || path.size() > static_cast<size_t>(INT_MAX)) return false;

    const int len = static_cast<int>(path.size());
    int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(),
                                     len, nullptr, 0);
    UINT codePage = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (needed <= 0) {
        // Fall back to the local ANSI codepage for legacy non-UTF-8 CLI paths.
        codePage = CP_ACP;
        flags = 0;
        needed = MultiByteToWideChar(codePage, flags, path.data(), len, nullptr, 0);
        if (needed <= 0) return false;
    }

    out.resize(static_cast<size_t>(needed));
    return MultiByteToWideChar(codePage, flags, path.data(), len, &out[0],
                               needed) > 0;
}

void AppendWarning(std::string& dst, const std::string& warn) {
    if (warn.empty()) return;
    if (!dst.empty()) dst += '\n';
    dst += warn;
}

class Session {
public:
    Session(Backend* backend, const Display* display, const SessionOptions& opts,
            std::vector<std::string>& wireLog, std::string* warning)
        : backend_(backend),
          display_(display),
          opts_(opts),
          wireLog_(wireLog),
          warning_(warning) {}

    bool Send(const std::vector<uint8_t>& payload, std::string& err) {
        std::vector<uint8_t> frame;
        if (!ddcci::BuildFrame(payload, frame, err)) return false;

        if (opts_.verbose) {
            wireLog_.push_back("-> " + ddcci::ToHex(frame) + "  (payload " +
                               std::to_string(payload.size()) + " bytes)");
        }
        if (!backend_->I2cWrite(*display_, opts_.i2cAddr, frame.data(),
                                frame.size(), err))
            return false;
        Sleep(opts_.delayMs);
        return true;
    }

    bool Receive(size_t payloadHint, std::vector<uint8_t>& payload,
                 std::string& err) {
        size_t want = payloadHint + 3;
        if (want > 128) want = 128;
        std::vector<uint8_t> raw(want, 0);

        if (!backend_->I2cRead(*display_, opts_.i2cAddr, raw.data(), raw.size(),
                               err))
            return false;
        if (opts_.verbose) {
            wireLog_.push_back("<- " + ddcci::ToHex(raw));
        }

        std::string warn;
        if (!ddcci::ParseReply(raw, payload, !opts_.lenientChecksum, err, warn))
            return false;
        if (warning_) AppendWarning(*warning_, warn);
        Sleep(ddcci::kDelayBetweenCmdsMs);
        return true;
    }

private:
    Backend* backend_;
    const Display* display_;
    SessionOptions opts_;
    std::vector<std::string>& wireLog_;
    std::string* warning_;
};

template <typename ResultT>
bool CheckDdcAccess(const std::vector<DisplayEntry>& displays, size_t displayIdx,
                    ResultT& res) {
    if (displayIdx >= displays.size()) {
        res.error = "invalid display index";
        return false;
    }
    const DisplayEntry& entry = displays[displayIdx];
    if (!supportlist::Supports(entry.display.pnpId)) {
        res.gatedUnsupported = true;
        res.error = "PNPID " +
                    (entry.display.pnpId.empty() ? std::string("(unreadable)")
                                                 : entry.display.pnpId) +
                    " is not supported";
        return false;
    }
    if (!entry.backend) {
        res.error = "no backend available for display";
        return false;
    }
    return true;
}

}  // namespace

InitReport Engine::InitAndEnumerate(const std::string& backendFilter) {
    displays_.clear();
    backends_.clear();

    InitReport report;

    const bool isAutoBackend =
        backendFilter.empty() || backendFilter == "auto";
    const bool wantNv = isAutoBackend || backendFilter == "nvapi";
    const bool wantIntel = isAutoBackend || backendFilter == "igcl";
    const bool wantAmd = isAutoBackend || backendFilter == "adl" ||
                         backendFilter == "amd";
    const bool wantWinApi =
        backendFilter == "winapi" || backendFilter == "windows";
    if (!wantNv && !wantIntel && !wantAmd && !wantWinApi) {
        report.error = "--backend must be nvapi, igcl, adl, winapi or auto";
        return report;
    }

    if (wantNv) backends_.push_back(MakeNvapiBackend());
    if (wantIntel) backends_.push_back(MakeIgclBackend());
    if (wantAmd) backends_.push_back(MakeAdlBackend());
    if (wantWinApi) backends_.push_back(MakeWindowsBackend());

    auto tryBackend = [&](Backend* b) {
        std::string initErr;
        if (!b->Init(initErr)) {
            report.backendLogs.push_back(FormatBackendPrefix(b->Name()) +
                                         "unavailable: " + initErr);
            return;
        }
        ++report.liveBackends;

        std::vector<Display> found;
        std::string enumErr;
        if (!b->Enumerate(found, enumErr)) {
            report.backendLogs.push_back(FormatBackendPrefix(b->Name()) +
                                         "enumerate failed: " + enumErr);
            return;
        }
        report.backendLogs.push_back(FormatBackendPrefix(b->Name()) + "ready, " +
                                     std::to_string(found.size()) +
                                     " display(s)");
        for (auto& d : found) {
            DisplayEntry entry;
            entry.supported = supportlist::Supports(d.pnpId);
            entry.backend = b;
            entry.display = std::move(d);
            displays_.push_back(std::move(entry));
        }
    };

    for (auto& b : backends_) tryBackend(b.get());

    if (isAutoBackend && report.liveBackends == 0) {
        report.fellBackToWinApi = true;
        report.backendLogs.push_back(
            "no vendor GPU backend (NVAPI/IGCL/ADL) is available on this "
            "machine; falling back to the Windows Monitor Configuration API "
            "(getvcp/setvcp/caps/save only - no raw payloads, no EDID "
            "identity)");
        backends_.push_back(MakeWindowsBackend());
        tryBackend(backends_.back().get());
    }

    if (report.liveBackends == 0) {
        report.error =
            "none of NVAPI, IGCL, ADL or the Windows fallback is available on "
            "this machine";
    } else if (displays_.empty()) {
        report.error = "no connected displays found";
    }
    return report;
}

const std::vector<DisplayEntry>& Engine::Displays() const { return displays_; }

VcpResult Engine::GetVcp(size_t displayIdx, uint8_t code,
                         const SessionOptions& opts) {
    VcpResult res;
    res.code = code;
    if (!CheckDdcAccess(displays_, displayIdx, res)) return res;

    const DisplayEntry& entry = displays_[displayIdx];
    Session s(entry.backend, &entry.display, opts, res.wireLog, &res.warning);

    std::string err;
    if (!s.Send(ddcci::MakeVcpRequest(code), err)) {
        res.error = "FAILED to send: " + err;
        return res;
    }
    std::vector<uint8_t> payload;
    if (!s.Receive(8, payload, err)) {
        res.error = "FAILED to read reply: " + err;
        return res;
    }
    ddcci::VcpReply r;
    if (!ddcci::ParseVcpReply(payload, code, r, err)) {
        res.error = "bad reply: " + err;
        return res;
    }

    res.ok = true;
    res.vcpSupported = r.supported;
    res.current = r.current;
    res.maximum = r.maximum;
    res.type = r.type;
    return res;
}

SetVcpResult Engine::SetVcp(size_t displayIdx, uint8_t code, uint16_t value,
                            bool save, const SessionOptions& opts) {
    SetVcpResult res;
    if (!CheckDdcAccess(displays_, displayIdx, res)) return res;

    const DisplayEntry& entry = displays_[displayIdx];
    Session s(entry.backend, &entry.display, opts, res.wireLog, nullptr);

    std::string err;
    if (!s.Send(ddcci::MakeVcpSet(code, value), err)) {
        res.error = err;
        return res;
    }

    if (save) {
        Sleep(ddcci::kDelayBetweenCmdsMs);
        if (!s.Send(ddcci::MakeSaveSettings(), err)) {
            res.error = "save settings FAILED: " + err;
            return res;
        }
        res.saved = true;
    }

    res.ok = true;
    return res;
}

SetVcpResult Engine::SaveSettings(size_t displayIdx,
                                  const SessionOptions& opts) {
    SetVcpResult res;
    if (!CheckDdcAccess(displays_, displayIdx, res)) return res;

    const DisplayEntry& entry = displays_[displayIdx];
    Session s(entry.backend, &entry.display, opts, res.wireLog, nullptr);

    std::string err;
    if (!s.Send(ddcci::MakeSaveSettings(), err)) {
        res.error = err;
        return res;
    }

    res.ok = true;
    res.saved = true;
    return res;
}

TextResult Engine::GetCapabilities(size_t displayIdx,
                                   const SessionOptions& opts) {
    TextResult res;
    if (!CheckDdcAccess(displays_, displayIdx, res)) return res;

    const DisplayEntry& entry = displays_[displayIdx];
    Session s(entry.backend, &entry.display, opts, res.wireLog, &res.warning);

    std::string caps;
    uint16_t offset = 0;

    for (int chunk = 0; chunk < 64; ++chunk) {
        // Retry corrupted chunks on noisy DDC/CI bus links before failing.
        constexpr int kMaxAttempts = 4;
        std::string text;
        uint16_t gotOffset = 0;
        bool ok = false;
        std::string lastErr;

        for (int attempt = 1; attempt <= kMaxAttempts; ++attempt) {
            std::string err;
            if (!s.Send(ddcci::MakeCapabilitiesRequest(offset), err)) {
                lastErr = "send failed: " + err;
                continue;
            }
            std::vector<uint8_t> payload;
            if (!s.Receive(ddcci::kMaxPayload, payload, err)) {
                lastErr = "read failed: " + err;
                continue;
            }
            if (!ddcci::ParseCapabilitiesReply(payload, gotOffset, text, err)) {
                lastErr = "bad reply: " + err;
                continue;
            }
            if (!text.empty() && gotOffset != offset) {
                lastErr = "monitor answered offset " +
                          std::to_string(gotOffset) + ", expected " +
                          std::to_string(offset);
                continue;
            }
            ok = true;
            break;
        }

        if (!ok) {
            res.error = "FAILED after " + std::to_string(kMaxAttempts) +
                        " attempts: " + lastErr;
            return res;
        }
        if (text.empty()) break;

        caps += text;
        offset = static_cast<uint16_t>(offset + text.size());
    }

    res.ok = true;
    res.text = std::move(caps);
    return res;
}

RawResult Engine::SendRaw(size_t displayIdx,
                          const std::vector<uint8_t>& payload, bool readReply,
                          const SessionOptions& opts) {
    RawResult res;
    if (!CheckDdcAccess(displays_, displayIdx, res)) return res;

    const DisplayEntry& entry = displays_[displayIdx];
    Session s(entry.backend, &entry.display, opts, res.wireLog, &res.warning);

    std::string err;
    if (!s.Send(payload, err)) {
        res.error = err;
        return res;
    }
    res.sentPayload = payload;

    if (readReply) {
        res.readAttempted = true;
        std::vector<uint8_t> reply;
        if (!s.Receive(ddcci::kMaxPayload, reply, err)) {
            res.error = err;
            return res;
        }
        res.replyPayload = std::move(reply);
    }

    res.ok = true;
    return res;
}

TextResult Engine::DecodeEdid(size_t displayIdx) const {
    TextResult res;
    if (displayIdx >= displays_.size()) {
        res.error = "invalid display index";
        return res;
    }

    const Display& d = displays_[displayIdx].display;
    if (d.edidRaw.empty()) {
        std::string reason = "no raw EDID data available for this display";
        if (!d.edidError.empty()) reason += " (" + d.edidError + ")";
        res.error = "FAILED: " + reason;
        return res;
    }

    edid::Details details;
    std::string decodeErr;
    if (!edid::DecodeDetails(d.edidRaw, details, decodeErr)) {
        res.error = "FAILED to decode: " + decodeErr;
        return res;
    }

    res.ok = true;
    res.text = edid::FormatDetails(details);
    return res;
}

DumpEdidResult Engine::DumpEdid(size_t displayIdx,
                                const std::string& explicitPath) const {
    DumpEdidResult res;
    if (displayIdx >= displays_.size()) {
        res.error = "invalid display index";
        return res;
    }

    const Display& d = displays_[displayIdx].display;
    res.path = explicitPath.empty() ? DefaultEdidFilename(displayIdx, d)
                                    : explicitPath;

    if (d.edidRaw.empty()) {
        std::string reason = "no raw EDID data available for this display";
        if (!d.edidError.empty()) reason += " (" + d.edidError + ")";
        res.error = reason;
        return res;
    }

    std::wstring wpath;
    if (!Utf8ToWide(res.path, wpath)) {
        res.error = "invalid output path '" + res.path + "'";
        return res;
    }

    FILE* f = _wfopen(wpath.c_str(), L"wb");
    if (!f) {
        res.error = "could not open '" + res.path + "' for writing";
        return res;
    }
    size_t written = std::fwrite(d.edidRaw.data(), 1, d.edidRaw.size(), f);
    int closeRc = std::fclose(f);
    if (written != d.edidRaw.size() || closeRc != 0) {
        res.error = "short write to '" + res.path + "'";
        return res;
    }

    res.ok = true;
    res.bytesWritten = written;
    return res;
}

std::string Engine::DefaultEdidFilename(size_t index, const Display& d) {
    std::string id = d.pnpId.empty() ? ("display" + std::to_string(index))
                                     : SanitizeForFilename(d.pnpId);
    return "edid_" + SanitizeForFilename(d.backendName) + "_" + id + ".bin";
}

std::vector<size_t> Engine::MatchByPnpId(
    const std::vector<DisplayEntry>& displays, const std::string& pnpIdFilter) {
    std::string want = pnpIdFilter;
    for (char& c : want) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }

    std::vector<size_t> matched;
    for (size_t i = 0; i < displays.size(); ++i) {
        if (!want.empty() && displays[i].display.pnpId != want) continue;
        matched.push_back(i);
    }
    return matched;
}

}  // namespace ddc
