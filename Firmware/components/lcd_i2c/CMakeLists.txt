idf_component_register(SRCS "lcd_i2c.c"
                       INCLUDE_DIRS "include"
                       REQUIRES driver esp_driver_i2c freertos)