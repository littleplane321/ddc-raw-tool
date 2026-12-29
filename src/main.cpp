// main.cpp - ddc_tool: raw DDC/CI over DP/HDMI on Windows, through the GPU
// vendor's own I2C interface (NVIDIA NVAPI, Intel IGCL or AMD ADL).
//
// All three backends are loaded at run time, so a single .exe covers an
// NVIDIA, Intel or AMD machine, or any mix of them. Every DDC/CI transfer
// (I2C 0x6E) is gated by a PNPID support list, and command payloads are
// capped at 120 bytes. Reading EDID (I2C 0xA0) is not gated by that list -
// see supportlist.h - and neither are `dumpedid` (saves it) or `edid`
// (decodes and prints it), the two commands built on that same EDID read.

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "ddc_engine.h"
#include "gui.h"

namespace {

struct Options {
    std::string command;
    std::vector<std::string> args;
    std::string pnpIdFilter;    // --pnpid
    std::string backendFilter;  // --backend nvapi|igcl|adl|winapi|auto
    uint8_t i2cAddr = ddcci::kAddrDdcCi;
    bool readReply = false;     // --read, for the raw command
    unsigned delayMs = ddcci::kDelayAfterWriteMs;
    bool verbose = false;
    bool lenientChecksum = false;
    bool saveSettings = false;  // --save after setvcp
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
    int base =
        (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) ? 16 : 10;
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

void PrintWireLog(const std::vector<std::string>& wireLog) {
    for (const auto& line : wireLog) {
        std::printf("    %s\n", line.c_str());
    }
}

void PrintWarnings(const std::string& warning) {
    if (warning.empty()) return;
    size_t start = 0;
    while (start <= warning.size()) {
        size_t nl = warning.find('\n', start);
        std::string line = (nl == std::string::npos)
                               ? warning.substr(start)
                               : warning.substr(start, nl - start);
        if (!line.empty()) {
            std::printf("    warning: %s\n", line.c_str());
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 1) {
        DWORD pids[2] = {};
        if (GetConsoleProcessList(pids, 2) == 1) {
            FreeConsole();
        }
        return ddc::gui::Run();
    }

    Options opts;
    if (!ParseArgs(argc, argv, opts)) return 1;
    if (opts.command.empty()) {
        PrintUsage();
        return 1;
    }

    // ---- backends & display enumeration ----
    ddc::Engine engine;
    ddc::InitReport init = engine.InitAndEnumerate(opts.backendFilter);
    for (const auto& line : init.backendLogs) {
        std::printf("%s\n", line.c_str());
    }
    if (!init.error.empty()) {
        std::fprintf(stderr, "error: %s\n", init.error.c_str());
        return 1;
    }

    const auto& displays = engine.Displays();

    // ---- list is read-only and prints everything ----
    std::printf("\n");
    if (opts.command == "list") {
        for (size_t i = 0; i < displays.size(); ++i) {
            const ddc::Display& d = displays[i].display;
            std::printf("[%zu] %-5s %-5s %-8s %-24s %s\n", i,
                        d.backendName.c_str(), d.connector.c_str(),
                        d.pnpId.empty() ? "?" : d.pnpId.c_str(),
                        d.model.empty() ? "(no model in EDID)" : d.model.c_str(),
                        displays[i].supported ? "SUPPORTED" : "unsupported");
            if (!d.edidOk && !d.edidError.empty())
                std::printf("      EDID unreadable: %s\n", d.edidError.c_str());
            if (opts.verbose)
                std::printf("      adapter=%s displayId=0x%08X\n",
                            d.adapter.c_str(), d.displayId);
        }
        return 0;
    }

    // ---- dumpedid is read-only and never gated by the support list ----
    if (opts.command == "dumpedid") {
        if (opts.args.size() > 1) {
            std::fprintf(stderr, "usage: dumpedid [output-path]\n");
            return 1;
        }

        std::vector<size_t> matched =
            ddc::Engine::MatchByPnpId(displays, opts.pnpIdFilter);

        if (matched.empty()) {
            std::fprintf(stderr,
                         "no display matched the filter; nothing was read\n");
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
            const ddc::Display& d = displays[i].display;
            std::printf("[%zu] %s\n", i, d.Label().c_str());
            ++acted;

            ddc::DumpEdidResult r =
                engine.DumpEdid(i, opts.args.size() == 1 ? opts.args[0] : "");
            if (!r.ok) {
                std::printf("    FAILED: %s\n", r.error.c_str());
                ++failed;
                continue;
            }
            std::printf("    wrote %zu bytes to %s\n", r.bytesWritten,
                        r.path.c_str());
        }

        std::printf("\n%d display(s) acted on, %d failed.\n", acted, failed);
        return failed == 0 ? 0 : 2;
    }

    // ---- edid: decode and print, never gated by the support list ----
    if (opts.command == "edid") {
        if (!opts.args.empty()) {
            std::fprintf(stderr, "usage: edid\n");
            return 1;
        }

        std::vector<size_t> matched =
            ddc::Engine::MatchByPnpId(displays, opts.pnpIdFilter);
        if (matched.empty()) {
            std::fprintf(stderr,
                         "no display matched the filter; nothing was read\n");
            return 3;
        }

        int acted = 0, failed = 0;
        for (size_t i : matched) {
            const ddc::Display& d = displays[i].display;
            std::printf("[%zu] %s\n", i, d.Label().c_str());
            ++acted;

            ddc::TextResult r = engine.DecodeEdid(i);
            if (!r.ok) {
                std::printf("    %s\n\n", r.error.c_str());
                ++failed;
                continue;
            }

            // Indent the whole report so it visually nests under "[i] label".
            std::string indented = "    ";
            for (char c : r.text) {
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

    ddc::SessionOptions sessionOpts;
    sessionOpts.i2cAddr = opts.i2cAddr;
    sessionOpts.delayMs = opts.delayMs;
    sessionOpts.verbose = opts.verbose;
    sessionOpts.lenientChecksum = opts.lenientChecksum;

    // ---- run against every display that passes filter + the support list ----
    int acted = 0;
    int failed = 0;

    std::vector<size_t> matched =
        ddc::Engine::MatchByPnpId(displays, opts.pnpIdFilter);
    for (size_t i : matched) {
        const ddc::Display& d = displays[i].display;

        if (!displays[i].supported) {
            std::printf("[%zu] %s -> SKIPPED, PNPID %s is not supported\n", i,
                        d.Label().c_str(),
                        d.pnpId.empty() ? "(unreadable)" : d.pnpId.c_str());
            continue;
        }

        if (displays[i].backend->WriteNeedsAdmin() &&
            opts.command != "getvcp" && opts.command != "caps") {
            std::printf("[%zu] %s: note - this backend needs Administrator for "
                        "writes\n",
                        i, d.Label().c_str());
        }

        std::printf("[%zu] %s\n", i, d.Label().c_str());
        ++acted;

        if (opts.command == "getvcp") {
            ddc::VcpResult r = engine.GetVcp(i, vcpCode, sessionOpts);
            PrintWireLog(r.wireLog);
            PrintWarnings(r.warning);
            if (!r.ok) {
                std::printf("    %s\n", r.error.c_str());
                ++failed;
            } else if (!r.vcpSupported) {
                std::printf("    VCP 0x%02X: not supported by this monitor\n",
                            vcpCode);
                ++failed;
            } else {
                std::printf("    VCP 0x%02X = %u (max %u, type %s)\n", vcpCode,
                            r.current, r.maximum,
                            r.type ? "momentary" : "set-parameter");
            }
        } else if (opts.command == "setvcp") {
            ddc::SetVcpResult r =
                engine.SetVcp(i, vcpCode, vcpValue, false, sessionOpts);
            PrintWireLog(r.wireLog);
            if (!r.ok) {
                std::printf("    FAILED: %s\n", r.error.c_str());
                ++failed;
            } else {
                std::printf("    VCP 0x%02X <- %u  OK\n", vcpCode, vcpValue);
                if (opts.saveSettings) {
                    Sleep(ddcci::kDelayBetweenCmdsMs);
                    ddc::SetVcpResult sr = engine.SaveSettings(i, sessionOpts);
                    PrintWireLog(sr.wireLog);
                    if (!sr.ok) {
                        std::printf("    save settings FAILED: %s\n",
                                    sr.error.c_str());
                        ++failed;
                    } else {
                        std::printf("    save settings OK\n");
                    }
                }
            }
        } else if (opts.command == "caps") {
            ddc::TextResult r = engine.GetCapabilities(i, sessionOpts);
            PrintWireLog(r.wireLog);
            PrintWarnings(r.warning);
            if (!r.ok) {
                std::printf("    %s\n", r.error.c_str());
                ++failed;
            } else {
                std::printf("    capabilities (%zu bytes):\n    %s\n",
                            r.text.size(), r.text.c_str());
            }
        } else if (opts.command == "raw") {
            ddc::RawResult r =
                engine.SendRaw(i, rawPayload, opts.readReply, sessionOpts);
            if (!r.wireLog.empty()) {
                std::printf("    %s\n", r.wireLog[0].c_str());
            }
            if (r.sentPayload.empty()) {
                std::printf("    FAILED: %s\n", r.error.c_str());
                ++failed;
            } else {
                std::printf("    sent %zu-byte payload: %s\n",
                            r.sentPayload.size(),
                            ddcci::ToHex(r.sentPayload).c_str());
                if (r.readAttempted) {
                    for (size_t w = 1; w < r.wireLog.size(); ++w) {
                        std::printf("    %s\n", r.wireLog[w].c_str());
                    }
                    PrintWarnings(r.warning);
                    if (!r.ok) {
                        std::printf("    reply FAILED: %s\n", r.error.c_str());
                        ++failed;
                    } else {
                        std::printf("    reply payload (%zu bytes): %s\n",
                                    r.replyPayload.size(),
                                    ddcci::ToHex(r.replyPayload).c_str());
                    }
                }
            }
        }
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
