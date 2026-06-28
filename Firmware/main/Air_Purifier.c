#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"  
#include "freertos/event_groups.h"
#include "freertos/timers.h"
#include "freertos/semphr.h"
#include "esp_adc/adc_oneshot.h"
#include "driver/gpio.h"
#include "driver/i2c.h"
#include "driver/ledc.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_netif_sntp.h"
#include "cJSON.h"
#include "pms7003.h"
#include "mq135.h"
#include "lcd_i2c.h"
#define WIFI_SSID "KZtech"
#define WIFI_PASS "88888888"
#define MAXIMUM_RETRY 5

static const char *TAG = "AIR_PURIFIER";
static const char *TAG_DEBUG = "DEBUG";
static EventGroupHandle_t wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1
static int retry_num = 0;

// ================== CẤU HÌNH PHẦN CỨNG CHI TIẾT ==================
#define BTN_MODE_IO         14   // Nút chuyển chế độ Auto/Manual
#define BTN_FAN1_IO         13   // Nút quạt mức 1
#define BTN_FAN2_IO         23   // Nút quạt mức 2
#define BTN_FAN3_IO         19   // Nút quạt mức 3
#define BTN_TIMER_IO        18   // Nút hẹn giờ 

#define ION_RELAY_PIN       33   // Relay đóng cắt Module Ion âm
#define FAN_PWM_IO          32   // Chân điều khiển xung Quạt hút (Thay từ 18 sang 32)

#define MQ135_ADC_CHANNEL   ADC_CHANNEL_6     // GPIO34 thuộc ADC1
#define ADC_ATTEN_USED      ADC_ATTEN_DB_12   

#define LED_RED 27
#define LED_GREEN 26
#define LED_BLUE 25
// CẤU HÌNH CHÂN I2C
#define I2C_MASTER_SDA_IO   21                
#define I2C_MASTER_SCL_IO   22                
#define LCD_I2C_ADDRESS     0x27
// ================== MÁY TRẠNG THÁI IoT ==================
typedef enum {
    MODE_MANUAL = 0,
    MODE_AUTO = 1
} operation_mode_t;

typedef enum {
    FAN_OFF = 0,
    FAN_LEVEL_1 = 180, // Tốc độ PWM Duty Cycle khớp dải Web JSON
    FAN_LEVEL_2 = 220,
    FAN_LEVEL_3 = 255
} fan_speed_t;

typedef struct {
    operation_mode_t operation_mode;
    fan_speed_t fan_level;
    bool ion_active;
    int timer_trigger;
} air_purifier_state_t;

typedef enum {
    EVT_MODE,
    EVT_FAN1,
    EVT_FAN2,
    EVT_FAN3,
    EVT_TIMER,
    EVT_FAN_OFF    // Tắt quạt trực tiếp từ Web (tránh nhầm với FAN_OFF=0 trong fan_speed_t)
} button_evt_t;

typedef struct {
    uint32_t pm1_0;
    uint32_t pm2_5;
    uint32_t pm10;
} pms_data_t;

// Biến global bảo vệ trạng thái lõi
static volatile air_purifier_state_t current_system_state = {
    .operation_mode = MODE_MANUAL,
    .fan_level = FAN_LEVEL_1,
    .ion_active = false,
    .timer_trigger = 0
};

static float global_co2 = 0.0f;
static pms_data_t global_pms = {0, 0, 0};

// Khai báo các Queue điều phối FreeRTOS
QueueHandle_t mq135_queue;
QueueHandle_t pms7003_queue;
QueueHandle_t button_queue;

// Phần mềm hẹn giờ ngầm
TimerHandle_t xShutdownTimer;

// Flag báo timer vừa hết giờ — xử lý push Firebase trong main_control_task
// (Không được gọi HTTP trực tiếp từ Timer Daemon Task)
static volatile bool g_timer_expired = false;

// Flag bảo vệ race condition: ESP32 đang push lên Firebase
// firebase_sub_task không được trigger sự kiện trong thời gian này
// Đồng thời bảo vệ cả hardware button lấn timer expired
static volatile bool g_push_in_progress = false;

// URL cấu hình phân tách 2 vùng Firebase Realtime Database
#define FIREBASE_BASE_URL    "https://air-purifier-a6832-default-rtdb.firebaseio.com/"
#define FIREBASE_CONTROL_URL "https://air-purifier-a6832-default-rtdb.firebaseio.com/control.json"
#define FIREBASE_SENS_URL    "https://air-purifier-a6832-default-rtdb.firebaseio.com/sensors.json"
#define FIREBASE_HIST_BASE   "https://air-purifier-a6832-default-rtdb.firebaseio.com/history/"
#define HISTORY_RETENTION_DAYS 7

// =================================================
// CẤU HÌNH NGOẠI VI PWM (QUẠT TẠI IO32)
// =================================================
void fan_pwm_init(void) {
    ledc_timer_config_t ledc_timer = {
        .speed_mode       = LEDC_LOW_SPEED_MODE,
        .timer_num        = LEDC_TIMER_0,
        .duty_resolution  = LEDC_TIMER_8_BIT,
        .freq_hz          = 25000, 
        .clk_cfg          = LEDC_AUTO_CLK
    };
    ledc_timer_config(&ledc_timer);

    ledc_channel_config_t ledc_channel = {
        .speed_mode     = LEDC_LOW_SPEED_MODE,
        .channel        = LEDC_CHANNEL_0,
        .timer_sel      = LEDC_TIMER_0,
        .intr_type      = LEDC_INTR_DISABLE,
        .gpio_num       = FAN_PWM_IO,         // Xuất xung chân IO32 mới
        .duty           = 0,
        .hpoint         = 0
    };
    ledc_channel_config(&ledc_channel);
}

