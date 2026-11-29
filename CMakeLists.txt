cmake_minimum_required(VERSION 3.10)
project(openhd_sys_utils VERSION 1.0.3 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
option(OPENHD_X20_PACKAGE "Include the X20-only runtime assets" OFF)
option(OPENHD_DEVOURER_RTL8812EU
    "Reserve RTL8812EU adapters for OpenHD's Devourer backend"
    ON)
if(NOT OPENHD_DEVOURER_RTL8812EU)
    message(FATAL_ERROR "All OpenHD targets require Devourer USB ownership")
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

set(PLATFORMS_JSON ${CMAKE_CURRENT_SOURCE_DIR}/misc/platforms.json)
set(GENERATED_PLATFORMS_HEADER ${CMAKE_CURRENT_BINARY_DIR}/platforms_generated.h)

# Determine host compiler
if(CMAKE_CROSSCOMPILING)
    # If cross-compiling, assume 'c++' is the host compiler if not specified via HOST_CXX.
    # Users can set HOST_CXX to point to their native compiler.
    if(DEFINED ENV{HOST_CXX})
        set(HOST_CXX_COMPILER $ENV{HOST_CXX})
    else()
        set(HOST_CXX_COMPILER "c++")
    endif()
else()
    # If native build, use the same compiler.
    set(HOST_CXX_COMPILER ${CMAKE_CXX_COMPILER})
endif()

# Handle extension
if(CMAKE_HOST_WIN32)
    set(HOST_EXE_SUFFIX ".exe")
else()
    set(HOST_EXE_SUFFIX "")
endif()

set(GEN_PLATFORMS_TOOL ${CMAKE_CURRENT_BINARY_DIR}/gen_platforms_tool${HOST_EXE_SUFFIX})

# Determine host compiler flags
if(MSVC)
    set(HOST_CXX_FLAGS "/std:c++17")
    set(HOST_CXX_OUT_FLAG "/Fe${GEN_PLATFORMS_TOOL}")
else()
    set(HOST_CXX_FLAGS "-std=c++17")
    set(HOST_CXX_OUT_FLAG "-o" "${GEN_PLATFORMS_TOOL}")
endif()

# Compile the generator tool on the fly using the host compiler.
# This avoids Python dependency and avoids cross-compilation issues for the tool itself.
add_custom_command(
    OUTPUT ${GENERATED_PLATFORMS_HEADER}
    COMMAND ${HOST_CXX_COMPILER} ${HOST_CXX_FLAGS} ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_platforms.cpp ${HOST_CXX_OUT_FLAG}
    COMMAND ${GEN_PLATFORMS_TOOL}
            --input ${PLATFORMS_JSON}
            --output ${GENERATED_PLATFORMS_HEADER}
    DEPENDS ${PLATFORMS_JSON} ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_platforms.cpp
    COMMENT "Generating platform definitions from JSON"
    VERBATIM
)

add_custom_target(generate_platforms DEPENDS ${GENERATED_PLATFORMS_HEADER})

add_executable(openhd_sys_utils
    src/openhd_sys_utils.cpp
    src/sysutil_debug.cpp
    src/sysutil_display.cpp
    src/sysutil_drm_display.cpp
    src/sysutil_firstboot.cpp
    src/sysutil_config.cpp
    src/sysutil_camera.cpp
    src/sysutil_hostname.cpp
    src/sysutil_led.cpp
    src/sysutil_led_model.cpp
    src/sysutil_lte.cpp
    src/sysutil_protocol.cpp
    src/sysutil_platform.cpp
    src/sysutil_serial.cpp
    src/sysutil_settings.cpp
    src/sysutil_provisioning.cpp
    src/sysutil_pico_usb.cpp
    src/sysutil_status.cpp
    src/sysutil_storage.cpp
    src/sysutil_update.cpp
    src/sysutil_part.cpp
    src/sysutil_video.cpp
    src/sysutil_wifi.cpp
    src/sysutil_usb_modeswitch.cpp
    src/sysutil_usb_power.cpp
    src/sysutil_devourer_usb.cpp
    ${GENERATED_PLATFORMS_HEADER}
)

add_dependencies(openhd_sys_utils generate_platforms)

target_include_directories(openhd_sys_utils PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/inc
    ${CMAKE_CURRENT_BINARY_DIR}
)

if(OPENHD_DEVOURER_RTL8812EU)
    target_compile_definitions(openhd_sys_utils PRIVATE OPENHD_DEVOURER_RTL8812EU=1)
    # These are package-owned policy files, not local administrator conffiles.
    # Apply the same ownership policy on every target, including X20.
    foreach(_policy openhd-devourer-eu.conf 70-openhd-devourer-eu.rules)
        configure_file(misc/${_policy} ${CMAKE_CURRENT_BINARY_DIR}/${_policy}
            @ONLY NEWLINE_STYLE UNIX)
    endforeach()
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/openhd-devourer-eu.conf
        DESTINATION /lib/modprobe.d)
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/70-openhd-devourer-eu.rules
        DESTINATION /lib/udev/rules.d)
