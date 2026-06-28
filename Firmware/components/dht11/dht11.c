#include "dht11.h"
#include "rom/ets_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_log.h"

static gpio_num_t dht_gpio;
static int64_t last_read_time = -2000000;
static dht11_data_t last_data;

static int _waitOrTimeout(uint16_t microSecond, int level){
    int micros_ticks = 0;
    while(gpio_get_level(dht_gpio) == level){
        if(micros_ticks++ > microSecond){
            return DHT11_ERROR_TIMEOUT; 
        }
        ets_delay_us(1);
    }
    return micros_ticks;
}

static int _checkCRC(uint8_t data[]){
    // Tránh tràn bộ nhớ bằng cách ép kiểu chuẩn
    if(data[4] == ((data[0] + data[1] + data[2] + data[3]) & 0xFF)){
        return DHT11_OK;
    }
    return DHT11_ERROR_CHECKSUM;
}

static void _sendStartSignal(){
    gpio_set_direction(dht_gpio, GPIO_MODE_OUTPUT);
    gpio_set_level(dht_gpio, 0);
    // Dùng vTaskDelay thay vì ets_delay_us cho 20ms để tránh Watchdog Reset
    vTaskDelay(pdMS_TO_TICKS(20)); 
    
    gpio_set_level(dht_gpio, 1);
    ets_delay_us(30); 
    gpio_set_direction(dht_gpio, GPIO_MODE_INPUT);
}

static dht11_data_t _timeoutError(){
    dht11_data_t timeoutError = {DHT11_ERROR_TIMEOUT, -1.0, -1.0}; // Sửa đúng mã lỗi
    return timeoutError;
}

static dht11_data_t _checksumError(){
    dht11_data_t checksumError = {DHT11_ERROR_CHECKSUM, -1.0, -1.0};
    return checksumError;
}

void dht11_init(gpio_num_t gpio_num){
    dht_gpio = gpio_num;
    vTaskDelay(pdMS_TO_TICKS(1000)); // Đợi cảm biến ổn định 1s
}

dht11_data_t dht11_read(void){
    // Kiểm tra khoảng cách 2 lần đo (>= 2s)
    if(esp_timer_get_time() - last_read_time < 2000000){
        return last_data;
    }
    last_read_time = esp_timer_get_time();
    uint8_t data[5] = {0};

    _sendStartSignal();

    // VÙNG ƯU TIÊN: Tạm dừng ngắt để đo thời gian chính xác
    portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    portENTER_CRITICAL(&mux);

    if(_waitOrTimeout(80, 0) < 0 || _waitOrTimeout(80, 1) < 0){
        portEXIT_CRITICAL(&mux);
        return last_data = _timeoutError();
    }

    for(int i = 0; i < 40; i++){
        if(_waitOrTimeout(60, 0) == DHT11_ERROR_TIMEOUT){ // Đợi bit bắt đầu
            portEXIT_CRITICAL(&mux);
            return last_data = _timeoutError();
        }
        
        int high_ticks = _waitOrTimeout(100, 1); // Đo độ dài mức cao
        if(high_ticks == DHT11_ERROR_TIMEOUT){
            portEXIT_CRITICAL(&mux);
            return last_data = _timeoutError();
        }

        if(high_ticks > 35){ // Nếu xung cao dài hơn 35us (so với 26-28us) thì là bit 1
            data[i / 8] |= (1 << (7 - (i % 8)));
        }
    }
    
    portEXIT_CRITICAL(&mux); // Kết thúc vùng ưu tiên

    if(_checkCRC(data) == DHT11_OK){
        last_data.status = DHT11_OK;
        
        float temp = data[2] + (data[3] & 0x0F) * 0.1;
        if(data[3] & 0x80){ // Xử lý nhiệt độ âm
            temp = -temp;
        }
        last_data.temperature = temp;
        last_data.humidity = data[0] + data[1] * 0.1;
        
        return last_data;
    }
    else{
        return last_data = _checksumError();
    }
}