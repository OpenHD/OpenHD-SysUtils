#include "sysutil_config.h"
#include "sysutil_zero3w_display.h"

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

int main() {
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
  const auto apply = [&] { return sysutil::apply_zero3w_display(settings, fixture.root, changed); };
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
  return require(apply() && changed && read(fixture.weston) == no_output,
                 "Automatically added HDMI section was not removed") ? 0 : 1;
}
