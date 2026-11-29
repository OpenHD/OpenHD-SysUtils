#include "sysutil_config.h"
#include "platforms_generated.h"
#include "sysutil_drm_display.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdlib.h>

namespace fs = std::filesystem;

class Fixture {
 public:
  Fixture() {
    char temporary[] = "/tmp/openhd-zero3w-display.XXXXXX";
    const auto* created = ::mkdtemp(temporary);
    if (!created) throw std::runtime_error("could not create test fixture");
    root = created;
    boot = root / "boot/extlinux/extlinux.conf";
    weston = root / "etc/qopenhd-rockchip/weston.ini";
    fs::create_directories(boot.parent_path());
    fs::create_directories(weston.parent_path());
  }
  ~Fixture() { fs::remove_all(root); }

  fs::path root, boot, weston;
};

bool require(bool condition, const char* message) {
  if (!condition) std::cerr << message << '\n';
  return condition;
}

std::string read(const fs::path& path) {
  std::ifstream file(path);
  return {std::istreambuf_iterator<char>(file), {}};
}

bool test_nxp_display() {
  Fixture fixture;
  const auto weston = fixture.root / "etc/qopenhd-nxp/weston.ini";
  fs::create_directories(weston.parent_path());
  const std::string defaults =
      "[core]\nidle-time=0\n[output]\nname=HDMI-A-1\nmode=preferred\nforce-on=false\n"
      "[output]\nname=DSI-1\nmode=off\n";
  const std::string vendor_boot = "  append root=/dev/mmcblk0p2 quiet\n";
  std::ofstream(weston) << defaults;
  std::ofstream(fixture.boot) << vendor_boot;
  sysutil::SysutilConfig config;
  config.display_force_mode = true;
  config.display_width = 1920;
  config.display_height = 1080;
  config.display_refresh_hz = 100;
  config.display_force_hotplug = true;
  bool changed = false;
  const auto apply = [&] { return sysutil::apply_nxp_display(config, fixture.root, changed); };
  if (!require(apply() && changed, "Force HDMI failed on the NXP image")) return false;
  const auto forced = read(weston);
  if (!require(forced.find("mode=297.00 1920 2448 2492 2640 1080 1084 1089 1125 +hsync +vsync") != std::string::npos &&
               forced.find("\nforce-on=true\n") != std::string::npos &&
               forced.find("name=DSI-1\nmode=off") != std::string::npos &&
               read(fixture.boot) == vendor_boot, "NXP forced timing or output isolation was incorrect"))
    return false;
  changed = false;
  if (!require(apply() && !changed && read(weston) == forced, "NXP application was not idempotent"))
    return false;
  config.display_width = 1024;
  if (!require(!apply() && !changed && read(weston) == forced,
               "An unsupported forced mode changed NXP Weston")) return false;
  config.display_force_hotplug = false;
  if (!require(apply() && changed && read(weston).find("\nmode=1024x1080@100\n") != std::string::npos &&
               read(weston).find("\nforce-on=false\n") != std::string::npos,
               "NXP Manual with EDID was not applied")) return false;
  config.display_force_mode = false;
  changed = false;
  return require(apply() && changed && read(weston) == defaults &&
                 read(fixture.boot) == vendor_boot, "NXP Automatic did not restore defaults");
}

bool test_pi_weston_1080p100() {
  Fixture fixture;
  const auto weston = fixture.root / "etc/qopenhd-rpi/weston.ini";
  fs::create_directories(weston.parent_path());
  const std::string defaults =
      "[output]\nname=HDMI-A-1\nmode=preferred\n\n[output]\nname=HDMI-A-2\nmode=off\n";
  std::ofstream(weston) << defaults;
  sysutil::SysutilConfig config;
  config.display_force_mode = true;
  config.display_width = 1920;
  config.display_height = 1080;
  config.display_refresh_hz = 100;
  config.display_connector = "HDMI-A-2";
  config.display_force_hotplug = false;
  bool changed = false;
  const auto apply = [&] { return sysutil::apply_pi_1080p100_weston(config, fixture.root, changed); };
  if (!require(apply() && changed &&
               read(weston).find("\nmode=1920x1080@100\n") != std::string::npos &&
               read(weston).find("\nforce-on=false\n") != std::string::npos &&
               read(weston).find("name=HDMI-A-1\nmode=preferred") != std::string::npos,
               "Pi Weston did not apply 1080p100 on the selected connector")) return false;
  config.display_force_mode = false;
  return require(apply() && read(weston) == defaults, "Pi Weston defaults were not restored");
}

