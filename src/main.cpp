// main.cpp - ddc_tool: raw DDC/CI over DP/HDMI on Windows, through the GPU
// vendor's own I2C interface (NVIDIA NVAPI, Intel IGCL or AMD ADL).
//
// All three backends are loaded at run time, so a single .exe covers an
// NVIDIA, Intel or AMD machine, or any mix of them. Every DDC/CI transfer
// (I2C 0x6E) is gated by a PNPID support list, and command payloads are
// capped at 120 bytes. Reading EDID (I2C 0xA0) is not gated by that list -
// see supportlist.h - and neither are `dumpedid` (saves it) or `edid`
// (decodes and prints it), the two commands built on that same EDID read.

#ifdef _MSC_VER
#define _CRT_SECURE_NO_WARNINGS  // this file's std::fopen is fine as written
#endif

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "backend.h"
#include "ddcci.h"
#include "edid.h"
#include "supportlist.h"

namespace {

struct Options {
    std::string command;
    std::vector<std::string> args;
    std::string pnpIdFilter;   // --pnpid
    std::string backendFilter; // --backend nvapi|igcl|auto
    uint8_t i2cAddr = ddcci::kAddrDdcCi;
    bool readReply = false;   // --read, for the raw command
    unsigned delayMs = ddcci::kDelayAfterWriteMs;
    bool verbose = false;
    bool lenientChecksum = false;
    bool saveSettings = false; // --save after setvcp
};

void PrintUsage() {
    std::printf(
        "ddc_tool - raw DDC/CI over DP/HDMI via NVIDIA NVAPI, Intel IGCL or\n"
        "           AMD ADL\n"
        "\n"
        "USAGE\n"
        "  ddc_tool <command> [options]\n"
        "\n"
        "COMMANDS\n"
        "  list                       List displays, their PNPID and support\n"
        "                             status. Reads EDID only, sends no DDC/CI.\n"
        "  getvcp <code>              Read one VCP feature, e.g. getvcp 10\n"
        "  setvcp <code> <value>      Write one VCP feature, e.g. setvcp 10 100\n"
        "  caps                       Fetch the capabilities string\n"
        "  raw <hex bytes...>         Send an arbitrary DDC/CI payload,\n"
        "                             e.g. raw 03 10 00 64 (or \"03 10 00 64\"\n"
        "                             as one quoted argument), --read to also\n"
        "                             fetch and print the reply\n"
        "  dumpedid [path]            Save the raw EDID block(s) already read\n"
        "                             during enumeration to .bin file(s).\n"
        "                             Reads only (I2C 0xA0) - never gated by\n"
        "                             the support list, since that list is\n"
        "                             itself decided from this same EDID (see\n"
        "                             supportlist.h). No path: one auto-named\n"
        "                             file per matched display. A path: only\n"
        "                             valid when exactly one display matches\n"
        "                             (narrow with --pnpid otherwise).\n"
        "  edid                       Decode and print the EDID already read\n"
        "                             during enumeration in human-readable\n"
        "                             form: vendor/product/serial, dates,\n"
        "                             display parameters, chromaticity,\n"
        "                             established/standard/detailed timings,\n"
        "                             descriptor text and range limits.\n"
        "                             Reads only, same as dumpedid - never\n"
        "                             gated by the support list.\n"
        "\n"
        "OPTIONS\n"
        "  --pnpid <ID>       Act only on this PNPID (default: every matching\n"
        "                     display). For every command except dumpedid and\n"
        "                     edid, can only narrow which *supported* display\n"
        "                     acts, never make an unsupported one act; those\n"
        "                     two have no such restriction to narrow within.\n"
        "  --backend <name>   nvapi | igcl | adl | winapi | auto  (default auto)\n"
        "                     winapi is the Windows Monitor Configuration API\n"
        "                     fallback: auto only reaches it when none of\n"
        "                     nvapi/igcl/adl are available, and it only\n"
        "                     supports getvcp/setvcp/caps/--save (no raw\n"
        "                     payloads, no EDID-based identity).\n"
        "  --read             For raw: read the reply after writing. The\n"
        "                     reply length is always auto-detected from its\n"
        "                     own length byte - takes no value.\n"
        "  --i2c-addr <hex>   DDC/CI slave address, shifted (default 6E)\n"
        "  --delay <ms>       Delay between write and read (default %u)\n"
        "  --lenient          Warn about a bad reply checksum instead of failing\n"
        "  --save             Issue Save Current Settings after setvcp\n"
        "  -v, --verbose      Print every frame on the wire\n"
        "\n"
        "NOTES\n"
        "  A DDC/CI payload is capped at %zu bytes, inside the protocol's\n"
        "  7-bit length field and every vendor's transfer buffer.\n"
        "  Intel IGCL requires an elevated process for I2C writes.\n"

        "\n"
        "EXIT CODES\n"
        "  0 success   1 usage/setup error   2 command failed\n"
        "  3 no display matched the support list/filter\n",
        ddcci::kDelayAfterWriteMs, ddcci::kMaxPayload);
}

bool ParseUInt(const std::string& s, unsigned& out) {
    char* end = nullptr;
    int base = (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) ? 16 : 10;
    unsigned long v = std::strtoul(s.c_str(), &end, base);
    if (end == s.c_str() || *end != '\0') return false;
    out = static_cast<unsigned>(v);
    return true;
}

bool ParseHexByte(const std::string& s, uint8_t& out) {
    std::vector<uint8_t> bytes;
    std::string err;
    if (!ddcci::ParseHexBytes({s}, bytes, err) || bytes.size() != 1) return false;
    out = bytes[0];
    return true;
}

bool ParseArgs(int argc, char** argv, Options& o) {
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&](std::string& dst) -> bool {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: %s needs a value\n", a.c_str());
                return false;
            }
            dst = argv[++i];
            return true;
        };

        if (a == "-h" || a == "--help") {
            PrintUsage();
            std::exit(0);
        } else if (a == "-v" || a == "--verbose") {
            o.verbose = true;
        } else if (a == "--lenient") {
            o.lenientChecksum = true;
        } else if (a == "--save") {
            o.saveSettings = true;
        } else if (a == "--pnpid") {
            if (!next(o.pnpIdFilter)) return false;
        } else if (a == "--backend") {
            if (!next(o.backendFilter)) return false;
        } else if (a == "--read") {
            // Takes no value: the reply length is always auto-detected from
            // the frame's own length byte - see CmdRaw.
            o.readReply = true;
        } else if (a == "--delay") {
            std::string v;
            if (!next(v) || !ParseUInt(v, o.delayMs)) {
                std::fprintf(stderr, "error: --delay needs a number\n");
                return false;
            }
        } else if (a == "--i2c-addr") {
            std::string v;
            if (!next(v) || !ParseHexByte(v, o.i2cAddr)) {
                std::fprintf(stderr, "error: --i2c-addr needs one hex byte\n");
                return false;
            }
        } else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "error: unknown option %s\n", a.c_str());
            return false;
        } else if (o.command.empty()) {
            o.command = a;
        } else {
            o.args.push_back(a);
        }
    }
    return true;
}

