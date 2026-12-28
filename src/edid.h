// edid.h - EDID 1.x parsing: a minimal identity-only pass (Parse), and a
// much more detailed decode for human display (DecodeDetails/FormatDetails,
// behind the `edid` command).
//
// The PNPID a monitor is checked against the support list with comes from
// its own EDID rather than from Windows' display enumeration, so the
// identity is read over the same physical link the DDC/CI commands go out
// on. Bytes 8-9 hold the manufacturer ID as three 5-bit letters, bytes
// 10-11 the product code as a little-endian word: together they form e.g.
// "ABC1234".

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace edid {

struct Info {
    std::string pnpId;      // e.g. "ABC1234"
    std::string modelName;  // descriptor 0xFC, if present
    std::string serial;     // descriptor 0xFF, if present
    bool checksumOk = false;
};

// Parses the first 128-byte EDID block. Returns false if `data` is too short
// or lacks the fixed 00 FF FF FF FF FF FF 00 header.
bool Parse(const std::vector<uint8_t>& data, Info& out, std::string& err);

// Decodes a PNPID from the packed 16-bit EDID manufacturer id and product
// code - the same two numbers EDID bytes 8-11 hold, and the same two
// numbers Windows' DISPLAYCONFIG_TARGET_DEVICE_NAME reports directly as
// edidManufactureId/edidProductCodeId. Shared so a monitor's identity comes
// out identical whether it was read from a raw EDID block or reported by
// that Windows API.
bool DecodePnpId(uint16_t manufacturerId, uint16_t productCode, std::string& pnpId,
                 std::string& err);

// ---- Detailed decode, for human-readable display (the `edid` command) ----
//
// Everything above exists purely to identify a monitor against the support
// list. This second layer decodes much more of the EDID 1.x base block -
// the fields a human actually wants to see - from the same raw bytes
// Parse() reads (Display::edidRaw); it sends no DDC/CI command and touches
// no backend, so like reading EDID itself, it is never gated by the
// support list (see supportlist.h).
//
// CEA-861 extension blocks (audio formats, extra video modes, HDR
// metadata, ...) are not decoded - only their count is reported. A few
// corners of the base block are read but not further decoded either,
// because this file's author was not confident of the exact bit layout
// without a spec in hand: the EDID 1.4 range-limit byte's extended offset
// flags (very high refresh-rate ranges needing more than one byte), the
// stereo-mode bits of a detailed timing's flags byte, and the payloads of
// the rarer descriptor types (0xFB additional white point, 0xFA additional
// standard timings, 0xF8 CVT 3-byte codes) - these are counted, not parsed.

struct Chromaticity {
    double x = 0.0;
    double y = 0.0;
};

struct StandardTiming {
    uint16_t widthPx = 0;
    uint16_t heightPx = 0;
    uint8_t refreshHz = 0;
};

struct DetailedTiming {
    uint32_t pixelClockHz = 0;
    uint16_t hActive = 0, hBlank = 0, hSyncOffset = 0, hSyncWidth = 0;
    uint16_t vActive = 0, vBlank = 0, vSyncOffset = 0, vSyncWidth = 0;
    uint16_t hImageMm = 0, vImageMm = 0;
    uint8_t hBorder = 0, vBorder = 0;
    bool interlaced = false;
    std::string syncType;  // e.g. "digital separate (+hsync -vsync)"
    bool isPreferred = false;  // true only for detailed timing #1, and only
                               // when the feature byte marks it as native
};

struct RangeLimits {
    bool present = false;
    uint8_t minVerticalHz = 0, maxVerticalHz = 0;
    uint8_t minHorizontalKHz = 0, maxHorizontalKHz = 0;
    uint16_t maxPixelClockMHz = 0;  // 0 if the monitor left this unspecified
};

struct Details {
    // Vendor/product identification.
    std::string pnpId;
    uint16_t productCode = 0;
    uint32_t serialNumber = 0;  // binary serial, bytes 12-15; 0 = not set

    bool hasManufactureDate = false;
    bool isModelYear = false;   // true: `manufactureYear` is a model year,
                                // not the year part of a week+year date
    uint8_t manufactureWeek = 0;
    int manufactureYear = 0;

    uint8_t edidVersion = 0, edidRevision = 0;

    // Basic display parameters.
    bool digitalInput = false;
    uint8_t bitDepth = 0;             // digital only; 0 = undefined
    std::string videoInterface;       // digital only; "" if undefined
    uint8_t signalLevel = 0;          // analog only, raw 2-bit code
    bool separateSync = false, compositeSync = false, syncOnGreen = false;  // analog only

    uint8_t maxHorizCm = 0, maxVertCm = 0;  // 0,0 = not specified
    bool aspectRatioOnly = false;           // EDID 1.4: only an aspect ratio was given
    double aspectRatio = 0.0;               // meaningful only if aspectRatioOnly

    bool gammaInExtension = false;
    double gamma = 0.0;

    bool dpmsStandby = false, dpmsSuspend = false, dpmsActiveOff = false;
    std::string colorType;          // e.g. "RGB 4:4:4" or "RGB color"
    bool srgb = false;
    bool preferredTimingIsNative = false;
    bool continuousFrequency = false;

    Chromaticity red, green, blue, white;

    std::vector<std::string> establishedTimings;
    std::vector<StandardTiming> standardTimings;
    std::vector<DetailedTiming> detailedTimings;

    std::string monitorName;                   // descriptor 0xFC
    std::string serialText;                    // descriptor 0xFF
    std::vector<std::string> unspecifiedText;   // descriptor(s) 0xFE
    RangeLimits rangeLimits;                    // descriptor 0xFD
    int otherDescriptorsSeen = 0;               // 0xFB/0xFA/0xF8/unknown tags: counted, not decoded

    uint8_t extensionBlockCount = 0;
    bool checksumOk = false;
};

// Decodes everything Details lists out of the first 128-byte EDID block in
// `data` (any bytes past it are extension blocks - only their count, from
// the base block's own byte 126, is reported). Fails only for the same
// reasons Parse() does - too short, or a missing header signature; a value
// being absent or unreadable inside an otherwise-valid block just leaves
// its Details field at its default rather than failing the whole decode.
bool DecodeDetails(const std::vector<uint8_t>& data, Details& out, std::string& err);

// Renders `d` as a multi-line, human-readable report - the actual content
// behind the `edid` command. No trailing newline.
std::string FormatDetails(const Details& d);

}  // namespace edid
