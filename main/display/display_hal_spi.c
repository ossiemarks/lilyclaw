#include "display_hal.h"
#include "mimi_config.h"

#include "esp_log.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_gc9a01.h"
#include "driver/spi_master.h"
#include "driver/ledc.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include <string.h>

static const char *TAG = "disp_hal";

/* SPI2 est libre : le bus flash/PSRAM utilise SPI0/SPI1. */
#define DISP_SPI_HOST       SPI2_HOST
#define DISP_LEDC_TIMER     LEDC_TIMER_0
#define DISP_LEDC_CHANNEL   LEDC_CHANNEL_0
#define DISP_LEDC_DUTY_MAX  1023

static esp_lcd_panel_handle_t s_panel = NULL;

/* display_ui garde sa trame en PSRAM. Le pilote i80 de la T-Display S3 gerait
 * ce cas via psram_trans_align, option qui n'existe pas cote panel IO SPI :
 * le DMA refuse alors la source externe. On recopie donc les bandes par un
 * tampon interne compatible DMA.
 *
 * Le tampon est volontairement plus petit qu'une bande complete : la RAM
 * interne est la ressource rare sur cette carte, et la boucle de decoupage
 * ci-dessous gere sans probleme plusieurs passes par bande. */
#define DMA_BUF_LINES 10
#define DMA_BUF_PX  (MIMI_DISP_WIDTH * DMA_BUF_LINES)
static uint16_t *s_dma_buf;

static void backlight_init(void)
{
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = DISP_LEDC_TIMER,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer));

    ledc_channel_config_t chan = {
        .gpio_num = MIMI_DISP_PIN_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = DISP_LEDC_CHANNEL,
        .timer_sel = DISP_LEDC_TIMER,
        .duty = 0,
        .hpoint = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&chan));
}

esp_err_t display_hal_init(void)
{
    backlight_init();

    /* Bus SPI. MISO n'est pas cable sur la variante sans tactile : la carte
     * ne renvoie rien, on n'ecrit que vers le panneau. */
    spi_bus_config_t bus = {
        .sclk_io_num = MIMI_DISP_PIN_SCLK,
        .mosi_io_num = MIMI_DISP_PIN_MOSI,
        .miso_io_num = MIMI_DISP_PIN_MISO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        /* display_ui pousse des bandes de MIMI_DISP_BUF_LINES lignes depuis la
         * PSRAM, mais dimensionner le bus au strict necessaire fait echouer la
         * mise en file des transferts. On provisionne une trame entiere. */
        .max_transfer_sz = MIMI_DISP_WIDTH * MIMI_DISP_HEIGHT * sizeof(uint16_t),
    };
    ESP_ERROR_CHECK(spi_bus_initialize(DISP_SPI_HOST, &bus, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = MIMI_DISP_PIN_DC,
        .cs_gpio_num = MIMI_DISP_PIN_CS,
        .pclk_hz = MIMI_DISP_SPI_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(
        (esp_lcd_spi_bus_handle_t)DISP_SPI_HOST, &io_cfg, &io));

    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = MIMI_DISP_PIN_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
        .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_gc9a01(io, &panel_cfg, &s_panel));

    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));

    /* Panneau carre 240x240 monte droit : pas de swap_xy ni de set_gap,
     * contrairement a la T-Display S3 en paysage.
     *
     * En revanche le GC9A01 balaie ses colonnes dans le sens oppose a celui
     * attendu ici : sans miroir sur X l'image sort inversee gauche/droite.
     * L'inversion des couleurs reste necessaire, le panneau etant
     * normalement noir. */
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(s_panel, true));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(s_panel, true, false));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));

    s_dma_buf = heap_caps_malloc(DMA_BUF_PX * sizeof(uint16_t),
                                 MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s_dma_buf) {
        ESP_LOGE(TAG, "Tampon DMA interne (%u octets) non alloue",
                 (unsigned)(DMA_BUF_PX * sizeof(uint16_t)));
        return ESP_ERR_NO_MEM;
    }

    display_hal_backlight(true);

    ESP_LOGI(TAG, "Display GC9A01 %dx%d init OK (SPI%d, BL=GPIO%d)",
             MIMI_DISP_WIDTH, MIMI_DISP_HEIGHT, DISP_SPI_HOST + 1, MIMI_DISP_PIN_BL);
    return ESP_OK;
}

esp_err_t display_hal_flush(int x, int y, int w, int h, const uint16_t *data)
{
    if (!s_panel) return ESP_ERR_INVALID_STATE;
    if (w <= 0 || h <= 0) return ESP_OK;

    if (!s_dma_buf) {
        /* Sans tampon, on ne peut ni convertir ni sortir de PSRAM. */
        return esp_lcd_panel_draw_bitmap(s_panel, x, y, x + w, y + h, data);
    }

    /* On decoupe en tranches qui tiennent dans le tampon interne. La recopie
     * en profite pour inverser les deux octets de chaque pixel : le GC9A01
     * attend du RGB565 poids fort en tete, alors que l'ESP32 range ses
     * uint16_t en petit-boutiste. Sans cette conversion 0xF800 (rouge) part
     * en 0x00F8 et s'affiche bleu.
     *
     * Le bus i80 offre pour cela un drapeau swap_color_bytes ; le panel IO
     * SPI n'a pas d'equivalent (son lsb_first porte sur les bits, pas sur
     * les octets), d'ou cette conversion logicielle. Elle est gratuite en
     * pratique : la recopie vers le tampon DMA a lieu de toute facon. */
    int rows_per_chunk = DMA_BUF_PX / w;
    if (rows_per_chunk < 1) {
        rows_per_chunk = 1;   /* ligne plus large que le tampon : cas theorique */
    }

    for (int row = 0; row < h; row += rows_per_chunk) {
        int rows = h - row;
        if (rows > rows_per_chunk) {
            rows = rows_per_chunk;
        }
        size_t px = (size_t)w * rows;
        const uint16_t *src = data + (size_t)row * w;
        for (size_t i = 0; i < px; i++) {
            s_dma_buf[i] = __builtin_bswap16(src[i]);
        }

        esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, x, y + row,
                                                  x + w, y + row + rows, s_dma_buf);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

void display_hal_backlight(bool on)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, DISP_LEDC_CHANNEL, on ? DISP_LEDC_DUTY_MAX : 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, DISP_LEDC_CHANNEL);
}

void display_hal_sleep(void)
{
    if (s_panel) {
        esp_lcd_panel_disp_on_off(s_panel, false);
    }
    display_hal_backlight(false);
    ESP_LOGI(TAG, "Display sleep");
}

void display_hal_wake(void)
{
    display_hal_backlight(true);
    if (s_panel) {
        esp_lcd_panel_disp_on_off(s_panel, true);
    }
    ESP_LOGI(TAG, "Display wake");
}