endif()

if(OPENHD_X20_PACKAGE)
    target_compile_definitions(openhd_sys_utils PRIVATE
        OPENHD_X20_PACKAGE_BUILD=1
    )
endif()

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(openhd_sys_utils PRIVATE Threads::Threads)
add_executable(openhd_usb_power_recover tools/usb_power_recover.cpp src/sysutil_usb_power.cpp)
target_include_directories(openhd_usb_power_recover PRIVATE inc)
target_link_libraries(openhd_usb_power_recover PRIVATE Threads::Threads)
set_target_properties(openhd_usb_power_recover PROPERTIES OUTPUT_NAME openhd-usb-power-recover)
add_dependencies(openhd_sys_utils openhd_usb_power_recover)
install(TARGETS openhd_usb_power_recover RUNTIME DESTINATION /usr/local/sbin)

include(CTest)
if(BUILD_TESTING)
    add_executable(test_drm_display tests/test_drm_display.cpp src/sysutil_drm_display.cpp)
    add_dependencies(test_drm_display generate_platforms)
    target_include_directories(test_drm_display PRIVATE inc ${CMAKE_CURRENT_BINARY_DIR})
    add_test(NAME drm_display COMMAND test_drm_display)
    add_executable(test_startup_hold tests/test_startup_hold.cpp)
    target_include_directories(test_startup_hold PRIVATE inc)
    add_test(NAME startup_hold COMMAND test_startup_hold)
    add_executable(test_pico_defaults tests/test_pico_defaults.cpp)
    target_include_directories(test_pico_defaults PRIVATE inc)
    add_test(NAME pico_defaults COMMAND test_pico_defaults)
    add_executable(test_provisioning tests/test_provisioning.cpp src/sysutil_provisioning.cpp)
    target_include_directories(test_provisioning PRIVATE inc)
    add_test(NAME provisioning COMMAND test_provisioning)
    add_executable(test_led_controller tests/test_led_controller.cpp src/sysutil_led_model.cpp
        src/sysutil_status.cpp src/sysutil_protocol.cpp)
    add_dependencies(test_led_controller generate_platforms)
    target_include_directories(test_led_controller PRIVATE inc ${CMAKE_CURRENT_BINARY_DIR})
    target_link_libraries(test_led_controller PRIVATE Threads::Threads)
    add_test(NAME led_controller COMMAND test_led_controller)
    add_executable(test_devourer_usb_ownership
        tests/test_devourer_usb_ownership.cpp src/sysutil_devourer_usb.cpp)
    target_include_directories(test_devourer_usb_ownership PRIVATE inc)
    if(OPENHD_DEVOURER_RTL8812EU)
        target_compile_definitions(test_devourer_usb_ownership PRIVATE
            OPENHD_DEVOURER_RTL8812EU=1)
    endif()
    add_test(NAME devourer_usb_ownership COMMAND test_devourer_usb_ownership)
    add_executable(test_usb_power tests/test_usb_power.cpp src/sysutil_usb_power.cpp)
    target_include_directories(test_usb_power PRIVATE inc)
    target_link_libraries(test_usb_power PRIVATE Threads::Threads)
    add_test(NAME usb_power_recovery COMMAND test_usb_power)
endif()

if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND
    CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9.0)
    target_link_libraries(openhd_sys_utils PRIVATE stdc++fs)
    target_link_libraries(openhd_usb_power_recover PRIVATE stdc++fs)
    if(BUILD_TESTING)
        target_link_libraries(test_startup_hold PRIVATE stdc++fs)
        target_link_libraries(test_drm_display PRIVATE stdc++fs)
        target_link_libraries(test_led_controller PRIVATE stdc++fs)
        target_link_libraries(test_devourer_usb_ownership PRIVATE stdc++fs)
        target_link_libraries(test_usb_power PRIVATE stdc++fs)
    endif()
endif()

set(BUILD_VERSION_FILE ${CMAKE_CURRENT_BINARY_DIR}/build_version.txt)
set(GENERATED_VERSION_HEADER ${CMAKE_CURRENT_BINARY_DIR}/version_generated.h)

add_custom_target(update_build_version ALL
    COMMAND ${CMAKE_COMMAND}
            -DVERSION_FILE=${BUILD_VERSION_FILE}
            -DOUTPUT_HEADER=${GENERATED_VERSION_HEADER}
            -DBASE_VERSION=${PROJECT_VERSION}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/increment_build_version.cmake
    BYPRODUCTS ${BUILD_VERSION_FILE} ${GENERATED_VERSION_HEADER}
    COMMENT "Updating build version"
    VERBATIM
)

