#include "edid.h"

#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>

namespace edid {
namespace {

const uint8_t kHeader[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};

// Descriptor blocks live at 54, 72, 90 and 108, each 18 bytes long.
std::string ReadTextDescriptor(const std::vector<uint8_t>& d, uint8_t tag) {
    for (size_t base = 54; base + 18 <= 128; base += 18) {
        if (d[base] != 0x00 || d[base + 1] != 0x00 || d[base + 2] != 0x00)
            continue;  // a timing descriptor, not a text one
        if (d[base + 3] != tag) continue;
        std::string s;
        for (size_t i = base + 5; i < base + 18; ++i) {
            if (d[i] == 0x0A) break;  // descriptors are LF-terminated
            s += static_cast<char>(d[i]);
        }
        while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) s.pop_back();
        return s;
    }
    return "";
}

// ---- helpers for DecodeDetails/FormatDetails only ----

// A chromaticity coordinate is a 10-bit fraction split across a "high 8
// bits" byte and a "low 2 bits" field packed elsewhere; this reassembles it.
double Chroma10(uint8_t high8, uint8_t low2) {
    uint16_t v = static_cast<uint16_t>((static_cast<uint16_t>(high8) << 2) | (low2 & 0x3));
    return v / 1024.0;
}

// Index i holds the name for established-timing bit (7-i) of byte 35 for
// i=0..7, bit (7-i) of byte 36 for i=8..15, and bit 7 of byte 37 (the one
// standardised slot - Apple 1152x870 - in an otherwise manufacturer-
// reserved byte) for i=16.
const char* const kEstablishedTimingNames[17] = {
    "720x400@70Hz", "720x400@88Hz", "640x480@60Hz", "640x480@67Hz",
    "640x480@72Hz", "640x480@75Hz", "800x600@56Hz", "800x600@60Hz",
    "800x600@72Hz", "800x600@75Hz", "832x624@75Hz", "1024x768@87Hz(i)",
    "1024x768@60Hz", "1024x768@70Hz", "1024x768@75Hz", "1280x1024@75Hz",
    "1152x870@75Hz",
};

// Decodes a detailed timing descriptor's flags byte (offset 17 within the
// 18-byte block). Confident about interlace and, for sync type 3, hsync/
// vsync polarity - these are what every EDID decoder agrees on. The
// stereo-mode bits (6-5, plus bit 0) are deliberately not decoded; see the
// header comment on DecodeDetails.
std::string DecodeSyncType(uint8_t flags, bool& interlacedOut) {
    interlacedOut = (flags & 0x80) != 0;
    const uint8_t syncCode = (flags >> 3) & 0x3;
    const bool bit2 = (flags & 0x04) != 0;
    const bool bit1 = (flags & 0x02) != 0;
    switch (syncCode) {
        case 0:
            return std::string("analog composite") + (bit2 ? ", serrated" : "") +
                  (bit1 ? ", sync on RGB" : ", sync on green");
        case 1:
            return std::string("bipolar analog composite") + (bit2 ? ", serrated" : "") +
                  (bit1 ? ", sync on RGB" : ", sync on green");
        case 2:
            return std::string("digital composite") + (bit2 ? ", serrated" : "");
        case 3:
            return std::string("digital separate (") + (bit1 ? "+hsync " : "-hsync ") +
                  (bit2 ? "+vsync)" : "-vsync)");
        default:
            return "unknown";
    }
}

// Approximate frame rate from the pixel clock and the total (active+blank)
// line/frame counts - the same arithmetic every EDID decoder uses to show
// a detailed timing's refresh rate.
double TimingRefreshHz(const DetailedTiming& t) {
    const uint32_t totalH = static_cast<uint32_t>(t.hActive) + t.hBlank;
    const uint32_t totalV = static_cast<uint32_t>(t.vActive) + t.vBlank;
    if (totalH == 0 || totalV == 0) return 0.0;
    return static_cast<double>(t.pixelClockHz) / (totalH * totalV);
}

// printf-style line builder for FormatDetails, so it reads as a flat list
// of labelled lines instead of a wall of string concatenation.
void AppendLine(std::string& out, const char* fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    out += buf;
    out += "\n";
}

}  // namespace

