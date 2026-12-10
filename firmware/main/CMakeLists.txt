idf_component_register(
    SRCS "main.c" "pixel_city.c" "storage.c" "photo_jpeg.c" "storage_usage.c" "preferences.c" "power.c" "settings_web.c" "web_peer.c" "network.c" "portal.c" "portal_dns.c" "web_code.c" "quota_ble.c" "quota_protocol.c" "music.c" "rtttl.c"
         "firmware_update.c" "radio.c" "radio_favorites.c" "radio_view.c" "radio_catalog.c" "radio_cities.c" "meow_delivery.c" "meow_view.c" "fonts/passport_game.c" "fonts/passport_font.c"
         "fonts/passport_heading.c" "fonts/passport_caption.c" "fonts/passport_hardware.c" "fonts/passport_quota.c" "fonts/passport_numeric_40.c" "fonts/passport_radio.c"
    INCLUDE_DIRS "."
    REQUIRES bsp nvs_flash esp_partition esp_http_server esp_http_client esp_wifi esp_event esp_netif bt json esp_timer esp_pm esp_lcd app_update esp_app_format bootloader_support spi_flash esp_audio_codec mbedtls
    EMBED_TXTFILES "unlock.html"
    EMBED_FILES "art/pixel_city.rle"
)

# 保留被内联的静态函数定义，供栈预算门禁检查；链接时仍按函数节移除未引用代码。
target_compile_options(${COMPONENT_LIB} PRIVATE -fstack-usage -fkeep-static-functions)

idf_build_get_property(python PYTHON)
set(settings_gzip "${CMAKE_CURRENT_BINARY_DIR}/settings.html.gz")
add_custom_command(OUTPUT "${settings_gzip}"
    COMMAND "${python}" "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/compress_web.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/settings.html" "${settings_gzip}"
    DEPENDS "settings.html" "../../tools/compress_web.py"
    VERBATIM)
target_add_binary_data(${COMPONENT_LIB} "${settings_gzip}" BINARY RENAME_TO settings_html_gz)
