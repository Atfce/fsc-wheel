idf_component_register(SRCS "can_task.c" "peripheral_task.c" "ui_task.c" "main.c" "lvgl_port.c" "drivers/led_chain.c" "drivers/lcd_st7789.c" "drivers/ft6236u_touch.c" "drivers/twai_can.c"
                       PRIV_REQUIRES spi_flash esp_driver_rmt esp_driver_gpio esp_driver_i2c esp_driver_spi esp_driver_twai esp_lcd esp_timer lvgl
                       INCLUDE_DIRS "." "drivers")
