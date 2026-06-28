idf_component_register(SRCS "Air_Purifier.c"
                    INCLUDE_DIRS "."
                    PRIV_REQUIRES esp_adc esp_driver_gpio nvs_flash esp_wifi esp_event esp_netif esp_http_client json mbedtls esp-tls
                    REQUIRES lcd_i2c pms7003 mq135)