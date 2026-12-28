#include "ddcci.h"

#include <cstdio>
#include <cstdlib>

namespace ddcci {
namespace {

uint8_t Xor(const uint8_t* data, size_t len, uint8_t seed) {
    uint8_t c = seed;
    for (size_t i = 0; i < len; ++i) c ^= data[i];
    return c;
}

}  // namespace

bool BuildFrame(const std::vector<uint8_t>& payload, std::vector<uint8_t>& frame,
                std::string& err) {
    if (payload.empty()) {
        err = "empty DDC/CI payload";
        return false;
    }
    if (payload.size() > kMaxPayload) {
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "payload is %zu bytes, over the %zu-byte limit",
                      payload.size(), kMaxPayload);
        err = buf;
        return false;
    }

    frame.clear();
    frame.reserve(payload.size() + 3);
    frame.push_back(kHostSourceAddr);
    frame.push_back(static_cast<uint8_t>(0x80 | payload.size()));
    frame.insert(frame.end(), payload.begin(), payload.end());

    // The destination address is on the wire ahead of these bytes, so it
    // seeds the checksum even though we do not transmit it ourselves.
    frame.push_back(Xor(frame.data(), frame.size(), kAddrDdcCi));
    return true;
}

bool ParseReply(const std::vector<uint8_t>& raw, std::vector<uint8_t>& payload,
                bool strictChecksum, std::string& err, std::string& warn) {
    payload.clear();
    warn.clear();

    if (raw.size() < 3) {
        err = "reply too short to be a DDC/CI frame";
        return false;
    }
    if (raw[0] != kDisplaySourceAddr) {
        char buf[128];
        std::snprintf(buf, sizeof(buf),
                      "reply source address is 0x%02X, expected 0x%02X "
                      "(monitor did not answer, or DDC/CI is disabled)",
                      raw[0], kDisplaySourceAddr);
        err = buf;
        return false;
    }
    if ((raw[1] & 0x80) == 0) {
        err = "reply length byte is missing its 0x80 marker";
        return false;
    }

    const size_t len = raw[1] & 0x7F;
    if (len == 0) {
        err = "monitor returned a zero-length reply (command not supported)";
        return false;
    }
    if (raw.size() < len + 3) {
        char buf[128];
        std::snprintf(buf, sizeof(buf),
                      "reply claims %zu payload bytes but only %zu were read",
                      len, raw.size() - 3);
        err = buf;
        return false;
    }

    const uint8_t expected = Xor(raw.data(), len + 2, kHostDestAddr);
    const uint8_t actual = raw[len + 2];
    if (expected != actual) {
        char buf[128];
        std::snprintf(buf, sizeof(buf),
                      "reply checksum is 0x%02X, computed 0x%02X", actual,
                      expected);
        if (strictChecksum) {
            err = buf;
            return false;
        }
        warn = buf;
    }

    payload.assign(raw.begin() + 2, raw.begin() + 2 + len);
    return true;
}

bool ParseFrame(const std::vector<uint8_t>& frame, std::vector<uint8_t>& payload,
                std::string& err) {
    payload.clear();

    if (frame.size() < 3) {
        err = "frame too short to be a DDC/CI frame";
        return false;
    }
    if (frame[0] != kHostSourceAddr) {
        char buf[96];
        std::snprintf(buf, sizeof(buf),
                      "frame source address is 0x%02X, expected 0x%02X",
                      frame[0], kHostSourceAddr);
        err = buf;
        return false;
    }
    if ((frame[1] & 0x80) == 0) {
        err = "frame length byte is missing its 0x80 marker";
        return false;
    }

    const size_t len = frame[1] & 0x7F;
    if (len == 0) {
        err = "zero-length frame";
        return false;
    }
    if (frame.size() < len + 3) {
        err = "frame claims more payload bytes than it contains";
        return false;
    }

    const uint8_t expected = Xor(frame.data(), len + 2, kAddrDdcCi);
    const uint8_t actual = frame[len + 2];
    if (expected != actual) {
        char buf[144];
        std::snprintf(buf, sizeof(buf),
                      "frame checksum is 0x%02X, computed 0x%02X - this frame "
                      "never touched a wire, so this is a bug in the caller",
                      actual, expected);
        err = buf;
        return false;
    }

    payload.assign(frame.begin() + 2, frame.begin() + 2 + len);
    return true;
}

bool BuildReplyFrame(const std::vector<uint8_t>& payload, std::vector<uint8_t>& frame,
                     std::string& err) {
    if (payload.empty()) {
        err = "empty DDC/CI payload";
        return false;
    }
    if (payload.size() > kMaxPayload) {
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "payload is %zu bytes, over the %zu-byte limit",
                      payload.size(), kMaxPayload);
        err = buf;
        return false;
    }

    frame.clear();
    frame.reserve(payload.size() + 3);
    frame.push_back(kDisplaySourceAddr);
    frame.push_back(static_cast<uint8_t>(0x80 | payload.size()));
    frame.insert(frame.end(), payload.begin(), payload.end());

    // Mirrors BuildFrame: the destination address (the host, 0x50) is on
    // the wire ahead of these bytes for a real reply, so it seeds the
    // checksum the same way even though this reply never touched a wire.
    frame.push_back(Xor(frame.data(), frame.size(), kHostDestAddr));
    return true;
}

