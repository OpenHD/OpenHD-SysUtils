#include "sysutil_drm_display.h"

#include "platforms_generated.h"
#include "sysutil_atomic_file.h"
#include "sysutil_config.h"

#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace sysutil {
namespace {

constexpr const char* kManagedVideo = "# OpenHD forced display mode: ";
// Keep these markers compatible with images configured by the Zero 3W implementation.
constexpr const char* kPreviousVideo = "# OpenHD Zero 3W previous HDMI: ";
constexpr const char* kPreviousMode = "# OpenHD Zero 3W previous Weston mode: ";
constexpr const char* kManagedOutput = "# OpenHD Zero 3W HDMI output";
constexpr const char* kPreviousForceOn = "# OpenHD previous Weston force-on: ";
constexpr const char* k1080p100 = "297.00 1920 2448 2492 2640 1080 1084 1089 1125 +hsync +vsync";

bool read_file(const std::filesystem::path& path, std::string& content) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return false;
  std::ostringstream buffer;
  buffer << file.rdbuf();
  content = buffer.str();
  return !file.bad();
}

std::vector<std::string> split_lines(const std::string& text) {
  std::istringstream input(text);
  std::vector<std::string> lines;
  for (std::string line; std::getline(input, line);) lines.push_back(line);
  return lines;
}

std::string join_lines(const std::vector<std::string>& lines) {
  std::string result;
  for (const auto& line : lines) result += line + '\n';
  return result;
}

std::string trim(const std::string& text) {
  const auto first = text.find_first_not_of(" \t\r");
  if (first == std::string::npos) return {};
  return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}

bool update_extlinux(const std::string& original, const std::string& connector,
                     const std::string& wanted,
                     std::string& result) {
  static const std::regex append(R"(^(\s*append)[ \t]+(.*)$)",
                                 std::regex::icase);
  static const std::regex hdmi(R"((^|[ \t]+)(video=HDMI-A-[12]:[^ \t\r]+))");
  static const std::regex recovery(R"((^|[ \t])(single|rescue|systemd\.unit=(rescue|emergency)\.target)($|[ \t\r]))");
  const auto lines = split_lines(original);
  std::string old_managed;
  for (const auto& line : lines) {
    if (line.rfind(kManagedVideo, 0) == 0) {
      old_managed = trim(line.substr(std::string(kManagedVideo).size()));
      break;
    }
  }

  std::vector<std::string> output;
  std::string previous;
  bool found_append = false;
  bool removed_override = false;
  for (const auto& line : lines) {
    if (line.rfind(kManagedVideo, 0) == 0) {
      removed_override = true;
      continue;
    }
    if (line.rfind(kPreviousVideo, 0) == 0) {
      previous = trim(line.substr(std::string(kPreviousVideo).size()));
      removed_override = true;
      continue;
    }
    std::smatch match;
    if (!std::regex_match(line, match, append) || trim(match[2]) == "-") {
      output.push_back(line);
      continue;
    }
    const bool recovery_boot = std::regex_search(match[2].str(), recovery);
    if (!recovery_boot) found_append = true;
    if (wanted.empty() && old_managed.empty() && previous.empty()) {
      output.push_back(line);
      continue;
    }
    const std::string arguments = match[2];
    std::string updated;
    std::size_t position = 0;
    for (auto token = std::sregex_iterator(arguments.begin(), arguments.end(), hdmi);
         token != std::sregex_iterator(); ++token) {
      const auto offset = static_cast<std::size_t>(token->position());
      const auto end = offset + token->length();
      const std::string value = (*token)[2];
      const bool managed = value.substr(0, value.find(',')) == old_managed;
      const bool replace = !recovery_boot && !wanted.empty() &&
                           value.rfind("video=" + connector + ":", 0) == 0;
      if (managed || replace) {
        updated.append(arguments, position, offset - position);
        position = end;
      }
      if (!managed && replace) {
        if (!previous.empty()) previous += ' ';
        previous += value;
      }
    }
    updated.append(arguments, position, std::string::npos);
    if (recovery_boot) {
      output.push_back(updated == arguments ? line : match[1].str() + " " + trim(updated));
      continue;
    }
    std::string override = wanted;
    if (!wanted.empty() && !previous.empty()) {
      output.push_back(std::string(kPreviousVideo) + previous);
      const auto options = previous.find(',');
      const auto end = previous.find(' ');
      if (options < end) override += previous.substr(options, end - options);
    }
    const auto active = wanted.empty() ? previous : override;
    output.push_back(match[1].str() + " " + trim(updated + " " + active));
    previous.clear();
  }
  if (!wanted.empty()) {
    if (!found_append) return false;
    output.push_back(std::string(kManagedVideo) + wanted);
  }
  result = wanted.empty() && !removed_override ? original : join_lines(output);
  return true;
}

