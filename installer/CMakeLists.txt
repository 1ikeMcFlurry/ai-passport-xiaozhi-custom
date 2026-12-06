cmake_minimum_required(VERSION 3.16)
# Build the BLE/Wi-Fi installer used by community play 592;
# the optional self-update entry and Chinese LCD are local.
set(PASSPORT_INSTALLER_SOURCE "" CACHE PATH "Checkout of SHLcy/ai-passport-miniapp-installer")
get_filename_component(PASSPORT_INSTALLER_SOURCE "${PASSPORT_INSTALLER_SOURCE}" ABSOLUTE)
set(upstream_revision "127c56bc97b7ea85bf4bfd2b52ce4e2d80a30566")
execute_process(COMMAND git -C "${PASSPORT_INSTALLER_SOURCE}" rev-parse HEAD
                OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT revision STREQUAL upstream_revision)
    message(FATAL_ERROR "Set PASSPORT_INSTALLER_SOURCE to the installer checkout at ${upstream_revision}")
endif()
execute_process(COMMAND git -C "${PASSPORT_INSTALLER_SOURCE}" diff --quiet HEAD --
                recovery components/bsp RESULT_VARIABLE changed)
if(NOT changed EQUAL 0)
    message(FATAL_ERROR "The upstream installer and BSP must match the pinned checkout")
endif()
set(EXTRA_COMPONENT_DIRS "${PASSPORT_INSTALLER_SOURCE}/recovery/components/display_min")
set(ENV{PASSPORT_INSTALLER_ROOT} "${PASSPORT_INSTALLER_SOURCE}")
set(SDKCONFIG_DEFAULTS "${PASSPORT_INSTALLER_SOURCE}/recovery/sdkconfig.defaults;sdkconfig.defaults")
set(PROJECT_VER "2.1.0-installer.47")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(AI-Passport-Recovery)