std::vector<uint8_t> MakeVcpRequest(uint8_t vcpCode) {
    return {kOpVcpRequest, vcpCode};
}

std::vector<uint8_t> MakeVcpSet(uint8_t vcpCode, uint16_t value) {
    return {kOpVcpSet, vcpCode, static_cast<uint8_t>(value >> 8),
            static_cast<uint8_t>(value & 0xFF)};
}

std::vector<uint8_t> MakeSaveSettings() { return {kOpSaveSettings}; }

std::vector<uint8_t> MakeCapabilitiesRequest(uint16_t offset) {
    return {kOpCapabilitiesRequest, static_cast<uint8_t>(offset >> 8),
            static_cast<uint8_t>(offset & 0xFF)};
}

bool ParseVcpReply(const std::vector<uint8_t>& payload, uint8_t expectedCode,
                   VcpReply& out, std::string& err) {
    if (payload.size() < 8) {
        err = "VCP reply is shorter than the required 8 bytes";
        return false;
    }
    if (payload[0] != kOpVcpReply) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "expected opcode 0x02, got 0x%02X",
                      payload[0]);
        err = buf;
        return false;
    }
    if (payload[2] != expectedCode) {
        char buf[128];
        std::snprintf(buf, sizeof(buf),
                      "monitor answered for VCP 0x%02X but 0x%02X was asked for",
                      payload[2], expectedCode);
        err = buf;
        return false;
    }

    out.supported = (payload[1] == 0x00);
    out.vcpCode = payload[2];
    out.type = payload[3];
    out.maximum = static_cast<uint16_t>((payload[4] << 8) | payload[5]);
    out.current = static_cast<uint16_t>((payload[6] << 8) | payload[7]);
    return true;
}

bool ParseCapabilitiesReply(const std::vector<uint8_t>& payload, uint16_t& offset,
                            std::string& text, std::string& err) {
    if (payload.size() < 3) {
        err = "capabilities reply is too short";
        return false;
    }
    if (payload[0] != kOpCapabilitiesReply) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "expected opcode 0xE3, got 0x%02X",
                      payload[0]);
        err = buf;
        return false;
    }
    offset = static_cast<uint16_t>((payload[1] << 8) | payload[2]);
    text.assign(payload.begin() + 3, payload.end());
    return true;
}

std::string ToHex(const std::vector<uint8_t>& bytes) {
    std::string s;
    char buf[4];
    for (size_t i = 0; i < bytes.size(); ++i) {
        std::snprintf(buf, sizeof(buf), "%02X", bytes[i]);
        if (i) s += ' ';
        s += buf;
    }
    return s;
}

namespace {

// Decodes one whitespace-free hex chunk (already 0x-stripped) into `out`.
// `original` is only for error messages, so they still show what the user
// actually typed rather than the stripped/split form.
bool DecodeHexChunk(const std::string& chunk, const std::string& original,
                    std::vector<uint8_t>& out, std::string& err) {
    if (chunk.size() % 2 != 0) {
        err = "hex token '" + original + "' has an odd number of digits";
        return false;
    }
    for (size_t i = 0; i < chunk.size(); i += 2) {
        char* end = nullptr;
        std::string byteStr = chunk.substr(i, 2);
        long v = std::strtol(byteStr.c_str(), &end, 16);
        if (end != byteStr.c_str() + 2 || v < 0 || v > 0xFF) {
            err = "'" + original + "' is not valid hex";
            return false;
        }
        out.push_back(static_cast<uint8_t>(v));
    }
    return true;
}

}  // namespace

bool ParseHexBytes(const std::vector<std::string>& tokens, std::vector<uint8_t>& out,
                   std::string& err) {
    out.clear();
    for (const std::string& tokenIn : tokens) {
        // Each argv token may itself carry several byte groups separated by
        // whitespace - e.g. someone pasting "51 82 01 10" as one quoted
        // shell argument - so it is split before the "0x03" / "03" /
        // "03100064" handling that already applied per shell-split token.
        size_t pos = 0;
        while (pos < tokenIn.size()) {
            size_t start = tokenIn.find_first_not_of(" \t", pos);
            if (start == std::string::npos) break;
            size_t end = tokenIn.find_first_of(" \t", start);
            if (end == std::string::npos) end = tokenIn.size();
            std::string t = tokenIn.substr(start, end - start);
            pos = end;

            if (t.size() > 2 && (t[0] == '0') && (t[1] == 'x' || t[1] == 'X'))
                t = t.substr(2);
            if (t.empty()) continue;
            if (!DecodeHexChunk(t, tokenIn, out, err)) return false;
        }
    }
    if (out.empty()) {
        err = "no bytes given";
        return false;
    }
    return true;
}

}  // namespace ddcci