std::string update_weston(const std::string& original, const std::string& connector,
                          const std::string& mode, std::optional<bool> force_on = std::nullopt) {
  const auto lines = split_lines(original);
  std::vector<std::string> output;
  bool found = false;
  bool changed = false;
  for (std::size_t first = 0; first < lines.size();) {
    const bool managed = lines[first] == kManagedOutput;
    const auto header = first + (managed ? 1 : 0);
    if (header >= lines.size() || trim(lines[header]) != "[output]") {
      output.push_back(lines[first++]);
      continue;
    }

    std::size_t end = header + 1;
    bool hdmi = false;
    while (end < lines.size() && trim(lines[end]).rfind("[", 0) != 0 &&
           lines[end] != kManagedOutput) {
      const auto line = trim(lines[end]);
      hdmi = hdmi || line == "name=" + connector ||
          (connector.empty() && (line == "name=HDMI-A-1" || line == "name=HDMI-A-2"));
      ++end;
    }
    if (!hdmi) {
      output.insert(output.end(), lines.begin() + first, lines.begin() + end);
      first = end;
      continue;
    }

    found = true;
    if (managed && mode.empty()) {
      changed = true;
      first = end;
      continue;
    }
    output.insert(output.end(), lines.begin() + first, lines.begin() + header + 1);
    bool has_mode = false;
    bool has_force_on = false;
    for (auto i = header + 1; i < end; ++i) {
      const auto line = trim(lines[i]);
      if (lines[i].rfind(kPreviousForceOn, 0) == 0) {
        changed = true;
        const auto previous = lines[i].substr(std::string(kPreviousForceOn).size());
        if (!force_on && !previous.empty()) output.push_back(previous);
        continue;
      }
      if (line.rfind("force-on=", 0) == 0) {
        const bool had_override = i > header + 1 && lines[i - 1].rfind(kPreviousForceOn, 0) == 0;
        if (force_on) {
          changed = true;
          if (!managed) output.push_back(had_override ? lines[i - 1] :
                                          std::string(kPreviousForceOn) + lines[i]);
          output.push_back(*force_on ? "force-on=true" : "force-on=false");
          has_force_on = true;
        } else if (!had_override) {
          output.push_back(lines[i]);
        }
        continue;
      }
      if (lines[i].rfind(kPreviousMode, 0) == 0) {
        changed = true;
        const auto previous = lines[i].substr(std::string(kPreviousMode).size());
        if (mode.empty() && !previous.empty()) output.push_back(previous);
      } else if (line.rfind("mode=", 0) == 0 && !mode.empty()) {
        changed = true;
        const bool already_managed = i > header + 1 &&
            lines[i - 1].rfind(kPreviousMode, 0) == 0;
        if (!managed) output.push_back(already_managed ? lines[i - 1] :
                                        std::string(kPreviousMode) + lines[i]);
        output.push_back("mode=" + mode);
        has_mode = true;
      } else if (!(line.rfind("mode=", 0) == 0 && i > header + 1 &&
                   lines[i - 1].rfind(kPreviousMode, 0) == 0)) {
        output.push_back(lines[i]);
      }
    }
    if (!mode.empty() && !has_mode) {
      changed = true;
      if (!managed) output.push_back(kPreviousMode);
      output.push_back("mode=" + mode);
    }
    if (force_on && !has_force_on) {
      changed = true;
      if (!managed) output.push_back(kPreviousForceOn);
      output.push_back(*force_on ? "force-on=true" : "force-on=false");
    }
    first = end;
  }
  if (!mode.empty() && !found) {
    changed = true;
    output.insert(output.end(), {kManagedOutput, "[output]", "name=" + connector,
                                  "mode=" + mode});
    if (force_on) output.push_back(*force_on ? "force-on=true" : "force-on=false");
  }
  return changed ? join_lines(output) : original;
}

}  // namespace

