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

#include "sysutil_settings.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <thread>
#include <vector>
#include <sys/stat.h>

#include "sysutil_atomic_file.h"
#include "sysutil_camera.h"
#include "sysutil_config.h"
#include "sysutil_debug.h"
#include "sysutil_display.h"
#include "sysutil_hostname.h"
#include "sysutil_lte.h"
#include "sysutil_platform.h"
#include "sysutil_pico_defaults.h"
#include "sysutil_protocol.h"
#include "sysutil_status.h"
#include "platforms_generated.h"

namespace sysutil {
namespace {

constexpr const char* kResetFile = "/Config/openhd/reset.txt";
constexpr const char* kAirFile = "/Config/openhd/air.txt";
constexpr const char* kGroundFile = "/Config/openhd/ground.txt";
constexpr const char* kRecordFile = "/Config/openhd/record.txt";
constexpr const char* kSettingsJson = "/Config/settings.json";
constexpr const char* kSettingsJsonSub = "/Config/openhd/settings.json";
constexpr const char* kInitialParameterSettings =
    "/usr/local/share/OpenHD/SysUtils/initial-parameter-settings.json";
constexpr const char* kQOpenHdSettings = "/root/.config/OpenHD/QOpenHD.conf";
constexpr const char* kFleetControlCredentials =
    "/root/.config/OpenHD/FleetControlCredentials.json";
constexpr bool kDefaultWifiEnableAutodetect = true;
constexpr const char* kDefaultNwEthernetCard = "RPI_ETHERNET_ONLY";
constexpr int kDefaultVideoPort = 5000;
constexpr int kDefaultTelemetryPort = 5600;
constexpr const char* kDefaultMicrohardUsername = "admin";

bool is_x20_platform() {
  return platform_info().platform_type == X_PLATFORM_TYPE_ALWINNER_X20;
}
constexpr const char* kDefaultMicrohardPassword = "qwertz1";
constexpr int kDefaultMicrohardVideoPort = 5910;
constexpr int kDefaultMicrohardTelemetryPort = 5920;
constexpr bool kRecordModeEnabled = false;
constexpr int kLegacyUsbCameraType = 1;
constexpr int kUsbGenericCameraType = 10;

bool file_exists(const char* path) {
  std::error_code ec;
  return std::filesystem::exists(path, ec);
}

std::string normalize_run_mode(std::string mode) {
  std::transform(mode.begin(), mode.end(), mode.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (mode == "record") {
    return kRecordModeEnabled ? mode : "air";
  }
  if (mode == "air" || mode == "ground") {
    return mode;
  }
  return "";
}

std::string json_escape(const std::string& input) {
  std::string out;
  out.reserve(input.size());
  for (char c : input) {
    switch (c) {
      case '\\':
        out += "\\\\";
        break;
      case '"':
        out += "\\\"";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        out += c;
        break;
    }
  }
  return out;
}

std::optional<int> read_int_file(const char* path) {
  std::ifstream file(path);
  if (!file) {
    return std::nullopt;
  }
  int value = 0;
  file >> value;
  if (!file) {
    return std::nullopt;
  }
  return value;
}

int normalize_camera_type(int value) {
  // ImageWriter historically emits "1" for USB. OpenHD expects USB generic as 10.
  if (value == kLegacyUsbCameraType) {
    return kUsbGenericCameraType;
  }
  return value;
}

bool set_qopenhd_mapbox_api_key(const std::string& token) {
  if (token.empty() || token.find_first_of("\r\n") != std::string::npos ||
      token.find('\0') != std::string::npos) {
    return false;
  }

  const std::filesystem::path settings_path(kQOpenHdSettings);
  std::error_code ec;
  std::filesystem::create_directories(settings_path.parent_path(), ec);
  if (ec) {
    return false;
  }

  std::vector<std::string> lines;
  {
    std::ifstream existing(settings_path);
    std::string line;
    while (std::getline(existing, line)) {
      if (!line.empty() && line.back() == '\r') {
        line.pop_back();
      }
      lines.push_back(line);
    }
  }

  bool in_general = false;
  bool found_general = false;
  bool replaced = false;
  std::size_t insert_at = lines.size();
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const auto& line = lines[i];
    if (line.size() >= 2 && line.front() == '[' && line.back() == ']') {
      if (in_general && insert_at == lines.size()) {
        insert_at = i;
      }
      in_general = line == "[General]";
      found_general = found_general || in_general;
      continue;
    }
    if (in_general && line.rfind("map_api_key=", 0) == 0) {
      lines[i] = "map_api_key=" + token;
      replaced = true;
      break;
    }
  }

  if (!replaced) {
    if (!found_general) {
      if (!lines.empty() && !lines.back().empty()) {
        lines.emplace_back();
      }
      lines.emplace_back("[General]");
      lines.emplace_back("map_api_key=" + token);
    } else {
      lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(insert_at),
                   "map_api_key=" + token);
    }
  }

