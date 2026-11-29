#include "sysutil_zero3w_display.h"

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
constexpr const char* kPreviousVideo = "# OpenHD Zero 3W previous HDMI: ";
constexpr const char* kPreviousMode = "# OpenHD Zero 3W previous Weston mode: ";
constexpr const char* kManagedOutput = "# OpenHD Zero 3W HDMI output";
constexpr const char* kConnector = "HDMI-A-1";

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

bool update_extlinux(const std::string& original, const std::string& wanted,
                     std::string& result) {
  static const std::regex append(R"(^(\s*append)[ \t]+(.*)$)",
                                 std::regex::icase);
  static const std::regex hdmi(R"((^|[ \t]+)(video=HDMI-A-1:[^ \t\r]+))");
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
      if (managed || (!recovery_boot && !wanted.empty())) {
        updated.append(arguments, position, offset - position);
        position = end;
      }
      if (!managed && !recovery_boot && !wanted.empty()) {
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

std::string update_weston(const std::string& original, const std::string& mode) {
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
      hdmi = hdmi || trim(lines[end]) == std::string("name=") + kConnector;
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
    for (auto i = header + 1; i < end; ++i) {
      const auto line = trim(lines[i]);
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
    first = end;
  }
  if (!mode.empty() && !found) {
    changed = true;
    output.insert(output.end(), {kManagedOutput, "[output]", std::string("name=") + kConnector,
                                  "mode=" + mode});
  }
  return changed ? join_lines(output) : original;
}

}  // namespace

bool apply_zero3w_display(const SysutilConfig& config,
                          const std::filesystem::path& root, bool& changed) {
  const bool manual = config.display_force_mode.value_or(false);
  std::string mode;
  std::string argument;
  if (manual) {
    const int width = config.display_width.value_or(0);
    const int height = config.display_height.value_or(0);
    const int refresh = config.display_refresh_hz.value_or(0);
    if (width < 320 || width > 7680 || height < 240 || height > 4320 ||
        refresh < 20 || refresh > 240)
      return false;
    const auto resolution = std::to_string(width) + "x" + std::to_string(height);
    const auto frequency = "@" + std::to_string(refresh);
    mode = resolution + frequency;
    const bool standard = (width == 1280 && height == 720 && (refresh == 50 || refresh == 60)) ||
        (width == 1920 && height == 1080 &&
         (refresh == 24 || refresh == 25 || refresh == 30 || refresh == 50 || refresh == 60));
    argument = std::string("video=") + kConnector + ":" + resolution +
        (standard ? "" : "M") + frequency +
        (config.display_force_hotplug.value_or(true) ? "D" : "");
  }
  const auto extlinux = root / "boot/extlinux/extlinux.conf";
  const auto weston = root / "etc/qopenhd-rockchip/weston.ini";
  std::string boot_before, boot_after, weston_before;
  const bool has_boot = read_file(extlinux, boot_before);
  const bool has_weston = read_file(weston, weston_before);
  if ((manual && (!has_boot || !has_weston)) ||
      (has_boot && !update_extlinux(boot_before, argument, boot_after)))
    return false;
  const auto weston_after = update_weston(weston_before, mode);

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