// ---- DDC/CI transactions on top of a backend ----

class Session {
public:
    Session(ddc::Backend* backend, const ddc::Display* display, const Options& opts)
        : backend_(backend), display_(display), opts_(opts) {}

    bool Send(const std::vector<uint8_t>& payload, std::string& err) {
        std::vector<uint8_t> frame;
        if (!ddcci::BuildFrame(payload, frame, err)) return false;

        if (opts_.verbose) {
            std::printf("    -> %s  (payload %zu bytes)\n",
                        ddcci::ToHex(frame).c_str(), payload.size());
        }
        if (!backend_->I2cWrite(*display_, opts_.i2cAddr, frame.data(),
                                frame.size(), err))
            return false;
        Sleep(opts_.delayMs);
        return true;
    }

    // Reads a reply frame and returns its payload.
    bool Receive(size_t payloadHint, std::vector<uint8_t>& payload,
                 std::string& err) {
        size_t want = payloadHint + 3;
        if (want > 128) want = 128;
        std::vector<uint8_t> raw(want, 0);

        if (!backend_->I2cRead(*display_, opts_.i2cAddr, raw.data(), raw.size(),
                               err))
            return false;
        if (opts_.verbose)
            std::printf("    <- %s\n", ddcci::ToHex(raw).c_str());

        std::string warn;
        if (!ddcci::ParseReply(raw, payload, !opts_.lenientChecksum, err, warn))
            return false;
        if (!warn.empty())
            std::printf("    warning: %s\n", warn.c_str());
        Sleep(ddcci::kDelayBetweenCmdsMs);
        return true;
    }

private:
    ddc::Backend* backend_;
    const ddc::Display* display_;
    Options opts_;
};

