#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_lcd_io_spi.h"
#include "esp_lcd_panel_dev.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_touch_xpt2046.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* Candidate mapping for the ESP32-2432S028 family; verify the delivered PCB. */
#define LCD_HOST              SPI3_HOST
#define LCD_H_RES             240
#define LCD_V_RES             320
#define LCD_PIN_SCLK          GPIO_NUM_14
#define LCD_PIN_MOSI          GPIO_NUM_13
#define LCD_PIN_MISO          GPIO_NUM_12
#define LCD_PIN_CS            GPIO_NUM_15
#define LCD_PIN_DC            GPIO_NUM_2
#define LCD_PIN_BACKLIGHT     GPIO_NUM_21
#define LCD_PIXEL_CLOCK_HZ    (20 * 1000 * 1000)
#define FRAME_STRIPE_LINES    20

#define TOUCH_HOST            SPI2_HOST
#define TOUCH_PIN_SCLK        GPIO_NUM_25
#define TOUCH_PIN_MOSI        GPIO_NUM_32
#define TOUCH_PIN_MISO        GPIO_NUM_39
#define TOUCH_PIN_CS          GPIO_NUM_33
#define TOUCH_PIN_IRQ         GPIO_NUM_36

#define RGB565(r, g, b) ((uint16_t)((((uint16_t)(r) & 0xF8U) << 8) | \
                                    (((uint16_t)(g) & 0xFCU) << 3) | \
                                    (((uint16_t)(b) & 0xF8U) >> 3)))

static const char *TAG = "CYD_TEST";
static esp_lcd_panel_handle_t s_panel;
static uint16_t *s_frame;
static int s_frame_y;
static bool s_touch_was_pressed;

static void frame_clear(uint16_t color)
{
    for (size_t i = 0; i < (size_t)LCD_H_RES * FRAME_STRIPE_LINES; ++i) {
        s_frame[i] = color;
    }
}

static void pixel(int x, int y, uint16_t color)
{
    if (x >= 0 && x < LCD_H_RES && y >= s_frame_y && y < s_frame_y + FRAME_STRIPE_LINES) {
        s_frame[(size_t)(y - s_frame_y) * LCD_H_RES + (size_t)x] = color;
    }
}

static void rect(int x, int y, int width, int height, uint16_t color, bool filled)
{
    if (filled) {
        for (int row = y; row < y + height; ++row) {
            for (int col = x; col < x + width; ++col) {
                pixel(col, row, color);
            }
        }
        return;
    }
    for (int col = x; col < x + width; ++col) {
        pixel(col, y, color);
        pixel(col, y + height - 1, color);
    }
    for (int row = y; row < y + height; ++row) {
        pixel(x, row, color);
        pixel(x + width - 1, row, color);
    }
}

static void line(int x0, int y0, int x1, int y1, uint16_t color)
{
    int dx = abs(x1 - x0);
    int sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0);
    int sy = y0 < y1 ? 1 : -1;
    int error = dx + dy;
    for (;;) {
        pixel(x0, y0, color);
        if (x0 == x1 && y0 == y1) break;
        int twice = 2 * error;
        if (twice >= dy) { error += dy; x0 += sx; }
        if (twice <= dx) { error += dx; y0 += sy; }
    }
}

static void circle(int cx, int cy, int radius, uint16_t color)
{
    int x = radius;
    int y = 0;
    int error = 1 - radius;
    while (x >= y) {
        pixel(cx + x, cy + y, color); pixel(cx + y, cy + x, color);
        pixel(cx - y, cy + x, color); pixel(cx - x, cy + y, color);
        pixel(cx - x, cy - y, color); pixel(cx - y, cy - x, color);
        pixel(cx + y, cy - x, color); pixel(cx + x, cy - y, color);
        ++y;
        if (error < 0) error += 2 * y + 1;
        else { --x; error += 2 * (y - x) + 1; }
    }
}

