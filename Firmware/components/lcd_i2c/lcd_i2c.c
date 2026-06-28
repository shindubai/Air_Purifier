
#include <stdio.h>
#include "driver/i2c.h"
#include "driver/gpio.h"
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lcd_i2c.h"

#define I2C_MASTER_TX_BUF_DISABLE 0 /*!< I2C master do not need buffer */
#define I2C_MASTER_RX_BUF_DISABLE 0 /*!< I2C master do not need buffer */
#define I2C_MASTER_FREQ_HZ 100000   /*!< I2C master clock frequency */

#define I2C_ACK_CHECK_EN  (0x1) /*!< I2C master will check ack from slave*/
#define I2C_ACK_CHECK_DIS (0x0) /*!< I2C master will not check ack from slave */

static uint8_t LCD1602_GPIO_SDA = 0;
static uint8_t LCD1602_GPIO_SCL = 0;
static uint8_t I2C_NUM_SEL      = 0;

/* ---- HD44780 command codes ---- */
#define LCD1602_CLEARDISPLAY  (0x01)
#define LCD1602_RETURNHOME    (0x02)
#define LCD1602_ENTRYMODESET  (0x04)
#define LCD1602_DISPLAYCONTROL (0x08)
#define LCD1602_CURSORSHIFT   (0x10)
#define LCD1602_FUNCTIONSET   (0x20)
#define LCD1602_SETCGRAMADDR  (0x40)
#define LCD1602_SETDDRAMADDR  (0x80)

// flags for display entry mode
#define LCD1602_ENTRYRIGHT           (0x00)
#define LCD1602_ENTRYLEFT            (0x02)
#define LCD1602_ENTRYSHIFTINCREMENT  (0x01)
#define LCD1602_ENTRYSHIFTDECREMENT  (0x00)

// flags for display on/off control
#define LCD1602_DISPLAYON  (0x04)
#define LCD1602_DISPLAYOFF (0x00)
#define LCD1602_CURSORON   (0x02)
#define LCD1602_CURSOROFF  (0x00)
#define LCD1602_BLINKON    (0x01)
#define LCD1602_BLINKOFF   (0x00)

// flags for function set
#define LCD1602_8BITMODE  (0x10)
#define LCD1602_4BITMODE  (0x00)
#define LCD1602_2LINE     (0x08)
#define LCD1602_1LINE     (0x00)
#define LCD1602_5x10DOTS  0x04
#define LCD1602_5x8DOTS   0x00

// flags for backlight control
#define LCD1602_BACKLIGHT   (0x08)
#define LCD1602_NOBACKLIGHT (0x00)

#define LCD1602_EN 0b00000100 // Enable bit
#define LCD1602_RW 0b00000010 // Read/Write bit
#define LCD1602_RS 0b00000001 // Register select bit

/* ================================================================== */
/*  I2C raw write helpers (internal)                                   */
/* ================================================================== */

static int _writeData(uint8_t addr, uint8_t data[], int len)
{
    i2c_cmd_handle_t hCmd = i2c_cmd_link_create();
    i2c_master_start(hCmd);
    i2c_master_write_byte(hCmd, (addr << 1) | I2C_MASTER_WRITE, I2C_ACK_CHECK_EN);
    i2c_master_write(hCmd, data, len, I2C_ACK_CHECK_EN);
    i2c_master_stop(hCmd);
    esp_err_t ret = i2c_master_cmd_begin(I2C_NUM_SEL, hCmd, pdMS_TO_TICKS(1000));
    i2c_cmd_link_delete(hCmd);

    if (ret != ESP_OK)
        printf("_writeData Error: %s (data[0]=0x%02X, addr=0x%02X)\n",
               esp_err_to_name(ret), data[0], addr);

    return ret;
}

static int _writeByte(uint8_t addr, uint8_t byte)
{
    i2c_cmd_handle_t hCmd = i2c_cmd_link_create();
    i2c_master_start(hCmd);
    i2c_master_write_byte(hCmd, (addr << 1) | I2C_MASTER_WRITE, I2C_ACK_CHECK_EN);
    i2c_master_write_byte(hCmd, byte, I2C_ACK_CHECK_EN);
    i2c_master_stop(hCmd);
    esp_err_t ret = i2c_master_cmd_begin(I2C_NUM_SEL, hCmd, pdMS_TO_TICKS(1000));
    i2c_cmd_link_delete(hCmd);

    if (ret != ESP_OK)
        printf("_writeByte Error: %s (byte=0x%02X, addr=0x%02X)\n",
               esp_err_to_name(ret), byte, addr);

    return ret;
}