int CmdGetVcp(Session& s, uint8_t code) {
    std::string err;
    if (!s.Send(ddcci::MakeVcpRequest(code), err)) {
        std::printf("    FAILED to send: %s\n", err.c_str());
        return 2;
    }
    std::vector<uint8_t> payload;
    if (!s.Receive(8, payload, err)) {
        std::printf("    FAILED to read reply: %s\n", err.c_str());
        return 2;
    }
    ddcci::VcpReply r;
    if (!ddcci::ParseVcpReply(payload, code, r, err)) {
        std::printf("    bad reply: %s\n", err.c_str());
        return 2;
    }
    if (!r.supported) {
        std::printf("    VCP 0x%02X: not supported by this monitor\n", code);
        return 2;
    }
    std::printf("    VCP 0x%02X = %u (max %u, type %s)\n", code, r.current,
                r.maximum, r.type ? "momentary" : "set-parameter");
    return 0;
}

int CmdSetVcp(Session& s, uint8_t code, uint16_t value, bool save) {
    std::string err;
    if (!s.Send(ddcci::MakeVcpSet(code, value), err)) {
        std::printf("    FAILED: %s\n", err.c_str());
        return 2;
    }
    std::printf("    VCP 0x%02X <- %u  OK\n", code, value);

    if (save) {
        Sleep(ddcci::kDelayBetweenCmdsMs);
        if (!s.Send(ddcci::MakeSaveSettings(), err)) {
            std::printf("    save settings FAILED: %s\n", err.c_str());
            return 2;
        }
        std::printf("    save settings OK\n");
    }
    return 0;
}

int CmdCaps(Session& s) {
    std::string caps;
    uint16_t offset = 0;

    for (int chunk = 0; chunk < 64; ++chunk) {
        // DDC/CI over I2C has no hardware framing to mark where a reply
        // ends, so a chunk occasionally comes back corrupted by bus noise -
        // most visibly on long capabilities strings, where enough chunks are
        // fetched that a rare glitch becomes likely. Retrying the same
        // request a few times before giving up is the standard mitigation;
        // giving up immediately would make a flaky bus link fail the whole
        // command on read noise a plain resend recovers from.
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
                lastErr = "monitor answered offset " + std::to_string(gotOffset) +
                          ", expected " + std::to_string(offset);
                continue;
            }
            ok = true;
            break;
        }

        if (!ok) {
            std::printf("    FAILED after %d attempts: %s\n", kMaxAttempts,
                        lastErr.c_str());
            return 2;
        }
        if (text.empty()) break;  // end of string

        caps += text;
        offset = static_cast<uint16_t>(offset + text.size());
    }

    std::printf("    capabilities (%zu bytes):\n    %s\n", caps.size(),
                caps.c_str());
    return 0;
}

int CmdRaw(Session& s, const std::vector<uint8_t>& payload, bool readReply) {
    std::string err;
    if (!s.Send(payload, err)) {
        std::printf("    FAILED: %s\n", err.c_str());
        return 2;
    }
    std::printf("    sent %zu-byte payload: %s\n", payload.size(),
                ddcci::ToHex(payload).c_str());

    if (readReply) {
        // Receive()'s hint only sizes the read window; the reply's own
        // length byte (parsed by ddcci::ParseReply) is what actually
        // determines reply.size() below, so a kMaxPayload-sized window
        // always covers the real reply - no valid DDC/CI reply can exceed
        // it - which is what makes this "auto-detect" rather than a guess.
        std::vector<uint8_t> reply;
        if (!s.Receive(ddcci::kMaxPayload, reply, err)) {
            std::printf("    reply FAILED: %s\n", err.c_str());
            return 2;
        }
        std::printf("    reply payload (%zu bytes): %s\n", reply.size(),
                    ddcci::ToHex(reply).c_str());
    }
    return 0;
}

// ---- dumpedid: save a raw EDID block, never gated by the support list ----

// Keeps only characters that are always safe in a Windows filename,
// replacing everything else with '_'. PNPIDs are already plain alphanumeric
// (see edid::DecodePnpId), so this only ever matters as a defensive
// fallback for a backend name or an unusual PNPID.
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

