#pragma once

#include <filesystem>

namespace sysutil {

struct SysutilConfig;

// The disk root is supplied separately so the same update can be tested on image fixtures.
bool apply_zero3w_display(const SysutilConfig& config,
                          const std::filesystem::path& root, bool& changed);

}  // namespace sysutil