void set_fan_speed(int level) {
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, level);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

// =================================================
// KẾT NỐI WIFI CHUẨN STATION
// =================================================
static void event_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data) {
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (retry_num < MAXIMUM_RETRY) {
            esp_wifi_connect();
            retry_num++;
            ESP_LOGW(TAG, "Đang thử kết nối lại Wi-Fi...");
        } else {
            xEventGroupSetBits(wifi_event_group, WIFI_FAIL_BIT);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
        ESP_LOGI(TAG, "Wi-Fi Connected! IP: " IPSTR, IP2STR(&event->ip_info.ip));
        retry_num = 0;
        xEventGroupSetBits(wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

void wifi_init_sta(void) {
    wifi_event_group = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &event_handler, NULL, NULL));

    wifi_config_t wifi_config = {
        .sta = {
            .ssid = WIFI_SSID,
            .password = WIFI_PASS,
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    xEventGroupWaitBits(wifi_event_group, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT, pdFALSE, pdFALSE, portMAX_DELAY);
}

// =================================================
// ĐỒNG BỘ THỜI GIAN THỰC QUA SNTP (ESP-IDF 5.x API)
// =================================================
void sntp_init_time(void) {
    ESP_LOGI(TAG, "Đang đồng bộ thời gian SNTP...");

    // Múi giờ Việt Nam UTC+7 — đặt TRƯỚC khi init để localtime_r trả đúng múi giờ
    setenv("TZ", "ICT-7", 1);
    tzset();

    // Khởi tạo SNTP theo API mới của ESP-IDF 5.x
    // Dùng macro 1 server để khớp CONFIG_LWIP_SNTP_MAX_SERVERS=1 (mặc định sdkconfig)
    // pool.ntp.org là round-robin pool, tự động phân tán nhiều server bên trong
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    esp_netif_sntp_init(&config);

    // Chờ đồng bộ tối đa 30 giây (mạng chậm vẫn đủ thời gian)
    esp_err_t ret = esp_netif_sntp_sync_wait(pdMS_TO_TICKS(30000));

    time_t now;
    struct tm timeinfo;
    time(&now);
    localtime_r(&now, &timeinfo);

    if (ret == ESP_OK && timeinfo.tm_year >= (2020 - 1900)) {
        ESP_LOGI(TAG, "Thời gian hiện tại: %04d-%02d-%02d %02d:%02d:%02d (UTC+7)",
                 timeinfo.tm_year + 1900, timeinfo.tm_mon + 1, timeinfo.tm_mday,
                 timeinfo.tm_hour, timeinfo.tm_min, timeinfo.tm_sec);
    } else {
        ESP_LOGW(TAG, "SNTP đồng bộ thất bại (err=%s) — lịch sử sẽ không được ghi!",
                 esp_err_to_name(ret));
    }
}

// =================================================
// ĐIỀU HƯỚNG DỮ LIỆU ĐỒNG BỘ MẠNG TỨC THỜI (PATCH)
// =================================================
void push_status_to_firebase(int op_mode, int fan_level, int timer_val) {
    g_push_in_progress = true; // Chặn firebase_sub_task trong khi HTTP đang chạy
    cJSON *root = cJSON_CreateObject();
    
    // Chuyển đổi trạng thái số nguyên nội bộ sang chuỗi ký tự theo chuẩn Web
    if (op_mode == MODE_AUTO) {
        cJSON_AddStringToObject(root, "mode", "auto");
    } else {
        cJSON_AddStringToObject(root, "mode", "manual");
    }
    
    cJSON_AddNumberToObject(root, "fan_level", fan_level);
    cJSON_AddNumberToObject(root, "timer", timer_val);

    char *post_data = cJSON_PrintUnformatted(root);
    ESP_LOGI(TAG_DEBUG, "Dữ liệu gửi lên Firebase: %s", post_data);
    esp_http_client_config_t config = {
        .url = FIREBASE_CONTROL_URL, 
        .method = HTTP_METHOD_PATCH,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, post_data, strlen(post_data));
    
    esp_err_t err = esp_http_client_perform(client);
    if(err == ESP_OK) {
        ESP_LOGI(TAG_DEBUG, "Đồng bộ trạng thái lên Firebase thành công!");
    } else {
        ESP_LOGE(TAG_DEBUG, "Lỗi khi đồng bộ trạng thái lên Firebase: %s", esp_err_to_name(err));
    }
    
    esp_http_client_cleanup(client);
    cJSON_free(post_data);
    cJSON_Delete(root);
    g_push_in_progress = false; // Cho phép firebase_sub_task hoạt động lại
}
// HTTP Event Handler nâng cấp: Khắc phục lỗi biến mất chuỗi thô khi Firebase gửi dạng Chunked
esp_err_t http_event_handler(esp_http_client_event_t *evt) {
    switch (evt->event_id) {
        case HTTP_EVENT_ON_DATA:
            if (evt->data_len > 0) {
                char *buffer = (char *)evt->user_data;
                int curr_len = strlen(buffer);
                if (curr_len + evt->data_len < 512) {
                    memcpy(buffer + curr_len, evt->data, evt->data_len);
                    buffer[curr_len + evt->data_len] = '\0'; // Ép kết thúc ký tự chuỗi an toàn
                }
            }
            break;
        default:
            break;
    }
    return ESP_OK;
}

// =================================================
// GHI LỊCH SỬ CẢM BIẾN THEO NGÀY (history/YYYYMMDD/<timestamp>)
// =================================================
void push_history_to_firebase(float pm25, float co2) {
    time_t now;
    time(&now);
    if (now < 1000000000L) {
        ESP_LOGW(TAG_DEBUG, "Bỏ qua push history: SNTP chưa đồng bộ");
        return;
    }

    struct tm timeinfo;
    localtime_r(&now, &timeinfo);

    // URL: /history/YYYYMMDD/<unix_timestamp>.json
    char url[220];
    snprintf(url, sizeof(url), "%s%04d%02d%02d/%ld.json",
             FIREBASE_HIST_BASE,
             timeinfo.tm_year + 1900, timeinfo.tm_mon + 1, timeinfo.tm_mday,
             (long)now);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "pm25", pm25);
    cJSON_AddNumberToObject(root, "co2",  co2);
    char *body = cJSON_PrintUnformatted(root);

    esp_http_client_config_t cfg = {
        .url               = url,
        .method            = HTTP_METHOD_PUT,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms        = 5000,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, body, strlen(body));
    esp_err_t err = esp_http_client_perform(client);
    if (err == ESP_OK) {
        ESP_LOGD(TAG_DEBUG, "History OK: %s", url);
    } else {
        ESP_LOGW(TAG_DEBUG, "History FAIL: %s", esp_err_to_name(err));
    }
    esp_http_client_cleanup(client);
    cJSON_free(body);
    cJSON_Delete(root);
}

// =================================================
// XÓA DỮ LIỆU LỊCH SỬ CŨ HƠN 7 NGÀY
// Mỗi ngày được lưu dưới /history/YYYYMMDD/ — xóa cả node ngày là đủ (1 request)
// =================================================
void cleanup_old_history(void) {
    time_t now;
    time(&now);
    if (now < 1000000000L) {
        ESP_LOGW(TAG, "cleanup_old_history: SNTP chưa sẵn sàng, bỏ qua");
        return;
    }

    ESP_LOGI(TAG, "Bắt đầu dọn lịch sử cũ hơn %d ngày...", HISTORY_RETENTION_DAYS);

    // Quét 30 ngày trở về trước để dọn sạch bất kỳ ngày cũ nào còn tồn tại
    for (int days_ago = HISTORY_RETENTION_DAYS + 1; days_ago <= HISTORY_RETENTION_DAYS + 30; days_ago++) {
        time_t old_time = now - ((time_t)days_ago * 24 * 3600);
        struct tm old_tm;
        localtime_r(&old_time, &old_tm);

        char url[200];
        snprintf(url, sizeof(url), "%s%04d%02d%02d.json",
                 FIREBASE_HIST_BASE,
                 old_tm.tm_year + 1900, old_tm.tm_mon + 1, old_tm.tm_mday);

        esp_http_client_config_t cfg = {
            .url               = url,
            .method            = HTTP_METHOD_DELETE,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .timeout_ms        = 5000,
        };
        esp_http_client_handle_t client = esp_http_client_init(&cfg);
        esp_err_t err = esp_http_client_perform(client);
        int status   = esp_http_client_get_status_code(client);
        if (err == ESP_OK && status == 200) {
            ESP_LOGI(TAG, "Đã xóa lịch sử ngày: %04d%02d%02d",
                     old_tm.tm_year + 1900, old_tm.tm_mon + 1, old_tm.tm_mday);
        }
        esp_http_client_cleanup(client);
        vTaskDelay(pdMS_TO_TICKS(300)); // Tránh spam Firebase
    }
    ESP_LOGI(TAG, "Dọn lịch sử cũ hoàn tất.");
}

// Task chạy cleanup 1 lần khi khởi động, sau đó lặp lại mỗi 24 giờ
void history_cleanup_task(void *pvParameters) {
    // Chờ WiFi kết nối và SNTP đồng bộ xong (SNTP cần vài giây)
    xEventGroupWaitBits(wifi_event_group, WIFI_CONNECTED_BIT, pdFALSE, pdFALSE, portMAX_DELAY);
    vTaskDelay(pdMS_TO_TICKS(15000)); // Nhường thời gian cho SNTP ổn định

    while (1) {
        cleanup_old_history();
        vTaskDelay(pdMS_TO_TICKS(24UL * 60UL * 60UL * 1000UL)); // 24 giờ
    }
}

// =================================================
// CÁC ĐỐI TƯỢNG VẬN HÀNH LUỒNG (FREE RTOS TASKS)
// =================================================
void mq135_task(void *pvParameters) {
    mq135_init(MQ135_ADC_CHANNEL);
    while (1) {
        float ppm = mq135_get_ppm();
        if (ppm > 0) {
            xQueueSend(mq135_queue, &ppm, pdMS_TO_TICKS(100));
        }
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}

void pms7003_task(void *pvParameters) {
    uart_config_t uart_config = UART_CONFIG_DEFAULT();
    if (pms7003_initUart(&uart_config) != ESP_OK) {
        vTaskDelete(NULL);
    }
    vTaskDelay(pdMS_TO_TICKS(3000));
    
    uint32_t pm1_0, pm2_5, pm10;
    while (1) {
        pms7003_readData(indoor, &pm1_0, &pm2_5, &pm10); 
        if (pm2_5 != PMS_ERROR_INVALID_VALUE) {
            pms_data_t pms_data = { .pm1_0 = pm1_0, .pm2_5 = pm2_5, .pm10 = pm10 };
            xQueueSend(pms7003_queue, &pms_data, pdMS_TO_TICKS(100));
        }
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}

void button_task(void *pvParameters) {
    // Mặt nạ bit-mask cấu hình 5 chân IO nút bấm mới của bạn
    uint64_t btn_mask = (1ULL << BTN_MODE_IO) | (1ULL << BTN_FAN1_IO) | 
                        (1ULL << BTN_FAN2_IO) | (1ULL << BTN_FAN3_IO) | (1ULL << BTN_TIMER_IO);
    gpio_config_t io_conf = {
        .intr_type = GPIO_INTR_DISABLE,
        .mode = GPIO_MODE_INPUT,
        .pin_bit_mask = btn_mask,
        .pull_up_en = 1
    };
    gpio_config(&io_conf);

    button_evt_t evt;
    while (1) {
        if (gpio_get_level(BTN_MODE_IO) == 0) { evt = EVT_MODE; xQueueSend(button_queue, &evt, 0); vTaskDelay(pdMS_TO_TICKS(300)); }
        if (gpio_get_level(BTN_FAN1_IO) == 0) { evt = EVT_FAN1; xQueueSend(button_queue, &evt, 0); vTaskDelay(pdMS_TO_TICKS(300)); }
        if (gpio_get_level(BTN_FAN2_IO) == 0) { evt = EVT_FAN2; xQueueSend(button_queue, &evt, 0); vTaskDelay(pdMS_TO_TICKS(300)); }
        if (gpio_get_level(BTN_FAN3_IO) == 0) { evt = EVT_FAN3; xQueueSend(button_queue, &evt, 0); vTaskDelay(pdMS_TO_TICKS(300)); }
        if (gpio_get_level(BTN_TIMER_IO) == 0) { evt = EVT_TIMER; xQueueSend(button_queue, &evt, 0); vTaskDelay(pdMS_TO_TICKS(300)); }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}
void firebase_sub_task(void *pvParameters) {
    xEventGroupWaitBits(wifi_event_group, WIFI_CONNECTED_BIT, pdFALSE, pdFALSE, portMAX_DELAY);
    char *response_buffer = malloc(512);
    
    while (1) {
        if (response_buffer == NULL) {
            ESP_LOGE(TAG_DEBUG, "Không thể cấp phát bộ nhớ cho response_buffer!");
            vTaskDelay(pdMS_TO_TICKS(2000)); 
            continue;
        }
        memset(response_buffer, 0, 512);

        esp_http_client_config_t config = {
            .url = FIREBASE_CONTROL_URL, // Đảm bảo URL này trỏ đến .../control.json
            .method = HTTP_METHOD_GET,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .event_handler = http_event_handler,
            .user_data = response_buffer,
            .timeout_ms = 4000,
        };
        esp_http_client_handle_t client = esp_http_client_init(&config);
        
        if (esp_http_client_perform(client) == ESP_OK) {
            if (esp_http_client_get_status_code(client) == 200 && strcmp(response_buffer, "null") != 0) {
                
                // Loại bỏ rác định dạng ở cuối chuỗi văn bản nhận về
                int len = strlen(response_buffer);
                while (len > 0 && (response_buffer[len - 1] == ' ' || response_buffer[len - 1] == '\n' || response_buffer[len - 1] == '\r')) {
                    response_buffer[len - 1] = '\0'; len--;
                }
                ESP_LOGI(TAG_DEBUG, "Dữ liệu nhận từ Firebase: %s", response_buffer);
                cJSON *json = cJSON_Parse(response_buffer);
                if (json) {
                    cJSON *mode_obj = cJSON_GetObjectItem(json, "mode");
                    cJSON *level_obj = cJSON_GetObjectItem(json, "fan_level");
                    cJSON *timer_obj = cJSON_GetObjectItem(json, "timer");
                    button_evt_t web_evt;

                    // 1. Đồng bộ lệnh đổi Mode (Chuỗi string "auto"/"manual") từ Web
                    if (mode_obj && cJSON_IsString(mode_obj) && !g_push_in_progress) {
                        int web_mode = (strcmp(mode_obj->valuestring, "auto") == 0) ? MODE_AUTO : MODE_MANUAL;
                        if (web_mode != current_system_state.operation_mode) {
                            web_evt = EVT_MODE; 
                            xQueueSend(button_queue, &web_evt, 0);
                        }
                    }
                    
                    // 2. Đồng bộ lệnh đổi 3 mức Quạt và Tắt quạt (Chỉ thực hiện khi ở MODE_MANUAL)
                    if (level_obj && cJSON_IsNumber(level_obj)
                        && (current_system_state.operation_mode == MODE_MANUAL)
                        && !g_push_in_progress) {      // Chặn khi push đang chạy
                        int wl = level_obj->valueint;
                        // Web ghi giá trị PWM thực tế (FAN_LEVEL_1=180, FAN_LEVEL_2=220, FAN_LEVEL_3=255)
                        // KHÔNG ghi logical level (1, 2, 3) → phải so sánh đúng với enum PWM
                        if (wl != current_system_state.fan_level) {
                            if (wl == FAN_OFF)      { web_evt = EVT_FAN_OFF; xQueueSend(button_queue, &web_evt, 0); }
                            else if (wl == FAN_LEVEL_1) { web_evt = EVT_FAN1; xQueueSend(button_queue, &web_evt, 0); }
                            else if (wl == FAN_LEVEL_2) { web_evt = EVT_FAN2; xQueueSend(button_queue, &web_evt, 0); }
                            else if (wl == FAN_LEVEL_3) { web_evt = EVT_FAN3; xQueueSend(button_queue, &web_evt, 0); }
                        }
                    }

                    // 3. Nhận giá trị Hẹn giờ đếm ngược từ Web (Web gửi xuống 15, 25, 30 hoặc 0 để hủy)
                    if (timer_obj && cJSON_IsNumber(timer_obj)) {
                        int web_timer = timer_obj->valueint;
                        // Guard 1: chỉ trigger khi web muốn BẬT timer (web_timer > 0)
                        // Guard 2: chặn trigger khi g_timer_expired = true
                        //   → timer vừa hết giờ, push timer:0 đang chạy (HTTP ~1-2s)
                        //   → Firebase chưa cập nhật kịp, vẫn trả về timer cũ
                        //   → KHÔNG trigger để tránh restart timer
                        // Guard 3: chặn trigger khi g_push_in_progress = true
                        //   → ESP32 đang PATCH lên Firebase (kể cả push timer:0 sau khi hết giờ)
                        //   → Firebase response vẫn là giá trị cũ → bỏ qua hoàn toàn
                        if (web_timer > 0 && web_timer != current_system_state.timer_trigger
                            && !g_timer_expired && !g_push_in_progress) {
                            web_evt = EVT_TIMER; 
                            xQueueSend(button_queue, &web_evt, 0);
                        }
                    }

                    cJSON_Delete(json);
                }
            }
        }
        esp_http_client_cleanup(client);
        vTaskDelay(pdMS_TO_TICKS(1500)); 
    }
    free(response_buffer);
}

int calculate_aqi_pm25(float pm25) {
    if (pm25 < 0) return 0;
    if (pm25 <= 25.0f) {
        return (int)(2.0f * pm25);
    } else if (pm25 <= 50.0f) {
        return (int)(((100.0f - 51.0f) / (50.0f - 25.0f)) * (pm25 - 25.0f) + 51.0f);
    } else if (pm25 <= 80.0f) {
        return (int)(((150.0f - 101.0f) / (80.0f - 50.0f)) * (pm25 - 50.0f) + 101.0f);
    } else if (pm25 <= 150.0f) {
        return (int)(((200.0f - 151.0f) / (150.0f - 80.0f)) * (pm25 - 80.0f) + 151.0f);
    } else if (pm25 <= 250.0f) {
        return (int)(((300.0f - 201.0f) / (250.0f - 150.0f)) * (pm25 - 150.0f) + 201.0f);
    } else if (pm25 <= 500.0f) {
        return (int)(((500.0f - 301.0f) / (500.0f - 250.0f)) * (pm25 - 250.0f) + 301.0f);
    } else {
        return 500;
    }
}
void led_hmi_task(void *pvParameters){
    // set LED mode output
    gpio_reset_pin(LED_RED);
    gpio_set_direction(LED_RED, GPIO_MODE_OUTPUT);
    gpio_reset_pin(LED_GREEN);
    gpio_set_direction(LED_GREEN, GPIO_MODE_OUTPUT);
    gpio_reset_pin(LED_BLUE);
    gpio_set_direction(LED_BLUE, GPIO_MODE_OUTPUT);
    // start loop
    while (1) {
        uint16_t current_aqi = calculate_aqi_pm25((float)global_pms.pm2_5);
        if (current_aqi <= 50) {
            gpio_set_level(LED_RED, 0);
            gpio_set_level(LED_GREEN, 1);
            gpio_set_level(LED_BLUE, 0);
        } else if (current_aqi <= 100) {
            gpio_set_level(LED_RED, 0);
            gpio_set_level(LED_GREEN, 0);
            gpio_set_level(LED_BLUE, 1);
        } else if (current_aqi <= 150) {
            gpio_set_level(LED_RED, 1);
            gpio_set_level(LED_GREEN, 0);
            gpio_set_level(LED_BLUE, 0);
        } else if (current_aqi <= 200) {
            gpio_set_level(LED_RED, 1);
            gpio_set_level(LED_GREEN, 1);
            gpio_set_level(LED_BLUE, 0);
        } else if (current_aqi <= 300) {
            gpio_set_level(LED_RED, 1);
            gpio_set_level(LED_GREEN, 0);
            gpio_set_level(LED_BLUE, 1);
        } else {
            gpio_set_level(LED_RED, 1);
            gpio_set_level(LED_GREEN, 1);
            gpio_set_level(LED_BLUE, 1);
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    
}
void sensor_task(void *pvParameters) {
    while (1) {
        float temp_mq = 0;
        while(xQueueReceive(mq135_queue, &temp_mq, 0) == pdPASS) { global_co2 = temp_mq; }
        
        pms_data_t temp_pms;
        while(xQueueReceive(pms7003_queue, &temp_pms, 0) == pdPASS) { global_pms = temp_pms; }

        // Đóng gói đẩy dữ liệu tinh gọn lên nhánh gốc /sensors.json
        int aqi = calculate_aqi_pm25((float)global_pms.pm2_5);
        cJSON *root = cJSON_CreateObject();
        cJSON_AddNumberToObject(root, "co2", global_co2);
        cJSON_AddNumberToObject(root, "pm25", global_pms.pm2_5);
        cJSON_AddNumberToObject(root, "aqi", aqi);
        
        char *post_data = cJSON_PrintUnformatted(root);
        ESP_LOGI(TAG_DEBUG, "Dữ liệu cảm biến gửi lên Firebase: %s", post_data);
        esp_http_client_config_t config = {
            .url = FIREBASE_SENS_URL, // Đảm bảo URL này trỏ đến .../sensors.json
            .method = HTTP_METHOD_PATCH,
            .crt_bundle_attach = esp_crt_bundle_attach,
        };
        esp_http_client_handle_t client = esp_http_client_init(&config);
        esp_http_client_set_header(client, "Content-Type", "application/json");
        esp_http_client_set_post_field(client, post_data, strlen(post_data));
        esp_http_client_perform(client);
        
        esp_http_client_cleanup(client);
        cJSON_free(post_data);
        cJSON_Delete(root);

        // Ghi thêm bản ghi lịch sử có timestamp vào nhánh /history/YYYYMMDD/
        push_history_to_firebase((float)global_pms.pm2_5, global_co2);

        vTaskDelay(pdMS_TO_TICKS(3000)); // Định kỳ 3 giây đẩy dữ liệu môi trường một lần
    }
}
void lcd_display_task(void *pvParameters) {
    // 1. Khởi tạo driver I2C và struct LCD theo thư viện mới
    lcd_i2c_t my_lcd = {
        .i2caddr = LCD_I2C_ADDRESS,  // 0x27
        .i2cchan = 0,                // I2C_NUM_0
    };

    // 2. Khởi tạo phần cứng I2C (cấu hình chân SDA/SCL và cài driver)
    if (LCD_i2cInit(I2C_MASTER_SDA_IO, I2C_MASTER_SCL_IO, 0) != ESP_OK) {
        ESP_LOGE("LCD_SYSTEM", "Khởi tạo I2C thất bại! Kiểm tra lại dây nối.");
        vTaskDelete(NULL);
    }

    // 3. Khởi tạo LCD (gửi lệnh init 4-bit mode)
    begin(&my_lcd);
    ESP_LOGI("LCD_SYSTEM", "Khởi tạo LCD 2004 I2C thành công!");

    backlight(&my_lcd);  // Bật đèn nền LCD
    clear(&my_lcd);      // Xóa sạch màn hình

    char string_buffer[64]; // Bộ đệm lớn hơn để tránh cảnh báo cắt chuỗi từ trình biên dịch

    while (1) {
        // HÀNG 1: Trạng thái chế độ Auto / Manual
        setCursor(&my_lcd, 0, 0);
        snprintf(string_buffer, sizeof(string_buffer), "MODE: %-14s",
                 current_system_state.operation_mode == MODE_AUTO ? "AUTO" : "MANUAL");
        print(&my_lcd, string_buffer);

        // HÀNG 2: Chỉ số AQI kèm đánh giá
        int current_aqi = calculate_aqi_pm25((float)global_pms.pm2_5);
        const char *eval = "TOT";
        if (current_aqi <= 50) eval = "TOT";
        else if (current_aqi <= 100) eval = "TRUNG BINH";
        else if (current_aqi <= 150) eval = "KEM";
        else if (current_aqi <= 200) eval = "XAU";
        else if (current_aqi <= 300) eval = "RAT XAU";
        else eval = "NGUY HAI";

        setCursor(&my_lcd, 0, 1);
        snprintf(string_buffer, sizeof(string_buffer), "AQI:%-3d - %-10s",
                 current_aqi, eval);
        print(&my_lcd, string_buffer);

        // HÀNG 3: Thông số PM2.5 và CO2
        setCursor(&my_lcd, 0, 2);
        snprintf(string_buffer, sizeof(string_buffer), "PM2.5:%-3lu CO2:%-5.1f",
                 global_pms.pm2_5, global_co2);
        print(&my_lcd, string_buffer);

        // HÀNG 4: Hiển thị mức quạt và timer
        setCursor(&my_lcd, 0, 3);
        if (current_system_state.timer_trigger > 0) {
            snprintf(string_buffer, sizeof(string_buffer), "FAN:%-3d   TIMER:%-2ds ",
                     (int)current_system_state.fan_level, current_system_state.timer_trigger);
        } else {
            snprintf(string_buffer, sizeof(string_buffer), "FAN:%-3d   TIMER:OFF ",
                     (int)current_system_state.fan_level);
        }
        print(&my_lcd, string_buffer);

        vTaskDelay(pdMS_TO_TICKS(500)); // Làm tươi giao diện LCD sau mỗi 0.5 giây
    }
}

// =================================================
// LÕI XỬ LÝ TRUNG TÂM (MAIN CONTROL CORE ENGINE)
// =================================================
void main_control_task(void *pvParameters) {
    button_evt_t evt;
    while (1) {
        bool need_sync = false; 

        if (xQueueReceive(button_queue, &evt, pdMS_TO_TICKS(50)) == pdPASS) {
            switch (evt) {
                case EVT_MODE:
                    current_system_state.operation_mode = (current_system_state.operation_mode == MODE_MANUAL) ? MODE_AUTO : MODE_MANUAL;
                    ESP_LOGI("CONTROL", "Chuyển chế độ máy -> %s", current_system_state.operation_mode == MODE_AUTO ? "AUTO" : "MANUAL");
                    need_sync = true;
                    break;
                    
                case EVT_FAN1:
                    if (current_system_state.operation_mode == MODE_MANUAL) {
                        // [LOGIC MỚI]: Nếu đang ở số 1 sẵn mà bấm tiếp số 1 -> TẮT QUẠT hoàn toàn
                        if (current_system_state.fan_level == FAN_LEVEL_1) {
                            current_system_state.fan_level = FAN_OFF;
                            ESP_LOGW("CONTROL", "Nút 1 bấm lần 2 -> Tắt quạt");
                        } else {
                            current_system_state.fan_level = FAN_LEVEL_1;
                            ESP_LOGI("CONTROL", "Bật quạt mức 1");
                        }
                        need_sync = true;
                    }
                    break;
                    
                case EVT_FAN2:
                    if (current_system_state.operation_mode == MODE_MANUAL) {
                        // [LOGIC MỚI]: Nếu đang ở số 2 sẵn mà bấm tiếp số 2 -> TẮT QUẠT
                        if (current_system_state.fan_level == FAN_LEVEL_2) {
                            current_system_state.fan_level = FAN_OFF;
                            ESP_LOGW("CONTROL", "Nút 2 bấm lần 2 -> Tắt quạt");
                        } else {
                            current_system_state.fan_level = FAN_LEVEL_2;
                            ESP_LOGI("CONTROL", "Bật quạt mức 2");
                        }
                        need_sync = true;
                    }
                    break;
                    
                case EVT_FAN3:
                    if (current_system_state.operation_mode == MODE_MANUAL) {
                        // [LOGIC MỚI]: Nếu đang ở số 3 sẵn mà bấm tiếp số 3 -> TẮT QUẠT
                        if (current_system_state.fan_level == FAN_LEVEL_3) {
                            current_system_state.fan_level = FAN_OFF;
                            ESP_LOGW("CONTROL", "Nút 3 bấm lần 2 -> Tắt quạt");
                        } else {
                            current_system_state.fan_level = FAN_LEVEL_3;
                            ESP_LOGI("CONTROL", "Bật quạt mức 3");
                        }
                        need_sync = true;
                    }
                    break;
                    
                case EVT_FAN_OFF:
                    // Lệnh tắt quạt trực tiếp từ Web (không dùng toggle như nút vật lý)
                    if (current_system_state.operation_mode == MODE_MANUAL) {
                        current_system_state.fan_level = FAN_OFF;
                        ESP_LOGW("CONTROL", "Web lệnh tắt quạt -> FAN OFF");
                        need_sync = true;
                    }
                    break;

                case EVT_TIMER:
                    // [LOGIC LŨY TIẾN MỚI]: Nhảy nấc thời gian 15s -> 25s -> 30s -> Hủy
                    if (current_system_state.timer_trigger == 0) {
                        current_system_state.timer_trigger = 15;
                        ESP_LOGE("TIMER_CTL", "Hẹn giờ nấc 1: Tự ngắt sau 15 giây!");
                        xTimerChangePeriod(xShutdownTimer, pdMS_TO_TICKS(15000), 0); // Đổi chu kỳ đếm về 15 giây
                        xTimerStart(xShutdownTimer, 0);
                    } 
                    else if (current_system_state.timer_trigger == 15) {
                        current_system_state.timer_trigger = 25;
                        ESP_LOGE("TIMER_CTL", "Hẹn giờ nấc 2: Tự ngắt sau 25 giây!");
                        xTimerChangePeriod(xShutdownTimer, pdMS_TO_TICKS(25000), 0); // Đổi chu kỳ đếm về 25 giây
                        xTimerStart(xShutdownTimer, 0);
                    } 
                    else if (current_system_state.timer_trigger == 25) {
                        current_system_state.timer_trigger = 30;
                        ESP_LOGE("TIMER_CTL", "Hẹn giờ nấc 3: Tự ngắt sau 30 giây!");
                        xTimerChangePeriod(xShutdownTimer, pdMS_TO_TICKS(30000), 0); // Đổi chu kỳ đếm về 30 giây
                        xTimerStart(xShutdownTimer, 0);
                    } 
                    else {
                        current_system_state.timer_trigger = 0;
                        ESP_LOGW("TIMER_CTL", "Hẹn giờ nấc 4: HỦY CHẾ ĐỘ HẸN GIỜ.");
                        xTimerStop(xShutdownTimer, 0); // Dừng bộ đếm thời gian
                    }
                    need_sync = true;
                    break;
            }
            
            if (need_sync) {
                push_status_to_firebase((int)current_system_state.operation_mode, 
                                        (int)current_system_state.fan_level, 
                                        current_system_state.timer_trigger);
            }
        }

        // Logic tự động (AUTO Mode) tính toán dựa trên dữ liệu cảm biến
        if (current_system_state.operation_mode == MODE_AUTO) {
            fan_speed_t prev_speed = current_system_state.fan_level;

            if (global_pms.pm2_5 > 35 || global_co2 > 1200) {
                current_system_state.fan_level = FAN_LEVEL_3;
                current_system_state.ion_active = true;
            } else if (global_pms.pm2_5 > 15) {
                current_system_state.fan_level = FAN_LEVEL_2;
                current_system_state.ion_active = true;
            } else {
                current_system_state.fan_level = FAN_LEVEL_1;
                current_system_state.ion_active = false;
            }

            if (current_system_state.fan_level != prev_speed) {
                push_status_to_firebase((int)current_system_state.operation_mode, 
                                        (int)current_system_state.fan_level, 
                                        current_system_state.timer_trigger);
            }
        } else {
            current_system_state.ion_active = (current_system_state.fan_level != FAN_OFF);
        }

        // Thực thi xuất trực tiếp ra phần cứng cọc công suất MOSFET / Relay
        set_fan_speed(current_system_state.fan_level);
        gpio_set_level(ION_RELAY_PIN, current_system_state.ion_active ? 1 : 0);

        // Xử lý push Firebase khi timer hết giờ (không thể gọi HTTP từ Timer Daemon)
        // QUAN TRỌNG: Reset g_timer_expired SAU KHI push xong để tránh firebase_sub_task
        // đọc lại timer cũ từ Firebase và kích hoạt lại bộ đếm thời gian!
        if (g_timer_expired) {
            push_status_to_firebase(MODE_MANUAL, FAN_OFF, 0); // g_push_in_progress=true bên trong
            g_timer_expired = false; // Chỉ clear SAU khi HTTP hoàn thành
        }

        vTaskDelay(pdMS_TO_TICKS(50));
    }
}
// Hết giờ hẹn giờ (Callback Software Timer): Tắt tải an toàn và set flag
// QUAN TRỌNG: Không gọi HTTP/push_status_to_firebase trực tiếp tại đây!
// Timer callback chạy trong Timer Daemon Task (stack nhỏ) — HTTP sẽ crash.
// main_control_task sẽ đọc flag g_timer_expired và thực hiện push Firebase.
void timer_callback(TimerHandle_t xTimer) {
    ESP_LOGE("TIMER", "Hết giờ đếm ngược! Tiến hành tắt quạt và hệ thống tải.");
    current_system_state.operation_mode = MODE_MANUAL;
    current_system_state.fan_level = FAN_OFF;
    current_system_state.ion_active = false;
    current_system_state.timer_trigger = 0;
    g_timer_expired = true; // Báo hiệu main_control_task push lên Firebase
}

// =================================================
// HÀM KHỞI CHẠY HỆ THỐNG CHÍNH (MAIN FUNCTION)
// =================================================
void app_main(void) {
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    // Cấu hình linh kiện ngõ ra tải chân IO32 và Relay Ion
    fan_pwm_init();
    gpio_set_direction(ION_RELAY_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level(ION_RELAY_PIN, 0);

    // Kích hoạt Wi-Fi kết nối Internet
    wifi_init_sta();

    // Đồng bộ thời gian thực qua SNTP (cần sau khi WiFi đã kết nối)
    sntp_init_time();

    // Tạo các Queue băng chuyền liên Task dữ liệu
    mq135_queue   = xQueueCreate(10, sizeof(float));
    pms7003_queue = xQueueCreate(10, sizeof(pms_data_t));
    button_queue  = xQueueCreate(10, sizeof(button_evt_t));

    // Khởi tạo bộ Software Timer hẹn giờ 1 tiếng (3600000 ms)
    xShutdownTimer = xTimerCreate("PurifierTimer", pdMS_TO_TICKS(3600000), pdFALSE, (void*)0, timer_callback);

    // Khởi chạy vòng quản lý đa nhiệm FreeRTOS
    xTaskCreate(pms7003_task,         "pms7003_task",   4096,  NULL, 5,  NULL);
    xTaskCreate(mq135_task,           "mq135_task",     2048,  NULL, 4,  NULL);
    xTaskCreate(button_task,          "button_task",    2048,  NULL, 10, NULL); 
    xTaskCreate(firebase_sub_task,    "fb_sub_task",    8192,  NULL, 3,  NULL);
    xTaskCreate(sensor_task,          "sensor_task",    8192,  NULL, 3,  NULL);
    xTaskCreate(main_control_task,    "main_control_core", 4096, NULL, 11, NULL);
    xTaskCreate(lcd_display_task,     "lcd_display_task", 4096, NULL, 3,  NULL);
    xTaskCreate(history_cleanup_task, "hist_cleanup",   8192,  NULL, 2,  NULL); // Ưu tiên thấp nhất — chạy nền
    xTaskCreate(led_hmi_task,         "led_hmi_task",   2048, NULL, 4,  NULL);
}