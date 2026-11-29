/******************************************************************************
 * OpenHD
 *
 * Licensed under the GNU General Public License (GPL) Version 3.
 *
 * This software is provided "as-is," without warranty of any kind, express or
 * implied, including but not limited to the warranties of merchantability,
 * fitness for a particular purpose, and non-infringement. For details, see the
 * full license in the LICENSE file provided with this source code.
 *
 * Non-Military Use Only:
 * This software and its associated components are explicitly intended for
 * civilian and non-military purposes. Use in any military or defense
 * applications is strictly prohibited unless explicitly and individually
 * licensed otherwise by the OpenHD Team.
 *
 * Contributors:
 * A full list of contributors can be found at the OpenHD GitHub repository:
 * https://github.com/OpenHD
 *
 * © OpenHD, All Rights Reserved.
 ******************************************************************************/

#include "sysutil_firstboot.h"

#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <unistd.h>

#include "platforms_generated.h"
#include "sysutil_camera.h"
#include "sysutil_config.h"
#include "sysutil_display.h"
#include "sysutil_part.h"
#include "sysutil_platform.h"
#include "sysutil_protocol.h"
#include "sysutil_drm_display.h"
#include "sysutil_status.h"

namespace sysutil {
namespace {

constexpr int kOrqaRekindleCameraType = 124;
constexpr const char* kOrqaRekindleResolution = "960x720@60";

// First boot runs before OpenHD owns the capture nodes. Explicit camera
// selections remain authoritative; an absent optional probe keeps the legacy
// default. Bound runtime for the systemd socket-readiness deadline.
void detect_orqa_cameras(SysutilConfig& config) {
  if (config.camera_type.has_value() && config.camera2_type.has_value()) return;
  if (::access("/usr/local/sbin/openhd-orqa-camera-probe", X_OK) != 0 ||
      ::access("/usr/bin/timeout", X_OK) != 0) return;
  FILE* pipe = ::popen(
      "/usr/bin/timeout 20 /usr/local/sbin/openhd-orqa-camera-probe --sysutils-config", "r");
  if (!pipe) return;
  std::string output;
  char buffer[512];
  while (::fgets(buffer, sizeof(buffer), pipe)) {
    if (output.size() < 4096) output += buffer;
  }
  if (::pclose(pipe) != 0) {
    std::cerr << "[sysutils][camera] ORQA signal probe unavailable; keeping configured defaults.\n";
    return;
  }
  const auto primary = extract_int_field(output, "camera_type");
  const auto secondary = extract_int_field(output, "camera2_type");
  if (!config.camera_type.has_value() && primary) {
    config.camera_type = primary;
    if (!config.camera_resolution_fps.has_value())
      config.camera_resolution_fps = extract_string_field(output, "camera_resolution_fps");
  }
  if (!config.camera2_type.has_value() && secondary) {
    config.camera2_type = secondary;
    if (!config.camera2_resolution_fps.has_value())
      config.camera2_resolution_fps = extract_string_field(output, "camera2_resolution_fps");
  }
  std::cerr << "[sysutils][camera] ORQA measured provisioning: " << output;
}

// Checks if a file exists without throwing.
bool file_exists(const std::string& path) {
  std::error_code ec;
  return std::filesystem::exists(path, ec);
}

// Detects if a symlink resolves to busybox.
bool is_symlink_to_busybox(const std::string& path) {
  std::error_code ec;
  if (!std::filesystem::is_symlink(path, ec) || ec) {
    return false;
  }
  const auto target = std::filesystem::read_symlink(path, ec);
  if (ec) {
    return false;
  }
  return target.filename() == "busybox";
}

// Determines whether systemctl or init.d should be used.
std::string detect_init_system() {
  if (file_exists("/run/systemd/system") ||
      file_exists("/bin/systemctl") ||
      file_exists("/usr/bin/systemctl")) {
    return "systemd";
  }
  if (file_exists("/etc/init.d")) {
    return "init.d";
  }
  return "unknown";
}

// Determines whether busybox or bash provides the default shell.
std::string detect_shell() {
  if (file_exists("/bin/busybox") && is_symlink_to_busybox("/bin/sh")) {
    return "busybox";
  }
  if (file_exists("/bin/bash") || file_exists("/usr/bin/bash")) {
    return "bash";
  }
  return "unknown";
}

}  // namespace

// Performs one-time detection and persists results.
FirstBootResult run_firstboot_tasks() {
  SysutilConfig config;
  const auto load_result = load_sysutil_config(config);
  if (load_result == ConfigLoadResult::Error) {
    return FirstBootResult::Failed;
  }

  const bool should_run =
      (load_result == ConfigLoadResult::NotFound) ||
      !config.firstboot.has_value() || *config.firstboot;
  if (!should_run) {
    if (uses_rockchip_display_settings(platform_info().platform_type) &&
        apply_display_config_if_needed()) {
      set_status("reboot", "Reboot initiated",
                 "Rebooting after applying HDMI settings.");
      if (std::system("reboot") == 0) return FirstBootResult::Rebooting;
      std::cerr << "Could not reboot after applying HDMI settings\n";
    }
    return FirstBootResult::Ready;
  }

  bool needs_reboot = false;
  const auto info = discover_platform_info();
  if (info.platform_type == X_PLATFORM_TYPE_ORQA) {
    detect_orqa_cameras(config);
    if (!config.camera_type.has_value()) {
      config.camera_type = kOrqaRekindleCameraType;
    }
    if (!config.camera_resolution_fps.has_value()) {
      config.camera_resolution_fps = kOrqaRekindleResolution;
    }
    if (!write_sysutil_config(config)) return FirstBootResult::Failed;
  }
  if (apply_camera_config_if_needed()) {
    needs_reboot = true;
  }
  if (!uses_nxp_display_settings(info.platform_type) && apply_display_config_if_needed()) {
    needs_reboot = true;
  }

  config.platform_type = info.platform_type;
  config.platform_name = info.platform_name;
  config.init_system = detect_init_system();
  config.shell = detect_shell();
  config.firstboot = false;
  if (!write_sysutil_config(config)) return FirstBootResult::Failed;

  if (needs_reboot) {
    set_status("reboot", "Reboot initiated",
               "Rebooting after first boot tasks.");
    if (std::system("reboot") == 0) return FirstBootResult::Rebooting;
    std::cerr << "Could not reboot after applying first-boot settings\n";
  }
  return FirstBootResult::Ready;
}

}  // namespace sysutil