  const auto temporary_path = settings_path.string() + ".tmp";
  std::ofstream output(temporary_path, std::ios::trunc);
  if (!output) {
    return false;
  }
  for (const auto& line : lines) {
    output << line << '\n';
  }
  output.close();
  if (!output) {
    std::filesystem::remove(temporary_path, ec);
    return false;
  }
  if (std::rename(temporary_path.c_str(), settings_path.string().c_str()) != 0) {
    std::filesystem::remove(temporary_path, ec);
    return false;
  }
  return true;
}

bool write_fleetcontrol_credentials(const std::string& username,
                                    const std::string& password) {
  if (username.empty() || password.empty()) {
    return false;
  }
  const std::filesystem::path credentials_path(kFleetControlCredentials);
  std::error_code ec;
  std::filesystem::create_directories(credentials_path.parent_path(), ec);
  if (ec) {
    return false;
  }
  const auto temporary_path = credentials_path.string() + ".tmp";
  std::ofstream output(temporary_path, std::ios::trunc);
  if (!output) {
    return false;
  }
  output << "{\n  \"username\": \"" << json_escape(username)
         << "\",\n  \"password\": \"" << json_escape(password) << "\"\n}\n";
  output.close();
  if (!output || ::chmod(temporary_path.c_str(), S_IRUSR | S_IWUSR) != 0 ||
      std::rename(temporary_path.c_str(), credentials_path.string().c_str()) != 0) {
    std::filesystem::remove(temporary_path, ec);
    return false;
  }
  return true;
}

}  // namespace