add_dependencies(openhd_sys_utils update_build_version)
target_sources(openhd_sys_utils PRIVATE ${GENERATED_VERSION_HEADER})

install(TARGETS openhd_sys_utils
    RUNTIME DESTINATION /usr/local/bin
)

configure_file(scripts/probe_orqa_cameras.py
    ${CMAKE_CURRENT_BINARY_DIR}/openhd-orqa-camera-probe
    @ONLY NEWLINE_STYLE UNIX)
install(PROGRAMS ${CMAKE_CURRENT_BINARY_DIR}/openhd-orqa-camera-probe
    DESTINATION /usr/local/sbin)

configure_file(sbin/openhd-silent-boot-setup
    ${CMAKE_CURRENT_BINARY_DIR}/openhd-silent-boot-setup
    @ONLY NEWLINE_STYLE UNIX)
install(
    PROGRAMS ${CMAKE_CURRENT_BINARY_DIR}/openhd-silent-boot-setup
    DESTINATION /usr/local/sbin
)

install(
    FILES ${CMAKE_CURRENT_SOURCE_DIR}/systemd/openhd-sys-utils.service
    DESTINATION /lib/systemd/system
)

install(
    FILES ${CMAKE_CURRENT_SOURCE_DIR}/misc/wifi_cards.json
    DESTINATION /usr/local/share/OpenHD/SysUtils
)

if(OPENHD_X20_PACKAGE)
    install(
        PROGRAMS ${CMAKE_CURRENT_SOURCE_DIR}/init.d/openhd-sys-utils
        DESTINATION /etc/init.d
    )

    install(
        PROGRAMS
            ${CMAKE_CURRENT_SOURCE_DIR}/old/x20/OpenHD_X20
            ${CMAKE_CURRENT_SOURCE_DIR}/old/x20/temperature_guardian
        DESTINATION /usr/local/bin/x20
    )

    install(
        DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/old/x20/runcam_v2
        DESTINATION /usr/local/bin/x20
        FILES_MATCHING
        PATTERN "*.sh"
        PERMISSIONS
            OWNER_READ OWNER_WRITE OWNER_EXECUTE
            GROUP_READ GROUP_EXECUTE
            WORLD_READ WORLD_EXECUTE
    )

    install(
        FILES ${CMAKE_CURRENT_SOURCE_DIR}/old/temperature_guardian.service
        DESTINATION /etc/systemd/system
    )
endif()

set(CPACK_GENERATOR "DEB")
set(CPACK_PACKAGE_NAME "openhd-sys-utils")
set(CPACK_PACKAGE_VENDOR "OpenHD")
set(CPACK_PACKAGE_CONTACT "OpenHD Team")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "OpenHD Team")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "OpenHD system utilities")
set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
set(CPACK_DEBIAN_PACKAGE_DEPENDS "init-system-helpers, dosfstools, util-linux, parted, wireguard-tools, curl")
if(NOT OPENHD_X20_PACKAGE)
    string(APPEND CPACK_DEBIAN_PACKAGE_DEPENDS ", usb-modeswitch")
endif()
if(OPENHD_X20_PACKAGE)
    string(APPEND CPACK_DEBIAN_PACKAGE_DEPENDS ", lsb-base")
endif()
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_CONTROL_STRICT_PERMISSION TRUE)
# Windows checkouts can use CRLF; Debian maintainer scripts require Unix shebangs.
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/packaging")
foreach(_maintainer_script postinst prerm postrm)
    configure_file("packaging/${_maintainer_script}"
        "${CMAKE_CURRENT_BINARY_DIR}/packaging/${_maintainer_script}"
        @ONLY NEWLINE_STYLE UNIX)
endforeach()
set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
    "${CMAKE_CURRENT_BINARY_DIR}/packaging/postinst;${CMAKE_CURRENT_BINARY_DIR}/packaging/prerm;${CMAKE_CURRENT_BINARY_DIR}/packaging/postrm"
)
set(CPACK_PROJECT_CONFIG_FILE ${CMAKE_CURRENT_BINARY_DIR}/cpack_project_config.cmake)
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/cpack_project_config.cmake.in
    ${CPACK_PROJECT_CONFIG_FILE}
    @ONLY
)
include(CPack)

# Keep storage mutation behind explicit user requests, never startup/polling.
include(CTest)
if(BUILD_TESTING)
    add_test(NAME storage_ownership
        COMMAND ${CMAKE_COMMAND} -DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_storage_ownership.cmake)
endif()