bool DecodePnpId(uint16_t mfg, uint16_t product, std::string& pnpId, std::string& err) {
    char letters[4] = {0};
    letters[0] = static_cast<char>(((mfg >> 10) & 0x1F) + 'A' - 1);
    letters[1] = static_cast<char>(((mfg >> 5) & 0x1F) + 'A' - 1);
    letters[2] = static_cast<char>((mfg & 0x1F) + 'A' - 1);
    for (int i = 0; i < 3; ++i) {
        if (letters[i] < 'A' || letters[i] > 'Z') {
            err = "EDID manufacturer ID is not three letters";
            return false;
        }
    }

    char buf[16];
    std::snprintf(buf, sizeof(buf), "%s%04X", letters, product);
    pnpId = buf;
    return true;
}

bool Parse(const std::vector<uint8_t>& data, Info& out, std::string& err) {
    if (data.size() < 128) {
        err = "EDID block is shorter than 128 bytes";
        return false;
    }
    for (int i = 0; i < 8; ++i) {
        if (data[i] != kHeader[i]) {
            err = "EDID header signature is missing";
            return false;
        }
    }

    // Manufacturer ID: three 5-bit letters packed big-endian into bytes 8-9,
    // where 1 = 'A'. Product code: little-endian word at bytes 10-11.
    const uint16_t mfg = static_cast<uint16_t>((data[8] << 8) | data[9]);
    const uint16_t product = static_cast<uint16_t>(data[10] | (data[11] << 8));
    if (!DecodePnpId(mfg, product, out.pnpId, err)) return false;

    out.modelName = ReadTextDescriptor(data, 0xFC);
    out.serial = ReadTextDescriptor(data, 0xFF);

    uint8_t sum = 0;
    for (size_t i = 0; i < 128; ++i) sum = static_cast<uint8_t>(sum + data[i]);
    out.checksumOk = (sum == 0);

    return true;
}