bool sync_settings_from_files() {
  SysutilConfig config;
  const auto load_result = load_sysutil_config(config);
  if (load_result == ConfigLoadResult::Error) {
    return false;
  }

  bool changed = false;
  std::vector<std::string> imported_files;
  std::optional<std::string> initial_parameters;
  std::optional<std::string> initial_role;

  // Check for settings.json (new format)
  std::string json_path;
  if (file_exists(kSettingsJson)) {
    json_path = kSettingsJson;
  } else if (file_exists(kSettingsJsonSub)) {
    json_path = kSettingsJsonSub;
  }

  if (!json_path.empty()) {
    if (std::ifstream file(json_path); file) {
      std::ostringstream buffer;
      buffer << file.rdbuf();
      if (file.bad() || buffer.bad()) return false;
      const std::string content = buffer.str();
      initial_parameters = extract_object_field(content, "parameter_defaults");

      // Parse camera fields (supports int or string)
      auto parse_camera_field = [&](const char* key, std::optional<int>& out) {
        if (auto cam_int = extract_int_field(content, key); cam_int) {
          out = normalize_camera_type(*cam_int);
          changed = true;
          return;
        }
        if (auto cam_str = extract_string_field(content, key); cam_str) {
          try {
            out = normalize_camera_type(std::stoi(*cam_str));
            changed = true;
          } catch (...) {
            // Invalid integer string
          }
        }
      };
      parse_camera_field("camera", config.camera_type);
      parse_camera_field("camera2", config.camera2_type);

      if (auto camera_resolution_fps =
              extract_string_field(content, "camera_resolution_fps");
          camera_resolution_fps.has_value()) {
        config.camera_resolution_fps = *camera_resolution_fps;
        changed = true;
      }
      if (auto camera2_resolution_fps =
              extract_string_field(content, "camera2_resolution_fps");
          camera2_resolution_fps.has_value()) {
        config.camera2_resolution_fps = *camera2_resolution_fps;
        changed = true;
      }
      if (auto camera2_ip_camera_address =
              extract_string_field(content, "camera2_ip_camera_address");
          camera2_ip_camera_address.has_value()) {
        config.camera2_ip_camera_address = *camera2_ip_camera_address;
        changed = true;
      }
      if (auto camera2_ip_camera_pipeline =
              extract_string_field(content, "camera2_ip_camera_pipeline");
          camera2_ip_camera_pipeline.has_value()) {
        config.camera2_ip_camera_pipeline = *camera2_ip_camera_pipeline;
        changed = true;
      }
      if (auto ip_camera_bitrate_mbits =
              extract_int_field(content, "ip_camera_bitrate_mbits");
          ip_camera_bitrate_mbits.has_value()) {
        config.ip_camera_bitrate_mbits = *ip_camera_bitrate_mbits;
        changed = true;
      }
      if (auto value = extract_bool_field(content, "display_force_mode"); value) {
        config.display_force_mode = *value;
        changed = true;
      }
      if (auto value = extract_bool_field(content, "display_force_hotplug"); value) {
        config.display_force_hotplug = *value;
        changed = true;
      }
      if (auto value = extract_int_field(content, "display_width"); value) {
        config.display_width = *value;
        changed = true;
      }
      if (auto value = extract_int_field(content, "display_height"); value) {
        config.display_height = *value;
        changed = true;
      }
      if (auto value = extract_int_field(content, "display_refresh_hz"); value) {
        config.display_refresh_hz = *value;
        changed = true;
      }
      if (auto value = extract_string_field(content, "display_connector"); value) {
        config.display_connector = *value;
        changed = true;
      }

      if (auto value = extract_string_field(content, "mapbox_api_key"); value) {
        if (!set_qopenhd_mapbox_api_key(*value)) {
          std::cerr << "Failed to import the Mapbox access token into QOpenHD settings."
                    << std::endl;
        }
      }

      const auto fleetcontrol_username =
          extract_string_field(content, "fleetcontrol_username");
      const auto fleetcontrol_password =
          extract_string_field(content, "fleetcontrol_password");
      if (fleetcontrol_username && fleetcontrol_password &&
          !write_fleetcontrol_credentials(*fleetcontrol_username,
                                          *fleetcontrol_password)) {
        std::cerr << "Failed to import FleetControl credentials for QOpenHD."
                  << std::endl;
      }

      // Parse role
      auto role = extract_string_field(content, "role");
      if (role) {
        const auto mode = normalize_run_mode(*role);
        if (!mode.empty()) {
          initial_role = mode;
          config.run_mode = mode;
          changed = true;
        }
      }

      if (auto disable_openhd =
              extract_bool_field(content, "disable_openhd_service");
          disable_openhd.has_value()) {
        config.disable_openhd_service = *disable_openhd;
        changed = true;
      }
      if (auto disable_ethernet_link =
              extract_bool_field(content, "disable_ethernet_link");
          disable_ethernet_link.has_value()) {
        config.disable_ethernet_link = *disable_ethernet_link;
        changed = true;
      }
      if (auto debug = extract_bool_field(content, "debug");
          debug.has_value()) {
        config.debug_enabled = *debug;
        changed = true;
      } else if (auto debug_enabled =
                     extract_bool_field(content, "debug_enabled");
                 debug_enabled.has_value()) {
        config.debug_enabled = *debug_enabled;
        changed = true;
      }

      // sbc field is currently ignored as platform detection handles it.
    } else {
      std::cerr << "Could not read boot settings from " << json_path << '\n';
      return false;
    }
    imported_files.push_back(json_path);
  }

  if (file_exists(kResetFile)) {
    config.reset_requested = true;
    imported_files.push_back(kResetFile);
    changed = true;
  }

  const bool has_record = file_exists(kRecordFile);
  const bool has_air = file_exists(kAirFile);
  const bool has_ground = file_exists(kGroundFile);
  if (has_record || has_air || has_ground) {
    if (has_record) {
      config.run_mode = kRecordModeEnabled ? "record" : "air";
    } else {
      config.run_mode = has_air && !has_ground ? "air" : "ground";
    }
    if (has_record) imported_files.push_back(kRecordFile);
    if (has_air) imported_files.push_back(kAirFile);
    if (has_ground) imported_files.push_back(kGroundFile);
    changed = true;
  }

  if (is_x20_platform() && config.run_mode.value_or("") != "air") {
    config.run_mode = "air";
    changed = true;
  }

  if (platform_info().platform_type == X_PLATFORM_TYPE_LUCKFOX_RV110X) {
    changed = apply_pico_defaults(config) || changed;
  }

  if (changed && !write_sysutil_config(config)) return false;

  // OpenHD registers its parameter owners after SysUtils is ready. Keep
  // the plan on disk so it also survives a first-boot camera overlay reboot.
  if (initial_parameters) {
    const std::filesystem::path path(kInitialParameterSettings);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    const auto role = initial_role.value_or(config.run_mode.value_or("ground"));
    const auto plan = "{\"role\":\"" + json_escape(role) +
                      "\",\"parameter_defaults\":" + *initial_parameters + "}\n";
    if (ec || !atomic_write(path, plan)) {
      std::cerr << "Could not persist the initial OpenHD parameter plan\n";
      return false;
    }
  }

  for (const auto& path : imported_files) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
    if (ec) {
      std::cerr << "Could not remove imported boot settings from " << path
                << ": " << ec.message() << '\n';
      return false;
    }
  }
  return true;
}

bool is_settings_request(const std::string& line) {
  auto type = extract_string_field(line, "type");
  return type.has_value() && *type == "sysutil.settings.request";
}

bool is_settings_update(const std::string& line) {
  auto type = extract_string_field(line, "type");
  return type.has_value() && *type == "sysutil.settings.update";
}

bool is_camera_setup_request(const std::string& line) {
  auto type = extract_string_field(line, "type");
  return type.has_value() && *type == "sysutil.camera.setup.request";
}

