# Espressif esp_lcd_ili9341 v1.2.0, vendored with its original license.
# Supply version constants locally instead of requiring cmake_utilities solely
# for package-version metadata. The upstream C source and header are unchanged.
idf_component_register(SRCS "esp_lcd_ili9341.c"
                       INCLUDE_DIRS "include"
                       REQUIRES driver esp_lcd)
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    ESP_LCD_ILI9341_VER_MAJOR=1
    ESP_LCD_ILI9341_VER_MINOR=2
    ESP_LCD_ILI9341_VER_PATCH=0)
