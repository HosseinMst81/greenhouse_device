idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES
        esp_lcd
        esp_driver_gpio
        esp_driver_spi
        esp_lcd_ili9341
        esp_lcd_touch
        esp_lcd_touch_xpt2046
)