std::string build_settings_response() {
  SysutilConfig config;
  const auto load_result = load_sysutil_config(config);
  if (load_result == ConfigLoadResult::Error) {
    return "{\"type\":\"sysutil.settings.response\",\"ok\":false}\n";
  }

  const bool has_reset = config.reset_requested.has_value();
  const bool reset_requested = config.reset_requested.value_or(false);
  std::string run_mode = "ground";
  bool has_run_mode = true;
  if (config.run_mode.has_value()) {
    const auto configured_mode = normalize_run_mode(*config.run_mode);
    if (!configured_mode.empty()) {
      run_mode = configured_mode;
    }
  }
  if (is_x20_platform()) {
    run_mode = "air";
  }
  const bool has_camera_type = config.camera_type.has_value();
  const bool has_camera2_type = config.camera2_type.has_value();
  const bool has_camera_resolution_fps =
      config.camera_resolution_fps.has_value();
  const bool has_camera2_resolution_fps =
      config.camera2_resolution_fps.has_value();
  const bool has_camera2_ip_camera_address =
      config.camera2_ip_camera_address.has_value();
  const bool has_camera2_ip_camera_pipeline =
      config.camera2_ip_camera_pipeline.has_value();
  const bool has_ip_camera_bitrate_mbits =
      config.ip_camera_bitrate_mbits.has_value();
  const bool wifi_enable_autodetect =
      config.wifi_enable_autodetect.value_or(kDefaultWifiEnableAutodetect);
  const std::string wifi_wb_link_cards =
      config.wifi_wb_link_cards.value_or("");
  const std::string wifi_hotspot_card = config.wifi_hotspot_card.value_or("");
  const bool wifi_monitor_card_emulate =
      config.wifi_monitor_card_emulate.value_or(false);
  const bool wifi_force_no_link_but_hotspot =
      config.wifi_force_no_link_but_hotspot.value_or(false);
  const bool wifi_local_network_enable =
      config.wifi_local_network_enable.value_or(false);
  const std::string wifi_local_network_ssid =
      config.wifi_local_network_ssid.value_or("");
  const std::string wifi_local_network_password =
      config.wifi_local_network_password.value_or("");
  const std::string nw_ethernet_card =
      config.nw_ethernet_card.value_or(kDefaultNwEthernetCard);
  const std::string nw_manual_forwarding_ips =
      config.nw_manual_forwarding_ips.value_or("");
  const bool nw_forward_to_localhost_58xx =
      config.nw_forward_to_localhost_58xx.value_or(false);
  const std::string ground_unit_ip = config.ground_unit_ip.value_or("");
  const std::string air_unit_ip = config.air_unit_ip.value_or("");
  const int video_port = config.video_port.value_or(kDefaultVideoPort);
  const int telemetry_port = config.telemetry_port.value_or(kDefaultTelemetryPort);
  const bool disable_microhard_detection =
      config.disable_microhard_detection.value_or(false);
  const bool force_microhard = config.force_microhard.value_or(false);
  const std::string microhard_username =
      config.microhard_username.value_or(kDefaultMicrohardUsername);
  const std::string microhard_password =
      config.microhard_password.value_or(kDefaultMicrohardPassword);
  const std::string microhard_ip_air = config.microhard_ip_air.value_or("");
  const std::string microhard_ip_ground =
      config.microhard_ip_ground.value_or("");
  const std::string microhard_ip_range =
      config.microhard_ip_range.value_or("");
  const int microhard_video_port =
      config.microhard_video_port.value_or(kDefaultMicrohardVideoPort);
  const int microhard_telemetry_port =
      config.microhard_telemetry_port.value_or(kDefaultMicrohardTelemetryPort);
  const bool gen_enable_last_known_position =
      config.gen_enable_last_known_position.value_or(false);
  const int gen_rf_metrics_level = config.gen_rf_metrics_level.value_or(0);
  const bool disable_openhd_service =
      config.disable_openhd_service.value_or(false);
  const bool disable_ethernet_link = config.disable_ethernet_link.value_or(true);
  const bool display_force_mode = config.display_force_mode.value_or(false);
  const auto lte = lte_profile_status();

  std::ostringstream out;
  out << "{\"type\":\"sysutil.settings.response\",\"ok\":true"
      << ",\"has_reset\":" << (has_reset ? "true" : "false")
      << ",\"reset_requested\":" << (reset_requested ? "true" : "false")
      << ",\"has_camera_type\":" << (has_camera_type ? "true" : "false")
      << ",\"camera_type\":" << (has_camera_type ? *config.camera_type : 0)
      << ",\"has_camera2_type\":" << (has_camera2_type ? "true" : "false")
      << ",\"camera2_type\":" << (has_camera2_type ? *config.camera2_type : 0)
      << ",\"has_camera_resolution_fps\":"
      << (has_camera_resolution_fps ? "true" : "false")
      << ",\"camera_resolution_fps\":\""
      << json_escape(has_camera_resolution_fps
                         ? *config.camera_resolution_fps
                         : "")
      << "\""
      << ",\"has_camera2_resolution_fps\":"
      << (has_camera2_resolution_fps ? "true" : "false")
      << ",\"camera2_resolution_fps\":\""
      << json_escape(has_camera2_resolution_fps
                         ? *config.camera2_resolution_fps
                         : "")
      << "\""
      << ",\"has_camera2_ip_camera_address\":"
      << (has_camera2_ip_camera_address ? "true" : "false")
      << ",\"camera2_ip_camera_address\":\""
      << json_escape(has_camera2_ip_camera_address
                         ? *config.camera2_ip_camera_address
                         : "")
      << "\""
      << ",\"has_camera2_ip_camera_pipeline\":"
      << (has_camera2_ip_camera_pipeline ? "true" : "false")
      << ",\"camera2_ip_camera_pipeline\":\""
      << json_escape(has_camera2_ip_camera_pipeline
                         ? *config.camera2_ip_camera_pipeline
                         : "")
      << "\""
      << ",\"has_ip_camera_bitrate_mbits\":"
      << (has_ip_camera_bitrate_mbits ? "true" : "false")
      << ",\"ip_camera_bitrate_mbits\":"
      << (has_ip_camera_bitrate_mbits ? *config.ip_camera_bitrate_mbits : 0)
      << ",\"has_run_mode\":" << (has_run_mode ? "true" : "false")
      << ",\"run_mode\":\""
      << json_escape(has_run_mode ? run_mode : "ground") << "\""
      << ",\"run_mode_choices\":" << (is_x20_platform() ? "[\"air\"]" :
          kRecordModeEnabled ? "[\"air\",\"ground\",\"record\"]" : "[\"air\",\"ground\"]")
      << ",\"wifi_enable_autodetect\":"
      << (wifi_enable_autodetect ? "true" : "false")
      << ",\"wifi_wb_link_cards\":\"" << json_escape(wifi_wb_link_cards) << "\""
      << ",\"wifi_hotspot_card\":\"" << json_escape(wifi_hotspot_card) << "\""
      << ",\"wifi_monitor_card_emulate\":"
      << (wifi_monitor_card_emulate ? "true" : "false")
      << ",\"wifi_force_no_link_but_hotspot\":"
      << (wifi_force_no_link_but_hotspot ? "true" : "false")
      << ",\"wifi_local_network_enable\":"
      << (wifi_local_network_enable ? "true" : "false")
      << ",\"wifi_local_network_ssid\":\""
      << json_escape(wifi_local_network_ssid) << "\""
      << ",\"wifi_local_network_password\":\""
      << json_escape(wifi_local_network_password) << "\""
      << ",\"nw_ethernet_card\":\"" << json_escape(nw_ethernet_card) << "\""
      << ",\"nw_manual_forwarding_ips\":\""
      << json_escape(nw_manual_forwarding_ips) << "\""
      << ",\"nw_forward_to_localhost_58xx\":"
      << (nw_forward_to_localhost_58xx ? "true" : "false")
      << ",\"ground_unit_ip\":\"" << json_escape(ground_unit_ip) << "\""
      << ",\"disable_ethernet_link\":"
      << (disable_ethernet_link ? "true" : "false")
      << ",\"air_unit_ip\":\"" << json_escape(air_unit_ip) << "\""
      << ",\"video_port\":" << video_port
      << ",\"telemetry_port\":" << telemetry_port
      << ",\"lte_configured\":" << (lte.configured ? "true" : "false")
      << ",\"lte_active\":" << (lte.active ? "true" : "false")
      << ",\"lte_device_id\":\"" << json_escape(lte.device_id) << "\""
      << ",\"lte_fleetcontrol_address\":\""
      << json_escape(lte.fleetcontrol_address) << "\""
      << ",\"lte_interface\":\"" << json_escape(lte.interface_name) << "\""
      << ",\"lte_video_port\":" << lte.video_port
      << ",\"lte_video2_port\":" << lte.video2_port
      << ",\"lte_telemetry_port\":" << lte.telemetry_port
      << ",\"disable_microhard_detection\":"
      << (disable_microhard_detection ? "true" : "false")
      << ",\"force_microhard\":" << (force_microhard ? "true" : "false")
      << ",\"microhard_username\":\"" << json_escape(microhard_username) << "\""
      << ",\"microhard_password\":\"" << json_escape(microhard_password) << "\""
      << ",\"microhard_ip_air\":\"" << json_escape(microhard_ip_air) << "\""
      << ",\"microhard_ip_ground\":\"" << json_escape(microhard_ip_ground) << "\""
      << ",\"microhard_ip_range\":\"" << json_escape(microhard_ip_range) << "\""
      << ",\"microhard_video_port\":" << microhard_video_port
      << ",\"microhard_telemetry_port\":" << microhard_telemetry_port
      << ",\"gen_enable_last_known_position\":"
      << (gen_enable_last_known_position ? "true" : "false")
      << ",\"gen_rf_metrics_level\":" << gen_rf_metrics_level
      << ",\"disable_openhd_service\":"
      << (disable_openhd_service ? "true" : "false")
      << ",\"display_force_mode\":" << (display_force_mode ? "true" : "false")
      << ",\"display_width\":" << config.display_width.value_or(1920)
      << ",\"display_height\":" << config.display_height.value_or(1080)
      << ",\"display_refresh_hz\":" << config.display_refresh_hz.value_or(60)
      << ",\"display_connector\":\""
      << json_escape(config.display_connector.value_or("HDMI-A-1")) << "\"}\n";
  return out.str();
}