/* ================================================================== */
/*  Internal helpers                                                   */
/* ================================================================== */

/** Áp giá trị backlight vào byte đang chuẩn bị gửi */
static void _applyBacklight(lcd_i2c_t *lcd, uint8_t *sendb, uint8_t flags)
{
    *sendb = (*sendb) | (lcd->backlight * LCD1602_BACKLIGHT) | flags;
}

/** Gửi 4 bit lên bus (1 lần enable pulse) */
static void _pulse4bits(lcd_i2c_t *lcd, uint8_t sendb)
{
    sendb = sendb & 0xf0;
    _applyBacklight(lcd, &sendb, 0);
    _writeByte(lcd->i2caddr, sendb | LCD1602_EN);
    _writeByte(lcd->i2caddr, sendb);
}

/* ================================================================== */
/*  Public API — tương đương Arduino LiquidCrystal_I2C                */
/* ================================================================== */

/* --- backlight --- */

void LCD_updateBacklight(lcd_i2c_t *lcd)
{
    _writeByte(lcd->i2caddr, LCD1602_BACKLIGHT * (1 && lcd->backlight));
}

void backlight(lcd_i2c_t *lcd)
{
    lcd->backlight = true;
    LCD_updateBacklight(lcd);
}

void noBacklight(lcd_i2c_t *lcd)
{
    lcd->backlight = false;
    LCD_updateBacklight(lcd);
}

/* --- low-level send --- */

int LCD_send8pulse(lcd_i2c_t *lcd, uint8_t data, uint8_t flags)
{
    uint8_t up = data & 0xF0;
    uint8_t lo = (data << 4) & 0xF0;
    _applyBacklight(lcd, &up, flags);
    _applyBacklight(lcd, &lo, flags);
    uint8_t data_arr[4];
    data_arr[0] = up | LCD1602_EN;
    data_arr[1] = up;
    data_arr[2] = lo | LCD1602_EN;
    data_arr[3] = lo;
    return _writeData(lcd->i2caddr, data_arr, 4);
}

void LCD_sendCommand(lcd_i2c_t *lcd, uint8_t cmd)
{
    LCD_send8pulse(lcd, cmd, 0);
}

/* --- write / print (Arduino: write / print) --- */

void LCD_write(lcd_i2c_t *lcd, uint8_t data)
{
    LCD_send8pulse(lcd, data, LCD1602_RS);
    usleep(48);
}

void print(lcd_i2c_t *lcd, char *str)
{
    while (*str) {
        LCD_write(lcd, (uint8_t)(*str));
        str++;
    }
}

/* --- createChar (Arduino: createChar) --- */

void createChar(lcd_i2c_t *lcd, uint8_t location, uint8_t *charmap)
{
    location &= 0x7; // we only have 8 locations 0-7
    LCD_sendCommand(lcd, LCD1602_SETCGRAMADDR | (location << 3));
    usleep(45);
    for (int i = 0; i < 8; i++) {
        LCD_write(lcd, charmap[i]);
    }
}

/* --- display / cursor / blink (Arduino: display/noDisplay/cursor/noCursor/blink/noBlink) --- */

static void _dcbUpdate(lcd_i2c_t *lcd)
{
    LCD_send8pulse(lcd, lcd->dcb | LCD1602_DISPLAYCONTROL, 0);
    usleep(45);
}

void display(lcd_i2c_t *lcd)
{
    lcd->dcb |= LCD1602_DISPLAYON;
    _dcbUpdate(lcd);
}

void noDisplay(lcd_i2c_t *lcd)
{
    lcd->dcb &= ~LCD1602_DISPLAYON;
    _dcbUpdate(lcd);
}

void cursor(lcd_i2c_t *lcd)
{
    lcd->dcb |= LCD1602_CURSORON;
    _dcbUpdate(lcd);
}

void noCursor(lcd_i2c_t *lcd)
{
    lcd->dcb &= ~LCD1602_CURSORON;
    _dcbUpdate(lcd);
}

void blink(lcd_i2c_t *lcd)
{
    lcd->dcb |= LCD1602_BLINKON;
    _dcbUpdate(lcd);
}

void noBlink(lcd_i2c_t *lcd)
{
    lcd->dcb &= ~LCD1602_BLINKON;
    _dcbUpdate(lcd);
}

