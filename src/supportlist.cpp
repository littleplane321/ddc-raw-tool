#include "supportlist.h"

#include <algorithm>
#include <cctype>
#include <vector>

namespace ddc {
namespace supportlist {
namespace {

// ---------------------------------------------------------------------------
// THE SUPPORT LIST
//
// Only monitors whose EDID reports one of these PNPIDs will receive any
// DDC/CI traffic. Anything else is simply not a supported monitor. To
// change what's supported, edit this array and rebuild - that is the only
// way, by design.
//
// A PNPID is the three-letter EDID manufacturer code followed by the
// four-hex-digit product code, e.g. "ABC1234". Run "ddc_tool.exe list" to
// see the PNPID of every attached monitor.
// ---------------------------------------------------------------------------
const char* const kSupportList[] = {
    "ABC1234",
};

std::string Upper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return std::toupper(c); });
    return s;
}

const std::vector<std::string>& Table() {
    static const std::vector<std::string> table = [] {
        std::vector<std::string> v;
        for (const char* e : kSupportList) v.push_back(Upper(e));
        return v;
    }();
    return table;
}

}  // namespace

bool Supports(const std::string& pnpId) {
    if (pnpId.empty()) return false;  // unidentified monitor is never supported
    const std::string want = Upper(pnpId);
    for (const std::string& e : Table())
        if (e == want) return true;
    return false;
}

}  // namespace supportlist
}  // namespace ddc