std::string handle_settings_update(const std::string& line) {
  SysutilConfig config;
  const auto load_result = load_sysutil_config(config);
  if (load_result == ConfigLoadResult::Error) {
    return "{\"type\":\"sysutil.settings.update.response\",\"ok\":false}\n";
  }

  // Explicit, acknowledged reset. Preserve board identity, boot infrastructure
  // and the selected unit role; all user configuration returns to defaults.
  if (extract_bool_field(line, "reset_defaults").value_or(false)) {
    SysutilConfig defaults;
    defaults.platform_type = config.platform_type;
    defaults.platform_name = config.platform_name;
    const auto role = extract_string_field(line, "run_mode");
    if (role && *role != "air" && *role != "ground")
      return "{\"type\":\"sysutil.settings.update.response\",\"ok\":false}\n";
    defaults.run_mode = role ? role : config.run_mode;
    defaults.init_system = config.init_system;
    defaults.shell = config.shell;
    defaults.firstboot = false;
    defaults.reset_requested = true;
    const bool ok = write_sysutil_config(defaults);
    return std::string("{\"type\":\"sysutil.settings.update.response\",\"reset_defaults_applied\":") +
        (ok ? "true" : "false") + ",\"ok\":" + (ok ? "true" : "false") + "}\n";
  }

  bool changed = false;
  bool hostname_related_change = false;
  bool debug_changed = false;
  if (auto reset_requested = extract_bool_field(line, "reset_requested");
      reset_requested.has_value()) {
    config.reset_requested = *reset_requested;
    changed = true;
  }

  if (auto camera_type = extract_int_field(line, "camera_type");
      camera_type.has_value()) {
    config.camera_type = normalize_camera_type(*camera_type);
    changed = true;
  }

  if (auto camera2_type = extract_int_field(line, "camera2_type");
      camera2_type.has_value()) {
    config.camera2_type = normalize_camera_type(*camera2_type);
    changed = true;
  }

  if (auto camera_resolution_fps =
          extract_string_field(line, "camera_resolution_fps");
      camera_resolution_fps.has_value()) {
    config.camera_resolution_fps = *camera_resolution_fps;
    changed = true;
  }

  if (auto camera2_resolution_fps =
          extract_string_field(line, "camera2_resolution_fps");
      camera2_resolution_fps.has_value()) {
    config.camera2_resolution_fps = *camera2_resolution_fps;
    changed = true;
  }
  if (auto value = extract_bool_field(line, "display_force_mode"); value) {
    config.display_force_mode = *value;
    changed = true;
  }
  if (auto value = extract_int_field(line, "display_width"); value) {
    config.display_width = *value;
    changed = true;
  }
  if (auto value = extract_int_field(line, "display_height"); value) {
    config.display_height = *value;
    changed = true;
  }
  if (auto value = extract_int_field(line, "display_refresh_hz"); value) {
    config.display_refresh_hz = *value;
    changed = true;
  }
  if (auto value = extract_string_field(line, "display_connector"); value) {
    config.display_connector = *value;
    changed = true;
  }

  if (auto run_mode_field = extract_string_field(line, "run_mode");
      run_mode_field.has_value()) {
    const auto normalized = normalize_run_mode(*run_mode_field);
    if (!normalized.empty()) {
      config.run_mode = normalized;
      changed = true;
      hostname_related_change = true;
    } else if (*run_mode_field == "unset" || *run_mode_field == "unknown") {
      config.run_mode = std::nullopt;
      changed = true;
      hostname_related_change = true;
    }
  }

  if (auto wifi_enable_autodetect =
          extract_bool_field(line, "wifi_enable_autodetect");
      wifi_enable_autodetect.has_value()) {
    config.wifi_enable_autodetect = *wifi_enable_autodetect;
    changed = true;
  }
  if (auto wifi_wb_link_cards =
          extract_string_field(line, "wifi_wb_link_cards");
      wifi_wb_link_cards.has_value()) {
    config.wifi_wb_link_cards = *wifi_wb_link_cards;
    changed = true;
  }
  if (auto wifi_hotspot_card = extract_string_field(line, "wifi_hotspot_card");
      wifi_hotspot_card.has_value()) {
    config.wifi_hotspot_card = *wifi_hotspot_card;
    changed = true;
  }
  if (auto wifi_monitor_card_emulate =
          extract_bool_field(line, "wifi_monitor_card_emulate");
      wifi_monitor_card_emulate.has_value()) {
    config.wifi_monitor_card_emulate = *wifi_monitor_card_emulate;
    changed = true;
  }
  if (auto wifi_force_no_link_but_hotspot =
          extract_bool_field(line, "wifi_force_no_link_but_hotspot");
      wifi_force_no_link_but_hotspot.has_value()) {
    config.wifi_force_no_link_but_hotspot = *wifi_force_no_link_but_hotspot;
    changed = true;
  }
  if (auto wifi_local_network_enable =
          extract_bool_field(line, "wifi_local_network_enable");
      wifi_local_network_enable.has_value()) {
    config.wifi_local_network_enable = *wifi_local_network_enable;
    changed = true;
  }
  if (auto wifi_local_network_ssid =
          extract_string_field(line, "wifi_local_network_ssid");
      wifi_local_network_ssid.has_value()) {
    config.wifi_local_network_ssid = *wifi_local_network_ssid;
    changed = true;
  }
  if (auto wifi_local_network_password =
          extract_string_field(line, "wifi_local_network_password");
      wifi_local_network_password.has_value()) {
    config.wifi_local_network_password = *wifi_local_network_password;
    changed = true;
  }
  if (auto nw_ethernet_card = extract_string_field(line, "nw_ethernet_card");
      nw_ethernet_card.has_value()) {
    config.nw_ethernet_card = *nw_ethernet_card;
    changed = true;
  }
  if (auto nw_manual_forwarding_ips =
          extract_string_field(line, "nw_manual_forwarding_ips");
      nw_manual_forwarding_ips.has_value()) {
    config.nw_manual_forwarding_ips = *nw_manual_forwarding_ips;
    changed = true;
  }
  if (auto nw_forward_to_localhost_58xx =
          extract_bool_field(line, "nw_forward_to_localhost_58xx");
      nw_forward_to_localhost_58xx.has_value()) {
    config.nw_forward_to_localhost_58xx = *nw_forward_to_localhost_58xx;
    changed = true;
  }
  if (auto ground_unit_ip = extract_string_field(line, "ground_unit_ip");
      ground_unit_ip.has_value()) {
    config.ground_unit_ip = *ground_unit_ip;
    changed = true;
  }
  if (auto air_unit_ip = extract_string_field(line, "air_unit_ip");
      air_unit_ip.has_value()) {
    config.air_unit_ip = *air_unit_ip;
    changed = true;
  }
  if (auto video_port = extract_int_field(line, "video_port");
      video_port.has_value()) {
    config.video_port = *video_port;
    changed = true;
  }
  if (auto telemetry_port = extract_int_field(line, "telemetry_port");
      telemetry_port.has_value()) {
    config.telemetry_port = *telemetry_port;
    changed = true;
  }
  if (auto disable_microhard_detection =
          extract_bool_field(line, "disable_microhard_detection");
      disable_microhard_detection.has_value()) {
    config.disable_microhard_detection = *disable_microhard_detection;
    changed = true;
  }
  if (auto force_microhard = extract_bool_field(line, "force_microhard");
      force_microhard.has_value()) {
    config.force_microhard = *force_microhard;
    changed = true;
  }
  if (auto microhard_username = extract_string_field(line, "microhard_username");
      microhard_username.has_value()) {
    config.microhard_username = *microhard_username;
    changed = true;
  }
  if (auto microhard_password = extract_string_field(line, "microhard_password");
      microhard_password.has_value()) {
    config.microhard_password = *microhard_password;
    changed = true;
  }
  if (auto microhard_ip_air = extract_string_field(line, "microhard_ip_air");
      microhard_ip_air.has_value()) {
    config.microhard_ip_air = *microhard_ip_air;
    changed = true;
  }
  if (auto microhard_ip_ground =
          extract_string_field(line, "microhard_ip_ground");
      microhard_ip_ground.has_value()) {
    config.microhard_ip_ground = *microhard_ip_ground;
    changed = true;
  }
  if (auto microhard_ip_range =
          extract_string_field(line, "microhard_ip_range");
      microhard_ip_range.has_value()) {
    config.microhard_ip_range = *microhard_ip_range;
    changed = true;
  }
  if (auto microhard_video_port =
          extract_int_field(line, "microhard_video_port");
      microhard_video_port.has_value()) {
    config.microhard_video_port = *microhard_video_port;
    changed = true;
  }
  if (auto microhard_telemetry_port =
          extract_int_field(line, "microhard_telemetry_port");
      microhard_telemetry_port.has_value()) {
    config.microhard_telemetry_port = *microhard_telemetry_port;
    changed = true;
  }
  if (auto gen_enable_last_known_position =
          extract_bool_field(line, "gen_enable_last_known_position");
      gen_enable_last_known_position.has_value()) {
    config.gen_enable_last_known_position = *gen_enable_last_known_position;
    changed = true;
  }
  if (auto gen_rf_metrics_level =
          extract_int_field(line, "gen_rf_metrics_level");
      gen_rf_metrics_level.has_value()) {
    config.gen_rf_metrics_level = *gen_rf_metrics_level;
    changed = true;
  }
  if (auto disable_ethernet_link =
          extract_bool_field(line, "disable_ethernet_link");
      disable_ethernet_link.has_value()) {
    config.disable_ethernet_link = *disable_ethernet_link;
    changed = true;
  }
  if (auto disable_openhd_service =
          extract_bool_field(line, "disable_openhd_service");
      disable_openhd_service.has_value()) {
    config.disable_openhd_service = *disable_openhd_service;
    changed = true;
  }
  if (auto debug = extract_bool_field(line, "debug"); debug.has_value()) {
    config.debug_enabled = *debug;
    changed = true;
    debug_changed = true;
  } else if (auto debug_enabled =
                 extract_bool_field(line, "debug_enabled");
             debug_enabled.has_value()) {
    config.debug_enabled = *debug_enabled;
    changed = true;
    debug_changed = true;
  }

  if (is_x20_platform() && config.run_mode.value_or("") != "air") {
    config.run_mode = "air";
    changed = true;
    hostname_related_change = true;
  }

  bool ok = true;
  if (changed) {
    ok = write_sysutil_config(config);
  }
  if (ok && debug_changed) {
    const bool restart_openhd =
        !config.disable_openhd_service.value_or(false);
    (void)apply_openhd_debug_marker(config.debug_enabled, restart_openhd);
  }
  if (ok && hostname_related_change) {
    apply_hostname_if_enabled();
  }

  std::ostringstream out;
  out << "{\"type\":\"sysutil.settings.update.response\",\"ok\":"
      << (ok ? "true" : "false") << "}\n";
  return out.str();
}

