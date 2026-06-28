idf_component_register(SRCS "pms7003.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_driver_uart esp_driver_gpio freertos)