/* Compact 5x7 glyphs for the test labels; unknown characters render blank. */
static const uint8_t *glyph(char c)
{
    static const uint8_t blank[5] = {0};
    static const uint8_t letters[36][5] = {
        {0x7E,0x11,0x11,0x11,0x7E}, {0x7F,0x49,0x49,0x49,0x36},
        {0x3E,0x41,0x41,0x41,0x22}, {0x7F,0x41,0x41,0x22,0x1C},
        {0x7F,0x49,0x49,0x49,0x41}, {0x7F,0x09,0x09,0x09,0x01},
        {0x3E,0x41,0x49,0x49,0x7A}, {0x7F,0x08,0x08,0x08,0x7F},
        {0x00,0x41,0x7F,0x41,0x00}, {0x20,0x40,0x41,0x3F,0x01},
        {0x7F,0x08,0x14,0x22,0x41}, {0x7F,0x40,0x40,0x40,0x40},
        {0x7F,0x02,0x0C,0x02,0x7F}, {0x7F,0x04,0x08,0x10,0x7F},
        {0x3E,0x41,0x41,0x41,0x3E}, {0x7F,0x09,0x09,0x09,0x06},
        {0x3E,0x41,0x51,0x21,0x5E}, {0x7F,0x09,0x19,0x29,0x46},
        {0x46,0x49,0x49,0x49,0x31}, {0x01,0x01,0x7F,0x01,0x01},
        {0x3F,0x40,0x40,0x40,0x3F}, {0x1F,0x20,0x40,0x20,0x1F},
        {0x3F,0x40,0x38,0x40,0x3F}, {0x63,0x14,0x08,0x14,0x63},
        {0x07,0x08,0x70,0x08,0x07}, {0x61,0x51,0x49,0x45,0x43},
        {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00},
        {0x62,0x51,0x49,0x49,0x46}, {0x22,0x41,0x49,0x49,0x36},
        {0x18,0x14,0x12,0x7F,0x10}, {0x2F,0x49,0x49,0x49,0x31},
        {0x3E,0x49,0x49,0x49,0x32}, {0x01,0x71,0x09,0x05,0x03},
        {0x36,0x49,0x49,0x49,0x36}, {0x26,0x49,0x49,0x49,0x3E}
    };
    if (c >= 'A' && c <= 'Z') return letters[c - 'A'];
    if (c >= '0' && c <= '9') return letters[26 + c - '0'];
    return blank;
}

static void text5x7(int x, int y, const char *text, uint16_t color, int scale)
{
    for (const char *ch = text; *ch; ++ch, x += 6 * scale) {
        const uint8_t *columns = glyph(*ch);
        for (int col = 0; col < 5; ++col) {
            for (int row = 0; row < 7; ++row) {
                if ((columns[col] >> row) & 1U) {
                    rect(x + col * scale, y + row * scale, scale, scale, color, true);
                }
            }
        }
    }
}

static void present_stripe(void)
{
    int y_end = s_frame_y + FRAME_STRIPE_LINES;
    if (y_end > LCD_V_RES) y_end = LCD_V_RES;
    ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(s_panel, 0, s_frame_y, LCD_H_RES, y_end, s_frame));
    /* The panel IO queues SPI DMA transfers; keep the stripe buffer untouched until drained. */
    vTaskDelay(pdMS_TO_TICKS(20));
}

static void present_solid_color(uint16_t color)
{
    for (s_frame_y = 0; s_frame_y < LCD_V_RES; s_frame_y += FRAME_STRIPE_LINES) {
        frame_clear(color);
        present_stripe();
    }
    vTaskDelay(pdMS_TO_TICKS(250));
}

static void init_display(void)
{
    gpio_config_t backlight = {
        .pin_bit_mask = 1ULL << LCD_PIN_BACKLIGHT,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&backlight));
    ESP_ERROR_CHECK(gpio_set_level(LCD_PIN_BACKLIGHT, 1));

    spi_bus_config_t bus = {
        .sclk_io_num = LCD_PIN_SCLK,
        .mosi_io_num = LCD_PIN_MOSI,
        .miso_io_num = LCD_PIN_MISO,
        .quadwp_io_num = GPIO_NUM_NC,
        .quadhd_io_num = GPIO_NUM_NC,
        .max_transfer_sz = LCD_H_RES * FRAME_STRIPE_LINES * sizeof(uint16_t),
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = LCD_PIN_DC,
        .cs_gpio_num = LCD_PIN_CS,
        .pclk_hz = LCD_PIXEL_CLOCK_HZ,
        .spi_mode = 0,
        .trans_queue_depth = 10,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_config, &io));

    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = GPIO_NUM_NC, /* Family schematic ties TFT reset to ESP32 EN. */
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
        .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(io, &panel_config, &s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));

    s_frame = heap_caps_malloc((size_t)LCD_H_RES * FRAME_STRIPE_LINES * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    ESP_ERROR_CHECK(s_frame ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_LOGI(TAG, "ILI9341 initialized: %dx%d, SPI=%d MHz", LCD_H_RES, LCD_V_RES,
             LCD_PIXEL_CLOCK_HZ / 1000000);
}

static esp_lcd_touch_handle_t init_touch(void)
{
    spi_bus_config_t bus = {
        .sclk_io_num = TOUCH_PIN_SCLK,
        .mosi_io_num = TOUCH_PIN_MOSI,
        .miso_io_num = TOUCH_PIN_MISO,
        .quadwp_io_num = GPIO_NUM_NC,
        .quadhd_io_num = GPIO_NUM_NC,
        .max_transfer_sz = 0,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(TOUCH_HOST, &bus, SPI_DMA_DISABLED));

    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_io_spi_config_t io_config = ESP_LCD_TOUCH_IO_SPI_XPT2046_CONFIG(TOUCH_PIN_CS);
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)TOUCH_HOST, &io_config, &io));

    esp_lcd_touch_config_t config = {
        .x_max = 4095, /* XPT2046 raw 12-bit ADC range */
        .y_max = 4095,
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = GPIO_NUM_NC, /* Polling mode; no IRQ dependency. */
        .levels = { .reset = 0, .interrupt = 0 },
        .flags = { .swap_xy = 0, .mirror_x = 0, .mirror_y = 0 },
    };
    esp_lcd_touch_handle_t touch = NULL;
    ESP_ERROR_CHECK(esp_lcd_touch_new_spi_xpt2046(io, &config, &touch));
    ESP_LOGI(TAG, "XPT2046 initialized; raw orientation/calibration is not yet accepted");
    return touch;
}

