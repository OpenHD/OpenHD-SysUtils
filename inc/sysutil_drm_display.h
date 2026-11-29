#pragma once

#include <filesystem>

namespace sysutil {

struct SysutilConfig;

bool uses_rockchip_display_settings(int platform_type);
bool uses_nxp_display_settings(int platform_type);
const char* nxp_forced_modeline(int width, int height, int refresh);
bool apply_pi_1080p100_weston(const SysutilConfig& config,
                             const std::filesystem::path& root, bool& changed);

// The disk root is supplied separately so the same update can be tested on image fixtures.
bool apply_rockchip_display(const SysutilConfig& config,
                          const std::filesystem::path& root, bool& changed);
bool apply_nxp_display(const SysutilConfig& config,
                       const std::filesystem::path& root, bool& changed);

}  // namespace sysutil
