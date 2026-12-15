/*
 * WS2812B frame output through the ESP-IDF 5.x RMT TX driver.
 *
 * One RMT channel + byte encoder is created at init; every
 * ws2812_show_frame() encodes the chain's bytes and waits for the transfer to
 * finish, which takes ~30 us per pixel at 800 kHz.  The 64-pixel matrix
 * therefore costs about 1.9 ms per frame, leaving most of the 25 ms render
 * budget free for BLE; the single pixel on the ESP32-C3 is effectively free.
 */
#include "ws2812.h"

#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "soc/gpio_num.h"

static const char *TAG = "ws2812";

/* 10 MHz resolution -> one tick is 0.1 us. */
#define WS2812_RESOLUTION_HZ (10 * 1000 * 1000)

const rgb_t RGB_BLACK = { 0, 0, 0 };

static rmt_channel_handle_t s_channel = NULL;
static rmt_encoder_handle_t s_encoder = NULL;
static SemaphoreHandle_t s_tx_lock = NULL;
static int s_gpio = -1;
static int s_count = 1;
static uint8_t s_payload[3 * WS2812_MAX_PIXELS];
static rgb_t s_last = { 0, 0, 0 };

/** WS2812B bit timings, WS2812B: T0H 0.4 us, T0L 0.85 us, T1H 0.8 us, T1L 0.45 us. */
static const rmt_symbol_word_t WS2812_ZERO = {
    .level0 = 1,
    .duration0 = 4,
    .level1 = 0,
    .duration1 = 8,
};
static const rmt_symbol_word_t WS2812_ONE = {
    .level0 = 1,
    .duration0 = 8,
    .level1 = 0,
    .duration1 = 4,
};

esp_err_t ws2812_init(int gpio, int count)
{
    if (s_channel != NULL) {
        return gpio == s_gpio ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    if (gpio < 0 || gpio >= GPIO_NUM_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (count < 1) {
        count = 1;
    }
    if (count > WS2812_MAX_PIXELS) {
        count = WS2812_MAX_PIXELS;
    }

    rmt_tx_channel_config_t channel_cfg = {
        .gpio_num = (gpio_num_t)gpio,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = WS2812_RESOLUTION_HZ,
        /* The driver ping-pongs through the payload in blocks of RMT words.
         * The C3 needs only one 48-word block for its single pixel; the S3
         * keeps a 64-symbol block so its 64-pixel frame needs no DMA. */
#if defined(CONFIG_IDF_TARGET_ESP32C3)
        .mem_block_symbols = 48,
#else
        .mem_block_symbols = 64,
#endif
        .trans_queue_depth = 4,
    };
    ESP_RETURN_ON_ERROR(rmt_new_tx_channel(&channel_cfg, &s_channel), TAG, "tx channel");
    ESP_RETURN_ON_ERROR(rmt_enable(s_channel), TAG, "enable");

    rmt_bytes_encoder_config_t encoder_cfg = {
        .bit0 = WS2812_ZERO,
        .bit1 = WS2812_ONE,
        .flags = { .msb_first = 1 },
    };
    ESP_RETURN_ON_ERROR(rmt_new_bytes_encoder(&encoder_cfg, &s_encoder), TAG, "byte encoder");

    s_tx_lock = xSemaphoreCreateMutex();
    if (s_tx_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    s_gpio = gpio;
    s_count = count;
    ESP_LOGI(TAG, "WS2812 ready on GPIO%d (%d pixel(s))", gpio, count);
    return ESP_OK;
}

int ws2812_gpio(void)
{
    return s_gpio;
}

int ws2812_count(void)
{
    return s_count;
}

esp_err_t ws2812_show_frame(const rgb_t *pixels, size_t count)
{
    if (s_channel == NULL || s_encoder == NULL || s_tx_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (pixels == NULL || count == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (count > (size_t)s_count) {
        count = (size_t)s_count;
    }

    if (xSemaphoreTake(s_tx_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    /* Wire order differs between LED batches; Kconfig selects the default
     * for the target board (RGB for the S3 matrix, GRB for the C3 LED). */
    for (size_t i = 0; i < count; i++) {
#if defined(CONFIG_NOTIFIER_COLOR_ORDER_GRB)
        s_payload[i * 3 + 0] = pixels[i].g;
        s_payload[i * 3 + 1] = pixels[i].r;
        s_payload[i * 3 + 2] = pixels[i].b;
#elif defined(CONFIG_NOTIFIER_COLOR_ORDER_GBR)
        s_payload[i * 3 + 0] = pixels[i].g;
        s_payload[i * 3 + 1] = pixels[i].b;
        s_payload[i * 3 + 2] = pixels[i].r;
#elif defined(CONFIG_NOTIFIER_COLOR_ORDER_BRG)
        s_payload[i * 3 + 0] = pixels[i].b;
        s_payload[i * 3 + 1] = pixels[i].r;
        s_payload[i * 3 + 2] = pixels[i].g;
#else
        s_payload[i * 3 + 0] = pixels[i].r;
        s_payload[i * 3 + 1] = pixels[i].g;
        s_payload[i * 3 + 2] = pixels[i].b;
#endif
    }

    rmt_transmit_config_t tx_cfg = { .loop_count = 0 };
    esp_err_t err = rmt_transmit(s_channel, s_encoder, s_payload, count * 3, &tx_cfg);
    if (err == ESP_OK) {
        err = rmt_tx_wait_all_done(s_channel, 50);
    }
    if (err == ESP_OK) {
        s_last = pixels[0];
    }
    xSemaphoreGive(s_tx_lock);
    return err;
}

esp_err_t ws2812_show(rgb_t color)
{
    rgb_t pixels[WS2812_MAX_PIXELS];
    for (int i = 0; i < WS2812_MAX_PIXELS; i++) {
        pixels[i] = color;
    }
    /* show_frame clamps to the configured chain length. */
    return ws2812_show_frame(pixels, (size_t)s_count);
}

rgb_t ws2812_last(void)
{
    return s_last;
}

rgb_t rgb_from_int(int32_t value)
{
    rgb_t out;
    if (value < 0) {
        return RGB_BLACK;
    }
    out.r = (uint8_t)((value >> 16) & 0xFF);
    out.g = (uint8_t)((value >> 8) & 0xFF);
    out.b = (uint8_t)(value & 0xFF);
    return out;
}

rgb_t rgb_scale(rgb_t c, uint8_t scale)
{
    rgb_t out;
    /* (c * (scale + 1)) >> 8 maps 255 -> 255.  Round instead of truncating:
     * at dim idle levels truncation drops channels to 0 unevenly, which
     * shifts the perceived hue (green survives longer than blue). */
    out.r = (uint8_t)(((uint16_t)c.r * (uint16_t)(scale + 1) + 128) >> 8);
    out.g = (uint8_t)(((uint16_t)c.g * (uint16_t)(scale + 1) + 128) >> 8);
    out.b = (uint8_t)(((uint16_t)c.b * (uint16_t)(scale + 1) + 128) >> 8);
    return out;
}

rgb_t rgb_lerp(rgb_t a, rgb_t b, uint8_t t)
{
    rgb_t out;
    out.r = (uint8_t)((int32_t)a.r + (((int32_t)b.r - a.r) * t) / 255);
    out.g = (uint8_t)((int32_t)a.g + (((int32_t)b.g - a.g) * t) / 255);
    out.b = (uint8_t)((int32_t)a.b + (((int32_t)b.b - a.b) * t) / 255);
    return out;
}