bool uses_nxp_display_settings(int platform_type) {
  return platform_type == X_PLATFORM_TYPE_ORQA ||
         platform_type == X_PLATFORM_TYPE_NXP_IMX8;
}

const char* nxp_forced_modeline(int width, int height, int refresh) {
  // CTA-861 timings supply the mode even when a disconnected sink supplies no EDID.
  static constexpr struct {
    int width, height, refresh;
    const char* line;
  } modes[] = {
      {1280, 720, 50,  "74.25 1280 1720 1760 1980 720 725 730 750 +hsync +vsync"},
      {1280, 720, 60,  "74.25 1280 1390 1430 1650 720 725 730 750 +hsync +vsync"},
      {1280, 720, 120, "148.50 1280 1390 1430 1650 720 725 730 750 +hsync +vsync"},
      {1920, 1080, 24, "74.25 1920 2558 2602 2750 1080 1084 1089 1125 +hsync +vsync"},
      {1920, 1080, 25, "74.25 1920 2448 2492 2640 1080 1084 1089 1125 +hsync +vsync"},
      {1920, 1080, 30, "74.25 1920 2008 2052 2200 1080 1084 1089 1125 +hsync +vsync"},
      {1920, 1080, 50, "148.50 1920 2448 2492 2640 1080 1084 1089 1125 +hsync +vsync"},
      {1920, 1080, 60, "148.50 1920 2008 2052 2200 1080 1084 1089 1125 +hsync +vsync"},
      {1920, 1080, 100, k1080p100},
  };
  for (const auto& mode : modes)
    if (mode.width == width && mode.height == height && mode.refresh == refresh)
      return mode.line;
  return nullptr;
}

bool apply_nxp_display(const SysutilConfig& config,
                       const std::filesystem::path& root, bool& changed) {
  const bool manual = config.display_force_mode.value_or(false);
  const auto weston = root / "etc/qopenhd-nxp/weston.ini";
  std::error_code error;
  if (!std::filesystem::exists(weston, error)) return !manual && !error;
  std::string before;
  if (!read_file(weston, before)) return false;
  const auto defaults = update_weston(before, {}, {});
  auto after = defaults;
  if (manual) {
    const int width = config.display_width.value_or(0);
    const int height = config.display_height.value_or(0);
    const int refresh = config.display_refresh_hz.value_or(0);
    if (width < 320 || width > 7680 || height < 240 || height > 4320 ||
        refresh < 20 || refresh > 240 ||
        config.display_connector.value_or("HDMI-A-1") != "HDMI-A-1")
      return false;
    const bool force = config.display_force_hotplug.value_or(false);
    const auto timing = force ? nxp_forced_modeline(width, height, refresh) : nullptr;
    if (force && !timing) return false;
    const auto mode = timing ? std::string(timing) : std::to_string(width) + "x" +
        std::to_string(height) + "@" + std::to_string(refresh);
    after = update_weston(defaults, "HDMI-A-1", mode, force);
  }
  if (after == before) return true;
  if (!atomic_write(weston, after)) return false;
  changed = true;
  return true;
}

bool apply_pi_1080p100_weston(const SysutilConfig& config,
                             const std::filesystem::path& root, bool& changed) {
  const auto path = root / "etc/qopenhd-rpi/weston.ini";
  std::error_code error;
  if (!std::filesystem::exists(path, error)) return !error;
  std::string before;
  if (!read_file(path, before)) return false;
  auto after = update_weston(before, {}, {});
  const auto connector = config.display_connector.value_or("HDMI-A-1");
  if (config.display_force_mode.value_or(false) &&
      config.display_width == 1920 && config.display_height == 1080 &&
      config.display_refresh_hz == 100 && (connector == "HDMI-A-1" || connector == "HDMI-A-2")) {
    const bool force = config.display_force_hotplug.value_or(true);
    after = update_weston(after, connector, force ? k1080p100 : "1920x1080@100", force);
  }
  if (after == before) return true;
  if (!atomic_write(path, after)) return false;
  changed = true;
  return true;
}

