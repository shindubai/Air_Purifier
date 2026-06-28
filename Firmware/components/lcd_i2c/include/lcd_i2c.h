#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

// flags for display/cursor shift
#define LCD1602_DISPLAYMOVE (0x08)
#define LCD1602_CURSORMOVE  (0x00)
#define LCD1602_MOVERIGHT   (0x04)
#define LCD1602_MOVELEFT    (0x00)

/**
 * @brief Struct đại diện cho màn hình LCD I2C 
 **/
typedef struct {
    bool backlight;
    uint8_t dcb;        // Display on/off, cursor on/off, blinking cursor on/off
    uint8_t entrymode;  // Moving direction, entire display shift
    uint8_t i2caddr;    // I2C address
    uint8_t i2cchan;    // I2C channel
} lcd_i2c_t;

/* ------------------------------------------------------------------ */
/*  Khởi tạo phần cứng                                                 */
/* ------------------------------------------------------------------ */

/** Khởi tạo driver I2C trên ESP32 */
esp_err_t LCD_i2cInit(uint8_t sda, uint8_t scl, uint8_t i2csel);

/** Khởi tạo LCD */
void begin(lcd_i2c_t *lcd);

/* ------------------------------------------------------------------ */
/*  Điều khiển màn hình                                                 */
/* ------------------------------------------------------------------ */

/** Xóa toàn bộ nội dung màn hình (Arduino: clear()) */
void clear(lcd_i2c_t *lcd);

/** Đưa con trỏ về vị trí (0,0) */
void home(lcd_i2c_t *lcd);

/** Đặt vị trí con trỏ */
void setCursor(lcd_i2c_t *lcd, uint8_t col, uint8_t row);

/* ------------------------------------------------------------------ */
/*  In văn bản & ký tự                                                  */
/* ------------------------------------------------------------------ */

/** In chuỗi ký tự ra màn hình */
void print(lcd_i2c_t *lcd, char *str);

/** Gửi 1 byte dữ liệu (ký tự) ra màn hình */
void LCD_write(lcd_i2c_t *lcd, uint8_t data);

/** Tạo ký tự tùy chỉnh */
void createChar(lcd_i2c_t *lcd, uint8_t location, uint8_t *charmap);

/* ------------------------------------------------------------------ */
/*  Điều khiển display / cursor / blink                                 */
/* ------------------------------------------------------------------ */

/** Bật màn hình */
void display(lcd_i2c_t *lcd);

/** Tắt màn hình */
void noDisplay(lcd_i2c_t *lcd);

/** Hiện con trỏ gạch dưới */
void cursor(lcd_i2c_t *lcd);

/** Ẩn con trỏ gạch dưới */
void noCursor(lcd_i2c_t *lcd);

/** Bật nháy con trỏ */
void blink(lcd_i2c_t *lcd);

/** Tắt nháy con trỏ */
void noBlink(lcd_i2c_t *lcd);

/* ------------------------------------------------------------------ */
/*  Đèn nền (backlight)                                                 */
/* ------------------------------------------------------------------ */

/** Bật đèn nền */
void backlight(lcd_i2c_t *lcd);

/** Tắt đèn nền */
void noBacklight(lcd_i2c_t *lcd);

/* ------------------------------------------------------------------ */
/*  Chiều nhập văn bản                                                  */
/* ------------------------------------------------------------------ */

/** Chiều nhập từ trái sang phải */
void leftToRight(lcd_i2c_t *lcd);

/** Chiều nhập từ phải sang trái */
void rightToLeft(lcd_i2c_t *lcd);

/** Bật tự cuộn màn hình */
void autoscroll(lcd_i2c_t *lcd);

/** Tắt tự cuộn màn hình */
void noAutoscroll(lcd_i2c_t *lcd);

/* ------------------------------------------------------------------ */
/*  Dịch chuyển màn hình / con trỏ                                     */
/* ------------------------------------------------------------------ */

/** Cuộn toàn bộ màn hình sang trái */
void scrollDisplayLeft(lcd_i2c_t *lcd);

/** Cuộn toàn bộ màn hình sang phải */
void scrollDisplayRight(lcd_i2c_t *lcd);

/* ------------------------------------------------------------------ */
/*  Hàm nội bộ / tiện ích                                              */
/* ------------------------------------------------------------------ */

/** Gửi lệnh thô đến LCD */
void LCD_sendCommand(lcd_i2c_t *lcd, uint8_t cmd);

/** Gửi 8 bit qua 4-bit bus (2 lần pulse) */
int  LCD_send8pulse(lcd_i2c_t *lcd, uint8_t data, uint8_t flags);

/** Cập nhật trạng thái đèn nền (nội bộ) */
void LCD_updateBacklight(lcd_i2c_t *lcd);

/** Quét I2C bus, in địa chỉ tìm thấy */
void i2c_scan(void);