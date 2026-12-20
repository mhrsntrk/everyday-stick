file(GLOB_RECURSE SRCS *.c *.cpp)
idf_component_register(SRCS ${SRCS}
  INCLUDE_DIRS . ui core apps
  LDFRAGMENTS linker.lf
  REQUIRES M5Unified lvgl littlefs nvs_flash esp_wifi esp_netif esp_event esp_http_client esp_timer bt driver esp_driver_rmt app_update esp_https_ota lwip json esp-tls mbedtls)
idf_build_get_property(fw_ver PROJECT_VER)
target_compile_definitions(${COMPONENT_LIB} PRIVATE LV_LVGL_H_INCLUDE_SIMPLE=1 FW_PROJECT_VER="${fw_ver}")
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-unused-function -Wno-missing-field-initializers)