static void show_pattern(void)
{
    static const uint16_t colors[] = {
        RGB565(255, 0, 0), RGB565(0, 255, 0), RGB565(0, 0, 255),
        RGB565(255, 255, 255), RGB565(0, 0, 0),
    };
    static const char *names[] = { "RED", "GREEN", "BLUE", "WHITE", "BLACK" };
    for (size_t i = 0; i < sizeof(colors) / sizeof(colors[0]); ++i) {
        present_solid_color(colors[i]);
        ESP_LOGI(TAG, "Color field displayed: %s", names[i]);
    }

    for (s_frame_y = 0; s_frame_y < LCD_V_RES; s_frame_y += FRAME_STRIPE_LINES) {
        frame_clear(RGB565(0, 0, 0));
        rect(4, 4, LCD_H_RES - 8, LCD_V_RES - 8, RGB565(255, 255, 255), false);
        rect(12, 24, 48, 48, RGB565(255, 0, 0), true);
        rect(96, 24, 48, 48, RGB565(0, 255, 0), true);
        rect(180, 24, 48, 48, RGB565(0, 0, 255), true);
        line(12, 100, 228, 100, RGB565(255, 255, 0));
        line(12, 100, 228, 280, RGB565(0, 255, 255));
        circle(120, 190, 48, RGB565(255, 255, 255));
        text5x7(18, 118, "ESP32 DISPLAY", RGB565(255, 255, 255), 2);
        text5x7(18, 138, "TOUCH TEST", RGB565(255, 255, 0), 2);
        present_stripe();
    }
    vTaskDelay(pdMS_TO_TICKS(250));
    ESP_LOGI(TAG, "Geometry/text pattern displayed; inspect orientation, color order and inversion");
}

void app_main(void)
{
    ESP_LOGI(TAG, "Standalone ESP32-2432S028 hardware test; no Wi-Fi, MQTT, telemetry or backend");
    ESP_LOGW(TAG, "Do not flash until the delivered PCB/panel revision and 4 MiB flash are verified");
    init_display();
    show_pattern();
    esp_lcd_touch_handle_t touch = init_touch();

    for (;;) {
        esp_err_t error = esp_lcd_touch_read_data(touch);
        if (error != ESP_OK) {
            ESP_LOGE(TAG, "Touch read failed: %s (0x%x)", esp_err_to_name(error), (unsigned)error);
        } else {
            esp_lcd_touch_point_data_t point = {0};
            uint8_t count = 0;
            error = esp_lcd_touch_get_data(touch, &point, &count, 1);
            if (error != ESP_OK) {
                ESP_LOGE(TAG, "Touch coordinate retrieval failed: %s (0x%x)",
                         esp_err_to_name(error), (unsigned)error);
            } else if (count > 0) {
                s_touch_was_pressed = true;
                ESP_LOGI(TAG, "TOUCH pressed x=%u y=%u strength=%u",
                         point.x, point.y, point.strength);
            } else if (s_touch_was_pressed) {
                s_touch_was_pressed = false;
                ESP_LOGI(TAG, "TOUCH released");
            }
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}
