// ui_layout.h - Persistent GUI window size, splitter ratios, and ListView column widths.

#pragma once

#include <string>

namespace ddc {
namespace layout {

struct Config {
    int windowW = 1040;          // logical 96-DPI pixels (900..3840)
    int windowH = 780;           // logical 96-DPI pixels (660..2160)
    double logHeightRatio = 0.28;  // fraction of middle+log area (0.14..0.68)
    double vcpLeftRatio = 0.37;    // fraction of VCP tab width (0.22..0.62)
    bool customColWidths = false;
    int colCodeW = 64;           // logical 96-DPI pixels (48..400)
    int colNameW = 170;          // logical 96-DPI pixels (48..1000)
    int colTypeW = 62;           // logical 96-DPI pixels (48..400)
};

Config DefaultConfig();
void ClampConfig(Config& cfg);

std::string GetDefaultLayoutPath();

bool ParseLayoutJson(const std::string& jsonText, Config& out);
std::string SerializeLayoutJson(const Config& cfg);

Config LoadOrDefault(const std::string& utf8Path);
bool SaveAtomic(const std::string& utf8Path, const Config& cfg);

}  // namespace layout
}  // namespace ddc
