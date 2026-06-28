#ifndef _MQ135_H_
#define _MQ135_H_

#include <stdint.h>
#include "esp_err.h"
#include "esp_adc/adc_oneshot.h"

// Các hằng số mặc định cho MQ135 đo CO2
#define RL_VALUE                10.0f   // Điện trở tải trên mạch (thường là 10kOhm)
#define RO_CLEAN_AIR_FACTOR     3.6f    // Tỷ lệ Rs/Ro trong không khí sạch (theo Datasheet)
#define CO2_A                   116.6020682f
#define CO2_B                   -2.769034857f

// Khởi tạo cảm biến MQ135
// Truyền vào kênh ADC (ví dụ: ADC_CHANNEL_6 cho GPIO34)
esp_err_t mq135_init(adc_channel_t channel);

// Đọc giá trị PPM CO2
float mq135_get_ppm(void);

// Hiệu chuẩn cảm biến (tìm R0 trong không khí sạch) và tự động cập nhật
float mq135_calibrate(void);

// Đặt lại giá trị R0 thủ công (dùng khi bạn đọc R0 đã lưu từ thẻ nhớ/Flash)
void mq135_set_ro(float ro_value);

// Lấy giá trị R0 hiện tại
float mq135_get_ro(void);

#endif