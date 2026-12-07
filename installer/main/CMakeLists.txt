set(upstream "$ENV{PASSPORT_INSTALLER_ROOT}/recovery/main")
set(shared "${CMAKE_CURRENT_SOURCE_DIR}/../../shared/update")
idf_component_register(SRCS "self_update.c" "ota_download.c" "ota_manifest.c"
                           "${shared}/ota_request.c" "${shared}/ota_http.c" "${shared}/ota_format.c" "${upstream}/recovery_main.c" "${upstream}/wifi_install.c"
                           "${upstream}/install_layout.c" "mobile_display.c"
                       INCLUDE_DIRS "${upstream}" PRIV_INCLUDE_DIRS "${shared}"
                       REQUIRES display_min bt mbedtls nvs_flash spi_flash esp_wifi esp_netif
                                esp_http_client bootloader_support json esp_driver_gpio esp_adc app_update esp_timer esp_app_format)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=app_main" "-Wl,-u,xz_resident_capability")
set(font "${CMAKE_CURRENT_SOURCE_DIR}/../../assets/fonts/LXGWWenKai-Medium.ttf")
set(guide "${CMAKE_CURRENT_BINARY_DIR}/mobile_guide.h")
add_custom_command(OUTPUT "${guide}"
    COMMAND "${PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/make_guide.py" "${font}" "${guide}"
    DEPENDS "${font}" "${CMAKE_CURRENT_SOURCE_DIR}/make_guide.py" VERBATIM)
add_custom_target(mobile_guide DEPENDS "${guide}")
add_dependencies(${COMPONENT_LIB} mobile_guide)
target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