std::string handle_camera_setup_request(const std::string& line) {
  SysutilConfig config;
  const auto load_result = load_sysutil_config(config);
  if (load_result == ConfigLoadResult::Error) {
    return "{\"type\":\"sysutil.camera.setup.response\",\"ok\":false}\n";
  }

  auto camera_type = extract_int_field(line, "camera_type");
  if (!camera_type.has_value()) {
    return "{\"type\":\"sysutil.camera.setup.response\",\"ok\":false,\"message\":\"missing camera_type\"}\n";
  }

  const SysutilConfig previous = config;
  const int platform = platform_info().platform_type;
  if (platform == X_PLATFORM_TYPE_RADXA_CM3_OCHIN) {
    const auto secondary = extract_int_field(line, "camera2_type");
    if (!secondary) {
      return "{\"type\":\"sysutil.camera.setup.response\",\"ok\":false,\"message\":\"missing camera2_type\"}\n";
    }
    config.camera2_type = normalize_camera_type(*secondary);
  }
  config.camera_type = normalize_camera_type(*camera_type);
  if (!write_sysutil_config(config)) {
    return "{\"type\":\"sysutil.camera.setup.response\",\"ok\":false,\"message\":\"config write failed\"}\n";
  }

  set_status("camera_setup", "Camera setup requested",
             "Applying camera configuration.");
  if (platform == X_PLATFORM_TYPE_ROCKCHIP_RK3566_RADXA_ZERO3W ||
      platform == X_PLATFORM_TYPE_RADXA_CM3_OCHIN) {
    // OpenHD persists its camera selection and reboots after this response.
    if (!apply_camera_config_if_needed()) {
      (void)write_sysutil_config(previous);
      set_status("camera_setup", "Camera setup failed",
                 "Unable to apply camera configuration.", 2);
      return "{\"type\":\"sysutil.camera.setup.response\",\"ok\":false}\n";
    }
    (void)apply_display_config_if_needed();
    return "{\"type\":\"sysutil.camera.setup.response\",\"ok\":true,\"applied\":true}\n";
  }
  std::thread([]() {
    if (!apply_camera_config_if_needed()) {
      set_status("camera_setup", "Camera setup failed",
                 "Unable to apply camera configuration.", 2);
      return;
    }
    // Rockchip camera setup regenerates extlinux.conf. Reapply the managed
    // display argument afterwards so a camera change cannot undo it.
    (void)apply_display_config_if_needed();
    set_status("reboot", "Reboot initiated",
               "Rebooting after camera setup.");
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    std::system("reboot");
  }).detach();

  return "{\"type\":\"sysutil.camera.setup.response\",\"ok\":true,\"applied\":false,\"message\":\"queued\"}\n";
}

}  // namespace sysutil
