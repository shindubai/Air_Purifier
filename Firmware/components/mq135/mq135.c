#include "mq135.h"
#include <math.h>
#include "esp_log.h"

static const char *TAG = "MQ135_LIB";

// Các biến toàn cục chỉ dùng nội bộ trong file này (nhờ từ khóa static)
static adc_oneshot_unit_handle_t adc1_handle = NULL;
static adc_channel_t current_adc_channel;
static float Ro = 36.10f; // Giá trị Ro mặc định ban đầu

// =================================================
// Đọc ADC trung bình (API mới)
// =================================================
static int mq135_read_adc(void)
{
    if (adc1_handle == NULL) {
        ESP_LOGE(TAG, "Lỗi: ADC chưa được khởi tạo!");
        return 0;
    }

    int adc_val = 0;
    int raw_val;
    for(int i = 0; i < 64; i++)
    {
        ESP_ERROR_CHECK(adc_oneshot_read(adc1_handle, current_adc_channel, &raw_val));
        adc_val += raw_val;
    }
    adc_val /= 64;
    return adc_val;
}

// =================================================
// Tính điện trở Rs
// =================================================
static float mq135_get_rs(int adc_raw)
{
    if(adc_raw <= 0) return -1;
    return RL_VALUE * ((4095.0f / (float)adc_raw) - 1.0f);
}

// =================================================
// Tính R0 để calibration
// =================================================
float mq135_calibrate(void)
{
    int adc_raw = mq135_read_adc();
    float rs = mq135_get_rs(adc_raw);
    float ro = rs / RO_CLEAN_AIR_FACTOR;
    Ro = ro; // Cập nhật luôn giá trị Ro mới vào hệ thống
    ESP_LOGI(TAG, "Hiệu chuẩn hoàn tất. Giá trị Ro mới: %.2f", Ro);
    return ro;
}

// =================================================
// Tính PPM CO2
// =================================================
float mq135_get_ppm(void)
{
    int adc_raw = mq135_read_adc();
    float rs = mq135_get_rs(adc_raw);

    if(rs < 0) return 0;

    float ratio = rs / Ro;
    float ppm = CO2_A * powf(ratio, CO2_B);
    return ppm;
}

// =================================================
// INIT (API mới)
// =================================================
esp_err_t mq135_init(adc_channel_t channel)
{
    current_adc_channel = channel;

    // 1. Khởi tạo ADC Unit 1
    adc_oneshot_unit_init_cfg_t init_config1 = {
        .unit_id = ADC_UNIT_1, 
    };
    
    esp_err_t err = adc_oneshot_new_unit(&init_config1, &adc1_handle);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        // ESP_ERR_INVALID_STATE nghĩa là Unit 1 đã được tạo ở chỗ khác rồi, bỏ qua lỗi này
        ESP_LOGE(TAG, "Khởi tạo ADC Unit thất bại!");
        return err;
    }

    // 2. Cấu hình Channel
    adc_oneshot_chan_cfg_t config = {
        .bitwidth = ADC_BITWIDTH_DEFAULT, 
        .atten = ADC_ATTEN_DB_12, // Dùng DB_12 cho ESP-IDF v5 (đo đến 3.3V)
    };
    err = adc_oneshot_config_channel(adc1_handle, current_adc_channel, &config);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Khởi tạo MQ135 trên ADC1 Channel %d thành công", channel);
    }
    return err;
}

// =================================================
// Hàm tiện ích
// =================================================
void mq135_set_ro(float ro_value) {
    Ro = ro_value;
    ESP_LOGI(TAG, "Đã set Ro bằng tay: %.2f", Ro);
}

float mq135_get_ro(void) {
    return Ro;
}