std::string DefaultEdidFilename(size_t index, const ddc::Display& d) {
    std::string id = d.pnpId.empty() ? ("display" + std::to_string(index))
                                     : SanitizeForFilename(d.pnpId);
    return "edid_" + SanitizeForFilename(d.backendName) + "_" + id + ".bin";
}

// Shared by `dumpedid` and `edid`: both act on every display matching
// --pnpid and neither one checks the support list (see supportlist.h) -
// unlike the main per-display loop further down, which every other command
// runs through.
std::vector<size_t> MatchByPnpId(const std::vector<ddc::Display>& displays,
                                 const std::string& pnpIdFilter) {
    std::vector<size_t> matched;
    for (size_t i = 0; i < displays.size(); ++i) {
        if (!pnpIdFilter.empty()) {
            std::string want = pnpIdFilter;
            for (char& c : want) c = static_cast<char>(std::toupper(c));
            if (displays[i].pnpId != want) continue;
        }
        matched.push_back(i);
    }
    return matched;
}

bool WriteBinFile(const std::string& path, const std::vector<uint8_t>& data,
                  std::string& err) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) {
        err = "could not open '" + path + "' for writing";
        return false;
    }
    size_t written = data.empty() ? 0 : std::fwrite(data.data(), 1, data.size(), f);
    std::fclose(f);
    if (written != data.size()) {
        err = "short write to '" + path + "'";
        return false;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    Options opts;
    if (!ParseArgs(argc, argv, opts)) return 1;
    if (opts.command.empty()) {
        PrintUsage();
        return 1;
    }

    // The support list is compiled in; nothing at run time can change it,
    // and its contents are deliberately never printed.

    // ---- backends ----
    std::vector<std::unique_ptr<ddc::Backend>> backends;
    const bool isAutoBackend =
        opts.backendFilter.empty() || opts.backendFilter == "auto";
    const bool wantNv = isAutoBackend || opts.backendFilter == "nvapi";
    const bool wantIntel = isAutoBackend || opts.backendFilter == "igcl";
    const bool wantAmd = isAutoBackend || opts.backendFilter == "adl" ||
                         opts.backendFilter == "amd";
    const bool wantWinApi =
        opts.backendFilter == "winapi" || opts.backendFilter == "windows";
    if (!wantNv && !wantIntel && !wantAmd && !wantWinApi) {
        std::fprintf(stderr,
                     "error: --backend must be nvapi, igcl, adl, winapi or "
                     "auto\n");
        return 1;
    }
    if (wantNv) backends.push_back(ddc::MakeNvapiBackend());
    if (wantIntel) backends.push_back(ddc::MakeIgclBackend());
    if (wantAmd) backends.push_back(ddc::MakeAdlBackend());
    if (wantWinApi) backends.push_back(ddc::MakeWindowsBackend());

    std::vector<ddc::Display> displays;
    std::vector<ddc::Backend*> displayBackend;  // parallel to `displays`
    int liveBackends = 0;

    // Tries one backend's Init()+Enumerate(), folding any displays it finds
    // into `displays`/`displayBackend`. Pulled out of the loop below so the
    // auto-mode Windows fallback further down can reuse the exact same
    // Init/Enumerate/report sequence instead of duplicating it.
    auto tryBackend = [&](ddc::Backend* b) {
        std::string initErr;
        if (!b->Init(initErr)) {
            std::printf("Backend %-5s unavailable: %s\n", b->Name(),
                        initErr.c_str());
            return;
        }
        ++liveBackends;

        std::vector<ddc::Display> found;
        std::string enumErr;
        if (!b->Enumerate(found, enumErr)) {
            std::printf("Backend %-5s enumerate failed: %s\n", b->Name(),
                        enumErr.c_str());
            return;
        }
        std::printf("Backend %-5s ready, %zu display(s)\n", b->Name(),
                    found.size());
        for (auto& d : found) {
            displays.push_back(d);
            displayBackend.push_back(b);
        }
    };

    for (auto& b : backends) tryBackend(b.get());

    // Last resort: none of NVAPI/IGCL/ADL could be reached on this machine
    // at all, and the user did not restrict --backend to one specific
    // vendor (which would make a silent switch to a different backend a
    // surprise instead of the fallback it's meant to be). Drop to Windows'
    // own, far more limited, Monitor Configuration API - see
    // backend_windows.cpp for exactly what it can and cannot do.
    if (isAutoBackend && liveBackends == 0) {
        std::printf(
            "no vendor GPU backend (NVAPI/IGCL/ADL) is available on this "
            "machine; falling back to the Windows Monitor Configuration API "
            "(getvcp/setvcp/caps/save only - no raw payloads, no EDID "
            "identity)\n");
        backends.push_back(ddc::MakeWindowsBackend());
        tryBackend(backends.back().get());
    }

    if (liveBackends == 0) {
        std::fprintf(stderr,
                     "error: none of NVAPI, IGCL, ADL or the Windows "
                     "fallback is available on this machine\n");
        return 1;
    }
    if (displays.empty()) {
        std::fprintf(stderr, "error: no connected displays found\n");
        return 1;
    }

    // ---- list is read-only and prints everything ----
    std::printf("\n");
    if (opts.command == "list") {
        for (size_t i = 0; i < displays.size(); ++i) {
            const ddc::Display& d = displays[i];
            std::printf("[%zu] %-5s %-5s %-8s %-24s %s\n", i,
                        d.backendName.c_str(), d.connector.c_str(),
                        d.pnpId.empty() ? "?" : d.pnpId.c_str(),
                        d.model.empty() ? "(no model in EDID)" : d.model.c_str(),
                        ddc::supportlist::Supports(d.pnpId) ? "SUPPORTED" : "unsupported");
            if (!d.edidOk && !d.edidError.empty())
                std::printf("      EDID unreadable: %s\n", d.edidError.c_str());
            if (opts.verbose)
                std::printf("      adapter=%s displayId=0x%08X\n",
                            d.adapter.c_str(), d.displayId);
        }
        return 0;
    }

    // ---- dumpedid is also read-only, and never gated by the support list:
    // the PNPID that list itself matches against comes from this same EDID,
    // so gating the dump on it would be circular (see supportlist.h). ----
    if (opts.command == "dumpedid") {
        if (opts.args.size() > 1) {
            std::fprintf(stderr, "usage: dumpedid [output-path]\n");
            return 1;
        }

        std::vector<size_t> matched = MatchByPnpId(displays, opts.pnpIdFilter);

        if (matched.empty()) {
            std::fprintf(stderr, "no display matched the filter; nothing was read\n");
            return 3;
        }
        if (opts.args.size() == 1 && matched.size() > 1) {
            std::fprintf(stderr,
                         "error: an explicit output path only works for one "
                         "display at a time - narrow with --pnpid, or drop "
                         "the path to get one auto-named file per display\n");
            return 1;
        }

        int acted = 0, failed = 0;
        for (size_t i : matched) {
            const ddc::Display& d = displays[i];
            std::string path =
                opts.args.size() == 1 ? opts.args[0] : DefaultEdidFilename(i, d);

            std::printf("[%zu] %s\n", i, d.Label().c_str());
            ++acted;

            if (d.edidRaw.empty()) {
                std::string reason = "no raw EDID data available for this display";
                if (!d.edidError.empty()) reason += " (" + d.edidError + ")";
                std::printf("    FAILED: %s\n", reason.c_str());
                ++failed;
                continue;
            }
            std::string writeErr;
            if (!WriteBinFile(path, d.edidRaw, writeErr)) {
                std::printf("    FAILED: %s\n", writeErr.c_str());
                ++failed;
                continue;
            }
            std::printf("    wrote %zu bytes to %s\n", d.edidRaw.size(), path.c_str());
        }

        std::printf("\n%d display(s) acted on, %d failed.\n", acted, failed);
        return failed == 0 ? 0 : 2;
    }

    // ---- edid: decode and print, read-only and also never gated by the
    // support list, for the same reason dumpedid isn't (see supportlist.h
    // and the comment on the dumpedid branch above). ----
    if (opts.command == "edid") {
        if (!opts.args.empty()) {
            std::fprintf(stderr, "usage: edid\n");
            return 1;
        }

        std::vector<size_t> matched = MatchByPnpId(displays, opts.pnpIdFilter);
        if (matched.empty()) {
            std::fprintf(stderr, "no display matched the filter; nothing was read\n");
            return 3;
        }

        int acted = 0, failed = 0;
        for (size_t i : matched) {
            const ddc::Display& d = displays[i];
            std::printf("[%zu] %s\n", i, d.Label().c_str());
            ++acted;

            if (d.edidRaw.empty()) {
                std::string reason = "no raw EDID data available for this display";
                if (!d.edidError.empty()) reason += " (" + d.edidError + ")";
                std::printf("    FAILED: %s\n\n", reason.c_str());
                ++failed;
                continue;
            }

            edid::Details details;
            std::string decodeErr;
            if (!edid::DecodeDetails(d.edidRaw, details, decodeErr)) {
                std::printf("    FAILED to decode: %s\n\n", decodeErr.c_str());
                ++failed;
                continue;
            }

            // Indent the whole report so it visually nests under "[i] label".
            std::string report = edid::FormatDetails(details);
            std::string indented = "    ";
            for (char c : report) {
                indented += c;
                if (c == '\n') indented += "    ";
            }
            std::printf("%s\n\n", indented.c_str());
        }

        std::printf("%d display(s) acted on, %d failed.\n", acted, failed);
        return failed == 0 ? 0 : 2;
    }

    // ---- parse command arguments up front ----
    uint8_t vcpCode = 0;
    uint16_t vcpValue = 0;
    std::vector<uint8_t> rawPayload;

    if (opts.command == "getvcp") {
        if (opts.args.size() != 1 || !ParseHexByte(opts.args[0], vcpCode)) {
            std::fprintf(stderr, "usage: getvcp <hex code>\n");
            return 1;
        }
    } else if (opts.command == "setvcp") {
        unsigned v = 0;
        if (opts.args.size() != 2 || !ParseHexByte(opts.args[0], vcpCode) ||
            !ParseUInt(opts.args[1], v) || v > 0xFFFF) {
            std::fprintf(stderr, "usage: setvcp <hex code> <value 0-65535>\n");
            return 1;
        }
        vcpValue = static_cast<uint16_t>(v);
    } else if (opts.command == "raw") {
        if (opts.args.empty()) {
            std::fprintf(stderr, "usage: raw <hex bytes...>\n");
            return 1;
        }
        std::string parseErr;
        if (!ddcci::ParseHexBytes(opts.args, rawPayload, parseErr)) {
            std::fprintf(stderr, "error: %s\n", parseErr.c_str());
            return 1;
        }
        if (rawPayload.size() > ddcci::kMaxPayload) {
            std::fprintf(stderr,
                         "error: payload is %zu bytes, over the %zu-byte limit\n",
                         rawPayload.size(), ddcci::kMaxPayload);
            return 1;
        }
    } else if (opts.command != "caps") {
        std::fprintf(stderr, "error: unknown command '%s'\n",
                     opts.command.c_str());
        return 1;
    }

    // ---- run against every display that passes filter + the support list ----
    int acted = 0;
    int failed = 0;

    for (size_t i = 0; i < displays.size(); ++i) {
        const ddc::Display& d = displays[i];

        if (!opts.pnpIdFilter.empty()) {
            std::string want = opts.pnpIdFilter;
            for (char& c : want) c = static_cast<char>(std::toupper(c));
            if (d.pnpId != want) continue;
        }

        if (!ddc::supportlist::Supports(d.pnpId)) {
            std::printf("[%zu] %s -> SKIPPED, PNPID %s is not supported\n", i,
                        d.Label().c_str(),
                        d.pnpId.empty() ? "(unreadable)" : d.pnpId.c_str());
            continue;
        }

        ddc::Backend* backend = displayBackend[i];
        if (backend->WriteNeedsAdmin() && opts.command != "getvcp" &&
            opts.command != "caps") {
            std::printf("[%zu] %s: note - this backend needs Administrator for "
                        "writes\n",
                        i, d.Label().c_str());
        }

        std::printf("[%zu] %s\n", i, d.Label().c_str());
        ++acted;

        Session session(backend, &d, opts);
        int rc = 0;
        if (opts.command == "getvcp") {
            rc = CmdGetVcp(session, vcpCode);
        } else if (opts.command == "setvcp") {
            rc = CmdSetVcp(session, vcpCode, vcpValue, opts.saveSettings);
        } else if (opts.command == "caps") {
            rc = CmdCaps(session);
        } else if (opts.command == "raw") {
            rc = CmdRaw(session, rawPayload, opts.readReply);
        }
        if (rc != 0) ++failed;
    }

    std::printf("\n%d display(s) acted on, %d failed.\n", acted, failed);
    if (acted == 0) {
        std::fprintf(stderr,
                     "no supported display matched the filter; nothing was "
                     "sent\n");
        return 3;
    }
    return failed == 0 ? 0 : 2;
}