bool uses_rockchip_display_settings(int platform_type) {
  switch (platform_type) {
    case X_PLATFORM_TYPE_ROCKCHIP_RK3566_RADXA_ZERO3W:
    case X_PLATFORM_TYPE_RADXA_CM3_OCHIN:
    case X_PLATFORM_TYPE_ROCKCHIP_RK3566_RADXA_CM3:
    case X_PLATFORM_TYPE_ROCKCHIP_RK3568_RADXA_ROCK3:
    case X_PLATFORM_TYPE_ROCKCHIP_RK3566_RADXA_ROCK3C:
    case X_PLATFORM_TYPE_ROCKCHIP_RK3588_RADXA_ROCK5_A:
    case X_PLATFORM_TYPE_ROCKCHIP_RK3588_RADXA_ROCK5_B:
    case X_PLATFORM_TYPE_ROCKCHIP_RK3588_RADXA_CM5:
      return true;
    default:
      return false;
  }
}

bool apply_rockchip_display(const SysutilConfig& config,
                          const std::filesystem::path& root, bool& changed) {
  const bool manual = config.display_force_mode.value_or(false);
  const auto connector = config.display_connector.value_or("HDMI-A-1");
  std::string mode;
  std::string argument;
  std::optional<bool> force_weston;
  if (manual) {
    const int width = config.display_width.value_or(0);
    const int height = config.display_height.value_or(0);
    const int refresh = config.display_refresh_hz.value_or(0);
    if (width < 320 || width > 7680 || height < 240 || height > 4320 ||
        refresh < 20 || refresh > 240 ||
        (connector != "HDMI-A-1" && connector != "HDMI-A-2"))
      return false;
    const auto resolution = std::to_string(width) + "x" + std::to_string(height);
    const auto frequency = "@" + std::to_string(refresh);
    mode = resolution + frequency;
    const bool standard = (width == 1280 && height == 720 && (refresh == 50 || refresh == 60)) ||
        (width == 1920 && height == 1080 &&
         (refresh == 24 || refresh == 25 || refresh == 30 || refresh == 50 || refresh == 60 || refresh == 100));
    if (width == 1920 && height == 1080 && refresh == 100) {
      force_weston = config.display_force_hotplug.value_or(true);
      if (*force_weston) mode = k1080p100;
    }
    argument = "video=" + connector + ":" + resolution +
        (standard ? "" : "M") + frequency +
        (config.display_force_hotplug.value_or(true) ? "D" : "");
  }
  auto extlinux = root / "boot/extlinux/extlinux.conf";
  if (!std::filesystem::exists(extlinux))
    extlinux = root / "boot/extlinux/extlinux.txt";
  const auto weston = root / "etc/qopenhd-rockchip/weston.ini";
  std::string boot_before, boot_after, weston_before;
  const bool has_boot = read_file(extlinux, boot_before);
  const bool has_weston = read_file(weston, weston_before);
  std::string boot_defaults;
  if ((manual && !has_boot) ||
      (has_boot && (!update_extlinux(boot_before, {}, {}, boot_defaults) ||
                   !update_extlinux(boot_defaults, connector, argument, boot_after))))
    return false;
  const auto weston_defaults = update_weston(weston_before, {}, {});
  const auto weston_after = manual && has_weston
      ? update_weston(weston_defaults, connector, mode, force_weston) : weston_defaults;

  // Write the compositor choice first so a failure cannot leave an unmatched boot mode.
  if (weston_after != weston_before && !atomic_write(weston, weston_after)) return false;
  if (boot_after != boot_before && !atomic_write(extlinux, boot_after)) {
    if (weston_after != weston_before) (void)atomic_write(weston, weston_before);
    return false;
  }
  changed = changed || boot_before != boot_after || weston_before != weston_after;
  return true;
}

}  // namespace sysutil
