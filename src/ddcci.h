// ddcci.h - DDC/CI (VESA Display Data Channel Command Interface) framing.
//
// This layer knows nothing about GPUs. It only builds and parses the byte
// frames that travel on the monitor's I2C DDC channel, so it is shared by
// every backend (NVIDIA NVAPI, Intel IGCL, ...).
//
// Frame formats (VESA DDC/CI 1.1):
//
//   Host -> Display, written to I2C address 0x37 (0x6E when left-shifted):
//       [0x51] [0x80|len] [payload 1..len] [checksum]
//       checksum = 0x6E XOR 0x51 XOR (0x80|len) XOR payload...
//       (0x6E is the destination address as it appears on the wire.)
//
//   Display -> Host, read from I2C address 0x37:
//       [0x6E] [0x80|len] [payload 1..len] [checksum]
//       checksum = 0x50 XOR 0x6E XOR (0x80|len) XOR payload...
//       (0x50 is the host's DDC/CI address, used as the reply's destination.)
//
// The length field is 7 bits, so the protocol ceiling for one payload is 127
// bytes. This tool enforces a stricter 120-byte cap (kMaxPayload) as required,
// which also keeps the full frame (payload + 3) inside the per-vendor I2C
// buffers: Intel IGCL's CTL_I2C_MAX_DATA_SIZE is 128 bytes.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ddcci {

// Hard cap on a single DDC/CI command payload, in bytes.
constexpr size_t kMaxPayload = 120;

// I2C addresses, in the "shifted left by one" 8-bit form used by both
// NVAPI and IGCL.
constexpr uint8_t kAddrDdcCi = 0x6E;  // 0x37 << 1 - the command channel
constexpr uint8_t kAddrEdid = 0xA0;   // 0x50 << 1 - the EDID ROM

// Address bytes that appear inside the frames themselves.
constexpr uint8_t kHostSourceAddr = 0x51;  // host as sender, in a request
constexpr uint8_t kHostDestAddr = 0x50;    // host as receiver, in a reply
constexpr uint8_t kDisplaySourceAddr = 0x6E;

// Standard DDC/CI opcodes.
constexpr uint8_t kOpVcpRequest = 0x01;
constexpr uint8_t kOpVcpReply = 0x02;
constexpr uint8_t kOpVcpSet = 0x03;
constexpr uint8_t kOpSaveSettings = 0x0C;
constexpr uint8_t kOpCapabilitiesReply = 0xE3;
constexpr uint8_t kOpCapabilitiesRequest = 0xF3;

// Minimum idle time the spec requires between transactions on the DDC
// channel. Monitors that are pushed faster than this simply NAK or return
// garbage, so every caller should honour these.
constexpr unsigned kDelayAfterWriteMs = 50;   // before reading the reply
constexpr unsigned kDelayBetweenCmdsMs = 50;  // before the next command

// Builds a complete host->display frame around `payload`.
// Returns false and sets `err` if the payload is empty or exceeds kMaxPayload.
bool BuildFrame(const std::vector<uint8_t>& payload, std::vector<uint8_t>& frame,
                std::string& err);

// Validates a display->host frame in `raw` and extracts its payload.
// `strictChecksum` false downgrades a checksum mismatch to a warning in
// `warn` instead of an error, because some monitors compute it incorrectly.
bool ParseReply(const std::vector<uint8_t>& raw, std::vector<uint8_t>& payload,
                bool strictChecksum, std::string& err, std::string& warn);

// Parses a host->display frame - the inverse of BuildFrame. Every real
// backend only ever forwards BuildFrame's bytes straight onto a wire and
// never needs to look inside them, so this had no caller until the Windows
// fallback backend needed to decode an outgoing frame's opcode in order to
// map it onto the fixed set of DDC/CI operations Win32 exposes.
bool ParseFrame(const std::vector<uint8_t>& frame, std::vector<uint8_t>& payload,
                std::string& err);

// Builds a complete display->host reply frame around `payload` - the
// encode-side mirror of ParseReply. A real backend never needs this either,
// since a real monitor's reply arrives as bytes already; it exists only for
// a backend that must fabricate a wire-accurate reply because the
// underlying call already hands back decoded values instead of raw bytes
// (currently only the Windows fallback backend).
bool BuildReplyFrame(const std::vector<uint8_t>& payload, std::vector<uint8_t>& frame,
                     std::string& err);

// Payload builders for the standard commands.
std::vector<uint8_t> MakeVcpRequest(uint8_t vcpCode);
std::vector<uint8_t> MakeVcpSet(uint8_t vcpCode, uint16_t value);
std::vector<uint8_t> MakeSaveSettings();
std::vector<uint8_t> MakeCapabilitiesRequest(uint16_t offset);

// Decoded "VCP Feature Reply" (opcode 0x02).
struct VcpReply {
    uint8_t vcpCode = 0;
    bool supported = false;  // result code 0 == supported
    uint8_t type = 0;        // 0 = set parameter, 1 = momentary
    uint16_t maximum = 0;
    uint16_t current = 0;
};

// Parses a VCP Feature Reply payload. `expectedCode` is checked against the
// code echoed by the monitor to catch replies that belong to another command.
bool ParseVcpReply(const std::vector<uint8_t>& payload, uint8_t expectedCode,
                   VcpReply& out, std::string& err);

// Parses a Capabilities Reply payload (opcode 0xE3), returning the fragment
// offset and its text.
bool ParseCapabilitiesReply(const std::vector<uint8_t>& payload, uint16_t& offset,
                            std::string& text, std::string& err);

// Hex helpers for the CLI.
std::string ToHex(const std::vector<uint8_t>& bytes);
bool ParseHexBytes(const std::vector<std::string>& tokens, std::vector<uint8_t>& out,
                   std::string& err);

}  // namespace ddcci