bool DecodeDetails(const std::vector<uint8_t>& data, Details& out, std::string& err) {
    // Reuse Parse() for the structural checks and the fields it already
    // gets right (identity + checksum) instead of duplicating that logic.
    Info info;
    if (!Parse(data, info, err)) return false;

    out = Details{};
    out.pnpId = info.pnpId;
    out.monitorName = info.modelName;
    out.serialText = info.serial;
    out.checksumOk = info.checksumOk;

    out.productCode = static_cast<uint16_t>(data[10] | (data[11] << 8));
    out.serialNumber = static_cast<uint32_t>(data[12]) |
                       (static_cast<uint32_t>(data[13]) << 8) |
                       (static_cast<uint32_t>(data[14]) << 16) |
                       (static_cast<uint32_t>(data[15]) << 24);

    const uint8_t week = data[16];
    const uint8_t yearByte = data[17];
    if (week != 0 || yearByte != 0) {
        out.hasManufactureDate = true;
        out.isModelYear = (week == 0xFF);
        out.manufactureWeek = out.isModelYear ? 0 : week;
        out.manufactureYear = yearByte + 1990;
    }

    out.edidVersion = data[18];
    out.edidRevision = data[19];

    const uint8_t videoInput = data[20];
    out.digitalInput = (videoInput & 0x80) != 0;
    if (out.digitalInput) {
        static const uint8_t kBitDepths[8] = {0, 6, 8, 10, 12, 14, 16, 0};
        out.bitDepth = kBitDepths[(videoInput >> 4) & 0x7];
        static const char* const kInterfaces[16] = {
            "", "DVI", "HDMI-a", "HDMI-b", "MDDI", "DisplayPort", "", "",
            "", "",    "",       "",       "",     "",            "", "",
        };
        out.videoInterface = kInterfaces[videoInput & 0xF];
    } else {
        out.signalLevel = (videoInput >> 5) & 0x3;
        out.separateSync = (videoInput & 0x08) != 0;
        out.compositeSync = (videoInput & 0x04) != 0;
        out.syncOnGreen = (videoInput & 0x02) != 0;
    }

    out.maxHorizCm = data[21];
    out.maxVertCm = data[22];
    if (out.maxHorizCm == 0 && out.maxVertCm != 0) {
        out.aspectRatioOnly = true;  // EDID 1.4 portrait-only encoding
        out.aspectRatio = 100.0 / (out.maxVertCm + 99);
    } else if (out.maxHorizCm != 0 && out.maxVertCm == 0) {
        out.aspectRatioOnly = true;  // EDID 1.4 landscape-only encoding
        out.aspectRatio = 100.0 / (out.maxHorizCm + 99);
    }

    if (data[23] == 0xFF) {
        out.gammaInExtension = true;
    } else {
        out.gamma = (data[23] + 100) / 100.0;
    }

    const uint8_t features = data[24];
    out.dpmsStandby = (features & 0x80) != 0;
    out.dpmsSuspend = (features & 0x40) != 0;
    out.dpmsActiveOff = (features & 0x20) != 0;
    const uint8_t colorBits = (features >> 3) & 0x3;
    if (out.digitalInput) {
        static const char* const kDigitalColor[4] = {
            "RGB 4:4:4", "RGB 4:4:4 + YCrCb 4:4:4", "RGB 4:4:4 + YCrCb 4:2:2",
            "RGB 4:4:4 + YCrCb 4:4:4 + YCrCb 4:2:2"};
        out.colorType = kDigitalColor[colorBits];
    } else {
        static const char* const kAnalogColor[4] = {"monochrome/grayscale", "RGB color",
                                                     "non-RGB color", "undefined"};
        out.colorType = kAnalogColor[colorBits];
    }
    out.srgb = (features & 0x04) != 0;
    out.preferredTimingIsNative = (features & 0x02) != 0;
    out.continuousFrequency = (features & 0x01) != 0;

    const uint8_t b25 = data[25];
    const uint8_t b26 = data[26];
    out.red.x = Chroma10(data[27], (b25 >> 6) & 0x3);
    out.red.y = Chroma10(data[28], (b25 >> 4) & 0x3);
    out.green.x = Chroma10(data[29], (b25 >> 2) & 0x3);
    out.green.y = Chroma10(data[30], b25 & 0x3);
    out.blue.x = Chroma10(data[31], (b26 >> 6) & 0x3);
    out.blue.y = Chroma10(data[32], (b26 >> 4) & 0x3);
    out.white.x = Chroma10(data[33], (b26 >> 2) & 0x3);
    out.white.y = Chroma10(data[34], b26 & 0x3);

    for (int bit = 7; bit >= 0; --bit)
        if (data[35] & (1 << bit)) out.establishedTimings.push_back(kEstablishedTimingNames[7 - bit]);
    for (int bit = 7; bit >= 0; --bit)
        if (data[36] & (1 << bit))
            out.establishedTimings.push_back(kEstablishedTimingNames[8 + (7 - bit)]);
    if (data[37] & 0x80) out.establishedTimings.push_back(kEstablishedTimingNames[16]);

    for (int t = 0; t < 8; ++t) {
        const uint8_t b1 = data[38 + t * 2];
        const uint8_t b2 = data[38 + t * 2 + 1];
        if (b1 == 0x01 && b2 == 0x01) continue;  // unused slot

        StandardTiming st;
        st.widthPx = static_cast<uint16_t>((b1 + 31) * 8);
        st.refreshHz = static_cast<uint8_t>((b2 & 0x3F) + 60);
        // Aspect ratio coding is EDID 1.3+ (always true in practice); 1.0-1.2
        // used a fixed 1:1, which this does not special-case.
        switch ((b2 >> 6) & 0x3) {
            case 0: st.heightPx = static_cast<uint16_t>(st.widthPx * 10 / 16); break;  // 16:10
            case 1: st.heightPx = static_cast<uint16_t>(st.widthPx * 3 / 4); break;    // 4:3
            case 2: st.heightPx = static_cast<uint16_t>(st.widthPx * 4 / 5); break;    // 5:4
            case 3: st.heightPx = static_cast<uint16_t>(st.widthPx * 9 / 16); break;   // 16:9
        }
        out.standardTimings.push_back(st);
    }

    for (int i = 0; i < 4; ++i) {
        const size_t base = 54 + static_cast<size_t>(i) * 18;
        const uint16_t pixelClockRaw = static_cast<uint16_t>(data[base] | (data[base + 1] << 8));

        if (pixelClockRaw != 0) {
            DetailedTiming dt;
            dt.pixelClockHz = static_cast<uint32_t>(pixelClockRaw) * 10000;
            dt.hActive = static_cast<uint16_t>(((data[base + 4] >> 4) << 8) | data[base + 2]);
            dt.hBlank = static_cast<uint16_t>(((data[base + 4] & 0xF) << 8) | data[base + 3]);
            dt.vActive = static_cast<uint16_t>(((data[base + 7] >> 4) << 8) | data[base + 5]);
            dt.vBlank = static_cast<uint16_t>(((data[base + 7] & 0xF) << 8) | data[base + 6]);
            dt.hSyncOffset = static_cast<uint16_t>((((data[base + 11] >> 6) & 0x3) << 8) |
                                                   data[base + 8]);
            dt.hSyncWidth = static_cast<uint16_t>((((data[base + 11] >> 4) & 0x3) << 8) |
                                                  data[base + 9]);
            dt.vSyncOffset = static_cast<uint16_t>((((data[base + 11] >> 2) & 0x3) << 4) |
                                                   (data[base + 10] >> 4));
            dt.vSyncWidth = static_cast<uint16_t>(((data[base + 11] & 0x3) << 4) |
                                                  (data[base + 10] & 0xF));
            dt.hImageMm = static_cast<uint16_t>(((data[base + 14] >> 4) << 8) | data[base + 12]);
            dt.vImageMm = static_cast<uint16_t>(((data[base + 14] & 0xF) << 8) | data[base + 13]);
            dt.hBorder = data[base + 15];
            dt.vBorder = data[base + 16];
            dt.syncType = DecodeSyncType(data[base + 17], dt.interlaced);
            dt.isPreferred = (i == 0) && out.preferredTimingIsNative;
            out.detailedTimings.push_back(dt);
            continue;
        }

        // Pixel clock of zero means this is a display descriptor, not a
        // detailed timing: data[base+2] is reserved (0x00), data[base+3] is
        // the tag, data[base+4] is reserved except for the range-limits tag.
        switch (data[base + 3]) {
            case 0xFC:  // monitor name - already have it via Parse()
            case 0xFF:  // serial number (text) - already have it via Parse()
                break;
            case 0xFE: {
                std::string s;
                for (size_t k = base + 5; k < base + 18; ++k) {
                    if (data[k] == 0x0A) break;
                    s += static_cast<char>(data[k]);
                }
                while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) s.pop_back();
                if (!s.empty()) out.unspecifiedText.push_back(s);
                break;
            }
            case 0xFD: {
                RangeLimits r;
                r.present = true;
                r.minVerticalHz = data[base + 5];
                r.maxVerticalHz = data[base + 6];
                r.minHorizontalKHz = data[base + 7];
                r.maxHorizontalKHz = data[base + 8];
                if (data[base + 9] != 0xFF)
                    r.maxPixelClockMHz = static_cast<uint16_t>(data[base + 9]) * 10;
                out.rangeLimits = r;
                break;
            }
            case 0x10:  // dummy descriptor - genuinely nothing to report
                break;
            default:
                ++out.otherDescriptorsSeen;
                break;
        }
    }

    out.extensionBlockCount = data[126];
    return true;
}

