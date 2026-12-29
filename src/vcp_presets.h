#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace vcp {

enum class PresetType {
    kRange,
    kEnum,
    kMomentary,
};

struct EnumOption {
    std::string label;
    uint16_t value = 0;
};

struct VcpPreset {
    uint8_t code = 0;
    std::string name;
    PresetType type = PresetType::kRange;
    uint16_t minVal = 0;
    uint16_t maxVal = 100;
    uint16_t triggerValue = 1;
    std::vector<EnumOption> options;
};

enum class LoadStatus {
    kLoaded,
    kCreatedDefault,
    kFallbackDefault,
};

struct LoadResult {
    LoadStatus status = LoadStatus::kFallbackDefault;
    std::vector<VcpPreset> presets;
    std::string message;
};

std::vector<VcpPreset> DefaultPresets();

bool ValidatePreset(const VcpPreset& p, std::string& err);

bool ParsePresetsJson(const std::string& jsonText,
                      std::vector<VcpPreset>& out,
                      std::string& err);

std::string SerializePresetsJson(const std::vector<VcpPreset>& presets);

std::string GetDefaultPresetsPath();

LoadResult LoadOrInitPresets(const std::string& utf8Path);

bool SavePresetsAtomic(const std::string& utf8Path,
                       const std::vector<VcpPreset>& presets,
                       std::string& err);

bool ParseEnumOptionsLines(const std::string& text,
                           std::vector<EnumOption>& out,
                           std::string& err);

std::string FormatEnumOptionsLines(const std::vector<EnumOption>& options);

}  // namespace vcp