int main() {
  if (!require(sysutil::uses_nxp_display_settings(sysutil::X_PLATFORM_TYPE_ORQA) &&
               sysutil::uses_nxp_display_settings(sysutil::X_PLATFORM_TYPE_NXP_IMX8) &&
               !sysutil::uses_nxp_display_settings(sysutil::X_PLATFORM_TYPE_RPI_5),
               "Incorrect NXP platform routing") || !test_nxp_display() || !test_pi_weston_1080p100()) return 1;
  for (const int platform : {sysutil::X_PLATFORM_TYPE_ROCKCHIP_RK3566_RADXA_ZERO3W,
                            sysutil::X_PLATFORM_TYPE_ROCKCHIP_RK3568_RADXA_ROCK3,
                            sysutil::X_PLATFORM_TYPE_ROCKCHIP_RK3566_RADXA_ROCK3C,
                            sysutil::X_PLATFORM_TYPE_ROCKCHIP_RK3566_RADXA_CM3,
                            sysutil::X_PLATFORM_TYPE_RADXA_CM3_OCHIN,
                            sysutil::X_PLATFORM_TYPE_ROCKCHIP_RK3588_RADXA_ROCK5_A,
                            sysutil::X_PLATFORM_TYPE_ROCKCHIP_RK3588_RADXA_ROCK5_B,
                            sysutil::X_PLATFORM_TYPE_ROCKCHIP_RK3588_RADXA_CM5})
    if (!require(sysutil::uses_rockchip_display_settings(platform), "Missing a Radxa platform")) return 1;
  if (!require(!sysutil::uses_rockchip_display_settings(sysutil::X_PLATFORM_TYPE_RPI_5),
               "Raspberry Pi was routed to the Rockchip handler")) return 1;
  Fixture fixture;
  const std::string boot =
      "default Linux\nlabel Linux\n  linux /boot/vmlinuz\n  fdtoverlays /boot/camera.dtbo\n"
      "  append root=PARTUUID=1234 ro rootwait video=DP-1:800x600@60 video=HDMI-A-1:640x480@60,rotate=90\n"
      "label single-user\n  append root=PARTUUID=1234 single\n"
      "label rescue\n  append -\n";
  const std::string weston =
      "[core]\nrepaint-window=4\n[output]\nname=HDMI-A-1\nmode=preferred\n"
      "transform=90\n\n[output]\nname=DP-1\nmode=preferred\n";
  std::ofstream(fixture.boot) << boot;
  std::ofstream(fixture.weston) << weston;
  sysutil::SysutilConfig settings;
  bool changed = false;
  const auto apply = [&] { return sysutil::apply_rockchip_display(settings, fixture.root, changed); };
  if (!require(apply() && !changed && read(fixture.boot) == boot && read(fixture.weston) == weston,
               "Automatic changed the image defaults")) return 1;

  settings.display_force_mode = true;
  settings.display_width = 1280;
  settings.display_height = 720;
  settings.display_refresh_hz = 60;
  settings.display_force_hotplug = true;
  const auto forced_arg = "video=HDMI-A-1:1280x720@60D,rotate=90";
  if (!require(apply() && changed, "Manual HDMI settings failed")) return 1;
  const auto manual_boot = read(fixture.boot);
  const auto manual_weston = read(fixture.weston);
  if (!require(manual_boot.find(std::string("video=DP-1:800x600@60 ") + forced_arg) != std::string::npos &&
               manual_boot.find("fdtoverlays /boot/camera.dtbo") != std::string::npos &&
               manual_boot.find("label single-user\n  append root=PARTUUID=1234 single\n") != std::string::npos &&
               manual_boot.find("label rescue\n  append -\n") != std::string::npos &&
               manual_weston.find("mode=1280x720@60\ntransform=90") != std::string::npos &&
               manual_weston.find("name=DP-1\nmode=preferred") != std::string::npos,
               "Manual settings changed a different output or boot option")) return 1;
  changed = false;
  if (!require(apply() && !changed && read(fixture.boot) == manual_boot &&
               read(fixture.weston) == manual_weston, "Repeated apply was not idempotent")) return 1;

  settings.display_width = 1024;
  settings.display_height = 600;
  settings.display_force_hotplug = false;
  if (!require(apply() && changed &&
               read(fixture.boot).find("video=HDMI-A-1:1024x600M@60,rotate=90") != std::string::npos &&
               read(fixture.boot).find(forced_arg) == std::string::npos &&
               read(fixture.weston).find("mode=1024x600@60") != std::string::npos,
               "Custom HDMI or explicit hotplug off was not applied")) return 1;
  settings.display_force_mode = false;
  changed = false;
  if (!require(apply() && changed && read(fixture.boot) == boot && read(fixture.weston) == weston,
               "Automatic did not restore the prior boot and Weston options")) return 1;

  const std::string no_output = "[core]\nrepaint-window=4\n";
  std::ofstream(fixture.weston) << no_output;
  settings.display_force_mode = true;
  changed = false;
  if (!require(apply() && changed && read(fixture.weston).find("name=HDMI-A-1") != std::string::npos,
               "Missing HDMI section was not added")) return 1;
  settings.display_force_mode = false;
  changed = false;
  if (!require(apply() && changed && read(fixture.weston) == no_output,
               "Automatically added HDMI section was not removed")) return 1;

  const auto dual_boot = boot.substr(0, boot.find(" video=HDMI-A-1:")) +
      " video=HDMI-A-1:640x480@60 video=HDMI-A-2:1920x1080@60\n";
  const auto dual_weston = weston + "\n[output]\nname=HDMI-A-2\nmode=preferred\n";
  std::ofstream(fixture.boot) << dual_boot;
  std::ofstream(fixture.weston) << dual_weston;
  settings.display_force_mode = true;
  settings.display_width = 1280;
  settings.display_height = 720;
  settings.display_force_hotplug = true;
  settings.display_connector = "HDMI-A-2";
  changed = false;
  if (!require(apply() && changed &&
               read(fixture.boot).find("video=HDMI-A-1:640x480@60 video=HDMI-A-2:1280x720@60D") != std::string::npos &&
               read(fixture.weston).find("name=HDMI-A-1\nmode=preferred") != std::string::npos &&
               read(fixture.weston).find("mode=1280x720@60") != std::string::npos,
               "Selected second ROCK 5 output was not applied independently")) return 1;
  settings.display_connector = "HDMI-A-1";
  changed = false;
  if (!require(apply() && changed &&
               read(fixture.boot).find("video=HDMI-A-2:1920x1080@60") != std::string::npos &&
               read(fixture.weston).find("name=HDMI-A-2\nmode=preferred") != std::string::npos,
               "Switching ports altered the previous connector defaults")) return 1;

  const auto extlinux_txt = fixture.boot.parent_path() / "extlinux.txt";
  fs::rename(fixture.boot, extlinux_txt);
  fs::remove(fixture.weston);
  settings.display_connector = "HDMI-A-2";
  changed = false;
  if (!require(apply() && changed && read(extlinux_txt).find("video=HDMI-A-2:1280x720@60D") != std::string::npos &&
               !fs::exists(fixture.weston), "Older extlinux layout could not be configured")) return 1;
  fs::rename(extlinux_txt, fixture.boot);
  std::ofstream(fixture.weston) << dual_weston;
  settings.display_width = 1920;
  settings.display_height = 1080;
  settings.display_refresh_hz = 100;
  changed = false;
  return require(apply() && changed && read(fixture.boot).find("video=HDMI-A-2:1920x1080@100D") != std::string::npos &&
                 read(fixture.weston).find("mode=297.00 1920 2448 2492 2640 1080 1084 1089 1125 +hsync +vsync") != std::string::npos,
                 "Rockchip did not apply 1080p100 to both extlinux and Weston") ? 0 : 1;
}
