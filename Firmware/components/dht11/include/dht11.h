#ifndef DHT11_H
#define DHT11_H

#include "driver/gpio.h"

enum {
    DHT11_OK = 0,
    DHT11_ERROR_TIMEOUT = -1,
    DHT11_ERROR_CHECKSUM = -2,
};

typedef struct {
    int status;
    float temperature; // Sửa thành float để lấy số thập phân
    float humidity;    // Sửa thành float
} dht11_data_t;

void dht11_init(gpio_num_t gpio_num);
dht11_data_t dht11_read(void); // Bỏ tham số vì đã lưu ở dht_gpio

#endif