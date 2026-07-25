#pragma once

/*
 * LilyGo T-Display S3
 *
 * Ecran ST7789V 320x170 paysage sur bus Intel 8080 parallele 8 bits.
 * PSRAM octale 8 Mo, flash 16 Mo. Deux boutons (Boot + User).
 *
 * Valeurs historiques du projet, extraites de mimi_config.h sans modification
 * lors de l'introduction du support multi-cartes.
 */

#define MIMI_BOARD_NAME          "LilyGo T-Display S3"

/* --- Ecran : bus I80 parallele --- */
#define MIMI_DISP_BUS_I80        1

#define MIMI_DISP_WIDTH          320
#define MIMI_DISP_HEIGHT         170
#define MIMI_DISP_PIN_CS         6
#define MIMI_DISP_PIN_DC         7
#define MIMI_DISP_PIN_RST        5
#define MIMI_DISP_PIN_WR         8
#define MIMI_DISP_PIN_RD         9
#define MIMI_DISP_PIN_BL         38
#define MIMI_DISP_PIN_POWER      15
#define MIMI_DISP_PIN_D0         39
#define MIMI_DISP_PIN_D1         40
#define MIMI_DISP_PIN_D2         41
#define MIMI_DISP_PIN_D3         42
#define MIMI_DISP_PIN_D4         45
#define MIMI_DISP_PIN_D5         46
#define MIMI_DISP_PIN_D6         47
#define MIMI_DISP_PIN_D7         48

/* Le panneau n'est pas rond : toute la surface est exploitable. */
#define MIMI_DISP_IS_ROUND       0

/* --- Boutons --- */
#define MIMI_BTN_LEFT            0    /* GPIO0  - Boot */
#define MIMI_BTN_RIGHT           14   /* GPIO14 - User */

/* --- Batterie --- */
#define MIMI_BATT_ADC_PIN        4     /* GPIO4 = ADC1_CH3 sur ESP32-S3 */
#define MIMI_BATT_ADC_CHANNEL    ADC_CHANNEL_3
#define MIMI_BATT_DIVIDER_RATIO  2.0f  /* facteur du pont diviseur */

/* --- Reveil --- */
#define MIMI_SLEEP_WAKEUP_PIN    14
