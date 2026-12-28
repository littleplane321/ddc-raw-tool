// supportlist.h - the list of monitors this tool is allowed to talk to.
//
// This is not a permission gate on top of otherwise-general support: a
// monitor's PNPID being absent from the list means the monitor is not
// supported, full stop. There is no broader "everything works, this just
// restricts it" mode underneath.
//
// The list is compiled into the binary. There is deliberately no file, no
// command-line flag and no environment variable that can extend, replace or
// bypass it at run time: changing which monitors this tool supports means
// editing kSupportList in supportlist.cpp and rebuilding.
//
// Policy enforced by the tool:
//   * Reading EDID (I2C 0xA0) is always permitted. It has to be, because the
//     PNPID a monitor is matched against is read from the EDID itself.
//   * Every DDC/CI transfer on I2C 0x6E - read or write - requires the
//     monitor's PNPID to be on the list. A read is still a command sent to
//     the panel, so it is gated too.
//   * A monitor whose EDID could not be read has no PNPID, and is refused.

#pragma once

#include <string>

namespace ddc {
namespace supportlist {

// True when `pnpId` is a supported monitor. Case-insensitive; an empty or
// unreadable PNPID is never supported.
bool Supports(const std::string& pnpId);

}  // namespace supportlist
}  // namespace ddc
