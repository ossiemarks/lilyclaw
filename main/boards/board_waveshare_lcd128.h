#pragma once

/*
 * Waveshare ESP32-S3-LCD-1.28
 *
 * Ecran GC9A01 240x240 ROND sur bus SPI. PSRAM quad 2 Mo embarquee
 * (et non octale 8 Mo comme la T-Display S3), flash 16 Mo.
 * Un seul bouton (Boot). IMU QMI8658 sur I2C. Pas d'audio.
 *
 * Valeurs relevees sur la carte elle-meme (esptool + sonde I2C), et
 * recoupees avec les demos Waveshare : le wiki en ligne annonce GPIO2 pour
 * le retroeclairage, ce qui n'est vrai que pour la variante tactile.
 *
 * Attention : GPIO6 et GPIO7 portent le bus I2C sur cette carte, alors
 * qu'ils servent de CS/DC a l'ecran sur la T-Display S3.
 */

#define MIMI_BOARD_NAME          "Waveshare ESP32-S3-LCD-1.28"

/* --- Ecran : bus SPI --- */
#define MIMI_DISP_BUS_SPI        1

#define MIMI_DISP_WIDTH          240
#define MIMI_DISP_HEIGHT         240
#define MIMI_DISP_PIN_CS         9
#define MIMI_DISP_PIN_DC         8
#define MIMI_DISP_PIN_SCLK       10
#define MIMI_DISP_PIN_MOSI       11
#define MIMI_DISP_PIN_MISO       (-1)  /* non cable sur la variante sans tactile */
#define MIMI_DISP_PIN_RST        12
#define MIMI_DISP_PIN_BL         40
#define MIMI_DISP_SPI_HZ         (40 * 1000 * 1000)

/* Le panneau est circulaire : les coins sont masques par la lunette.
 * Le carre inscrit dans un cercle de 240 px fait 240/racine(2) ~= 169 px. */
#define MIMI_DISP_IS_ROUND       1
#define MIMI_DISP_SAFE_SIZE      169

/* --- Boutons : seul Boot est expose --- */
#define MIMI_BTN_LEFT            0     /* GPIO0 - Boot */
#define MIMI_BTN_RIGHT           (-1)  /* absent sur cette carte */

/* --- Batterie : pont diviseur 200k/100k, donc rapport 3 --- */
#define MIMI_BATT_ADC_PIN        1     /* GPIO1 = ADC1_CH0 sur ESP32-S3 */
#define MIMI_BATT_ADC_CHANNEL    ADC_CHANNEL_0
#define MIMI_BATT_DIVIDER_RATIO  3.0f

/* --- Reveil : Boot est le seul bouton disponible --- */
#define MIMI_SLEEP_WAKEUP_PIN    0

/* --- I2C partage (IMU QMI8658) --- */
#define MIMI_I2C_SDA_PIN         6
#define MIMI_I2C_SCL_PIN         7
#define MIMI_IMU_ADDR_LOW        0x6A
#define MIMI_IMU_ADDR_HIGH       0x6B  /* cet exemplaire repond sur 0x6B */