/* --- cursor position (Arduino: setCursor) --- */

void setCursor(lcd_i2c_t *lcd, uint8_t col, uint8_t row)
{
    // Bảng địa chỉ DDRAM chuẩn HD44780 cho màn hình 4 dòng (20x4)
    // Row 0 -> 0x00, Row 1 -> 0x40, Row 2 -> 0x14, Row 3 -> 0x54
    static const uint8_t row_offsets[] = { 0x00, 0x40, 0x14, 0x54 };
    if (row >= 4) row = 3; // Giới hạn an toàn
    LCD_sendCommand(lcd, LCD1602_SETDDRAMADDR | (row_offsets[row] + col));
    usleep(45);
}

/* --- clear / home (Arduino: clear / home) --- */

void clear(lcd_i2c_t *lcd)
{
    LCD_sendCommand(lcd, LCD1602_CLEARDISPLAY);
    usleep(2000);
}

void home(lcd_i2c_t *lcd)
{
    LCD_sendCommand(lcd, LCD1602_RETURNHOME);
    usleep(2000);
}

/* --- entry mode (Arduino: leftToRight / rightToLeft / autoscroll / noAutoscroll) --- */

static void _entryUpdate(lcd_i2c_t *lcd)
{
    LCD_send8pulse(lcd, lcd->entrymode | LCD1602_ENTRYMODESET, 0);
    usleep(45);
}

void leftToRight(lcd_i2c_t *lcd)
{
    lcd->entrymode |= LCD1602_ENTRYLEFT;
    _entryUpdate(lcd);
}

void rightToLeft(lcd_i2c_t *lcd)
{
    lcd->entrymode &= ~LCD1602_ENTRYLEFT;
    _entryUpdate(lcd);
}

void autoscroll(lcd_i2c_t *lcd)
{
    lcd->entrymode |= LCD1602_ENTRYSHIFTINCREMENT;
    _entryUpdate(lcd);
}

void noAutoscroll(lcd_i2c_t *lcd)
{
    lcd->entrymode &= ~LCD1602_ENTRYSHIFTINCREMENT;
    _entryUpdate(lcd);
}

/* --- scroll (Arduino: scrollDisplayLeft / scrollDisplayRight) --- */

void scrollDisplayLeft(lcd_i2c_t *lcd)
{
    LCD_send8pulse(lcd, LCD1602_DISPLAYMOVE | LCD1602_MOVELEFT | LCD1602_CURSORSHIFT, 0);
    usleep(45);
}

void scrollDisplayRight(lcd_i2c_t *lcd)
{
    LCD_send8pulse(lcd, LCD1602_DISPLAYMOVE | LCD1602_MOVERIGHT | LCD1602_CURSORSHIFT, 0);
    usleep(45);
}

/* ================================================================== */
/*  begin (Arduino: begin / constructor)                               */
/* ================================================================== */

void begin(lcd_i2c_t *lcd)
{
    // ---- HD44780 power-on initialization sequence ----
    // Bước 1-3: gửi 3 lần lệnh 0x30 (reset về 8-bit mode)
    _pulse4bits(lcd, 0x03 << 4);
    usleep(4200);               // phải chờ > 4.1ms

    _pulse4bits(lcd, 0x03 << 4);
    usleep(130);                // phải chờ > 100μs

    _pulse4bits(lcd, 0x03 << 4);
    usleep(130);

    // Bước 4: chuyển sang 4-bit interface
    _pulse4bits(lcd, 0x02 << 4);
    usleep(45);

    // Bước 5 (BẮT BUỘC): Function Set — 4-bit bus, 2 dòng, font 5x8
    LCD_sendCommand(lcd, LCD1602_FUNCTIONSET | LCD1602_4BITMODE | LCD1602_2LINE | LCD1602_5x8DOTS);
    usleep(45);

    // Bước 6: Display OFF
    lcd->dcb = 0;
    _dcbUpdate(lcd);

    // Bước 7: Clear display
    clear(lcd);

    // Bước 8: Entry mode — trái sang phải, không autoscroll
    lcd->entrymode = LCD1602_ENTRYLEFT | LCD1602_ENTRYSHIFTDECREMENT;
    _entryUpdate(lcd);

    // Bước 9: Display ON, cursor OFF, blink OFF
    lcd->dcb = LCD1602_DISPLAYON;
    _dcbUpdate(lcd);

    setCursor(lcd, 0, 0);
}