std::string FormatDetails(const Details& d) {
    std::string out;

    AppendLine(out, "PNPID              %s",
              d.pnpId.empty() ? "(unreadable)" : d.pnpId.c_str());
    AppendLine(out, "Product code       0x%04X", d.productCode);
    if (d.serialNumber != 0)
        AppendLine(out, "Serial number      %u (0x%08X)", d.serialNumber, d.serialNumber);
    if (d.hasManufactureDate) {
        if (d.isModelYear)
            AppendLine(out, "Model year         %d", d.manufactureYear);
        else if (d.manufactureWeek != 0)
            AppendLine(out, "Manufactured       week %u of %d", d.manufactureWeek,
                      d.manufactureYear);
        else
            AppendLine(out, "Manufactured       %d (week not specified)", d.manufactureYear);
    }
    AppendLine(out, "EDID version       %u.%u", d.edidVersion, d.edidRevision);
    out += "\n";

    if (d.digitalInput) {
        std::string bpc = d.bitDepth ? (" " + std::to_string(d.bitDepth) + " bpc") : std::string();
        AppendLine(out, "Video input        digital, %s%s",
                  d.videoInterface.empty() ? "interface undefined" : d.videoInterface.c_str(),
                  bpc.c_str());
    } else {
        static const char* const kLevels[4] = {
            "0.700,0.300 V p-p (1.0V)", "0.714,0.286 V p-p (1.0V)",
            "1.000,0.400 V p-p (1.4V)", "0.700,0.000 V p-p (0.7V)"};
        AppendLine(out, "Video input        analog, signal level %s%s%s%s",
                  kLevels[d.signalLevel & 0x3], d.separateSync ? ", separate sync" : "",
                  d.compositeSync ? ", composite sync" : "",
                  d.syncOnGreen ? ", sync-on-green" : "");
    }

    if (d.aspectRatioOnly) {
        AppendLine(out, "Screen size        aspect ratio only, %.2f:1", d.aspectRatio);
    } else if (d.maxHorizCm || d.maxVertCm) {
        const double diagIn = std::sqrt(static_cast<double>(d.maxHorizCm) * d.maxHorizCm +
                                        static_cast<double>(d.maxVertCm) * d.maxVertCm) /
                              2.54;
        AppendLine(out, "Screen size        %u x %u cm (~%.1f\" diagonal)", d.maxHorizCm,
                  d.maxVertCm, diagIn);
    } else {
        AppendLine(out, "Screen size        not specified");
    }

    if (d.gammaInExtension)
        AppendLine(out, "Gamma              defined in an extension block");
    else
        AppendLine(out, "Gamma              %.2f", d.gamma);

    AppendLine(out, "Color support      %s%s", d.colorType.c_str(),
              d.srgb ? ", sRGB default" : "");
    AppendLine(out, "DPMS               standby=%s suspend=%s active-off=%s",
              d.dpmsStandby ? "yes" : "no", d.dpmsSuspend ? "yes" : "no",
              d.dpmsActiveOff ? "yes" : "no");
    AppendLine(out, "Preferred timing   %s",
              d.preferredTimingIsNative ? "is the native/preferred mode" : "not marked as native");
    AppendLine(out, "Continuous freq.   %s", d.continuousFrequency ? "yes" : "no");
    out += "\n";

    AppendLine(out,
              "Chromaticity       red(%.3f,%.3f) green(%.3f,%.3f) blue(%.3f,%.3f) white(%.3f,%.3f)",
              d.red.x, d.red.y, d.green.x, d.green.y, d.blue.x, d.blue.y, d.white.x, d.white.y);
    out += "\n";

    if (!d.establishedTimings.empty()) {
        AppendLine(out, "Established timings:");
        for (const auto& t : d.establishedTimings) AppendLine(out, "  %s", t.c_str());
        out += "\n";
    }

    if (!d.standardTimings.empty()) {
        AppendLine(out, "Standard timings:");
        for (const auto& t : d.standardTimings)
            AppendLine(out, "  %ux%u@%uHz", t.widthPx, t.heightPx, t.refreshHz);
        out += "\n";
    }

    if (!d.detailedTimings.empty()) {
        AppendLine(out, "Detailed timings:");
        for (const auto& t : d.detailedTimings) {
            AppendLine(out, "  %ux%u @ %.2fHz%s - pixel clock %.3f MHz, %s%s", t.hActive,
                      t.vActive, TimingRefreshHz(t), t.isPreferred ? " (preferred)" : "",
                      t.pixelClockHz / 1e6, t.syncType.c_str(),
                      t.interlaced ? ", interlaced" : "");
            if (t.hImageMm || t.vImageMm)
                AppendLine(out, "      image size %u x %u mm", t.hImageMm, t.vImageMm);
        }
        out += "\n";
    }

    if (!d.monitorName.empty()) AppendLine(out, "Monitor name       %s", d.monitorName.c_str());
    if (!d.serialText.empty()) AppendLine(out, "Serial (text)      %s", d.serialText.c_str());
    for (const auto& t : d.unspecifiedText) AppendLine(out, "Unspecified text   %s", t.c_str());
    if (d.rangeLimits.present) {
        std::string maxClock = d.rangeLimits.maxPixelClockMHz
                                   ? (", max pixel clock " +
                                      std::to_string(d.rangeLimits.maxPixelClockMHz) + " MHz")
                                   : std::string();
        AppendLine(out, "Range limits       V %u-%uHz, H %u-%ukHz%s",
                  d.rangeLimits.minVerticalHz, d.rangeLimits.maxVerticalHz,
                  d.rangeLimits.minHorizontalKHz, d.rangeLimits.maxHorizontalKHz,
                  maxClock.c_str());
    }
    if (d.otherDescriptorsSeen > 0)
        AppendLine(out, "Other descriptors  %d present, not decoded", d.otherDescriptorsSeen);

    out += "\n";
    AppendLine(out, "Extension blocks   %u%s", d.extensionBlockCount,
              d.extensionBlockCount ? " (not decoded - base block only)" : "");
    AppendLine(out, "Checksum           %s", d.checksumOk ? "OK" : "MISMATCH");

    while (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

}  // namespace edid