/* ================================================================== */
/*  I2C bus recovery & initialization                                  */
/* ================================================================== */

/**
 * @brief Giải phóng bus I2C bị stuck bằng cách gửi 9 xung clock SCL thủ công.
 *        Gọi trước khi cài đặt I2C driver nếu bus bị kẹt sau reset.
 */
static void i2c_bus_recover(uint8_t sda, uint8_t scl)
{
    printf("i2c_bus_recover: dang gui 9 xung SCL de giai phong bus...\n");

    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << scl),
        .mode         = GPIO_MODE_OUTPUT_OD,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
    io_conf.pin_bit_mask = (1ULL << sda);
    io_conf.mode         = GPIO_MODE_INPUT;
    gpio_config(&io_conf);

    gpio_set_level(scl, 1);
    usleep(10);

    for (int i = 0; i < 9; i++) {
        gpio_set_level(scl, 0);
        usleep(10);
        gpio_set_level(scl, 1);
        usleep(10);
        if (gpio_get_level(sda)) {
            printf("i2c_bus_recover: SDA da duoc giai phong sau %d xung.\n", i + 1);
            break;
        }
    }

    // Tạo điều kiện STOP để kết thúc giao tiếp cũ
    io_conf.pin_bit_mask = (1ULL << sda);
    io_conf.mode         = GPIO_MODE_OUTPUT_OD;
    gpio_config(&io_conf);
    gpio_set_level(sda, 0);
    usleep(10);
    gpio_set_level(scl, 1);
    usleep(10);
    gpio_set_level(sda, 1);
    usleep(10);

    printf("i2c_bus_recover: xong. SDA=%d\n", gpio_get_level(sda));
}

void i2c_scan(void)
{
    printf("Scanning I2C bus (0x08 - 0x77):\n");
    bool found_any = false;

    for (uint8_t addr = 0x08; addr < 0x78; addr++) {
        i2c_cmd_handle_t cmd = i2c_cmd_link_create();
        i2c_master_start(cmd);
        i2c_master_write_byte(cmd, (addr << 1) | I2C_MASTER_WRITE, true);
        i2c_master_stop(cmd);
        esp_err_t ret = i2c_master_cmd_begin(I2C_NUM_SEL, cmd, pdMS_TO_TICKS(20));
        i2c_cmd_link_delete(cmd);

        if (ret == ESP_OK) {
            printf("  [FOUND] addr=0x%02X\n", addr);
            found_any = true;
        }
    }

    if (!found_any) {
        printf("  Khong tim thay thiet bi nao tren bus I2C.\n");
        printf("  -> Kiem tra day noi SDA/SCL va nguon cap.\n");
    }
    printf("Scan xong.\n");
}

esp_err_t LCD_i2cInit(uint8_t sda, uint8_t scl, uint8_t i2csel)
{
    LCD1602_GPIO_SDA = sda;
    LCD1602_GPIO_SCL = scl;
    I2C_NUM_SEL      = i2csel;

    // Bus recovery: giải phóng SDA nếu đang bị giữ LOW
    i2c_bus_recover(sda, scl);

    i2c_config_t conf = {
        .mode             = I2C_MODE_MASTER,
        .sda_io_num       = LCD1602_GPIO_SDA,
        .sda_pullup_en    = GPIO_PULLUP_ENABLE,
        .scl_io_num       = LCD1602_GPIO_SCL,
        .scl_pullup_en    = GPIO_PULLUP_ENABLE,
        .master.clk_speed = I2C_MASTER_FREQ_HZ,
        .clk_flags        = 0,
    };

    esp_err_t ret = i2c_param_config(I2C_NUM_SEL, &conf);
    if (ret != ESP_OK) {
        printf("LCD_i2cInit: i2c_param_config FAILED: %s\n", esp_err_to_name(ret));
        return ret;
    }

    ret = i2c_driver_install(I2C_NUM_SEL, conf.mode,
                             I2C_MASTER_RX_BUF_DISABLE,
                             I2C_MASTER_TX_BUF_DISABLE, 0);
    if (ret != ESP_OK) {
        printf("LCD_i2cInit: i2c_driver_install FAILED: %s\n", esp_err_to_name(ret));
        return ret;
    }

    printf("LCD_i2cInit: OK (SDA=GPIO%d, SCL=GPIO%d, port=%d)\n",
           sda, scl, i2csel);
    return ESP_OK;
}