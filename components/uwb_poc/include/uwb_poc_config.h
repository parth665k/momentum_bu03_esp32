#pragma once

#include "driver/spi_master.h"
#include "sdkconfig.h"
#include "uwb_poc_types.h"

#define UWB_POC_SPI_HOST SPI2_HOST

#if defined(CONFIG_IDF_TARGET_ESP32S3)

/* LLC board - ESP32-S3 */

#define UWB_POC_PIN_MOSI 11
#define UWB_POC_PIN_MISO 38
#define UWB_POC_PIN_SCLK 12
#define UWB_POC_PIN_CS   10
#define UWB_POC_PIN_RST  21
#define UWB_POC_PIN_IRQ  7

#elif defined(CONFIG_IDF_TARGET_ESP32)

/* Original board - ESP32 */
#define UWB_POC_PIN_MOSI 23
#define UWB_POC_PIN_MISO 19
#define UWB_POC_PIN_SCLK 18
#define UWB_POC_PIN_CS   5
#define UWB_POC_PIN_RST  27
#define UWB_POC_PIN_IRQ  34

#elif defined(CONFIG_IDF_TARGET_ESP32C3)

/* ESP32-C3 SuperMini - avoid GPIO2/8/9 (strapping) and 18/19 (USB) */
#define UWB_POC_PIN_MOSI 6
#define UWB_POC_PIN_MISO 5
#define UWB_POC_PIN_SCLK 4
#define UWB_POC_PIN_CS   7
#define UWB_POC_PIN_RST  10
#define UWB_POC_PIN_IRQ  3

#else
#error "Unsupported ESP-IDF target for UWB POC"
#endif

#define UWB_POC_TX_ANT_DLY 16365
#define UWB_POC_RX_ANT_DLY 16365

#define UWB_POC_SPI_CLOCK_HZ (8 * 1000 * 1000)

/* menuconfig -> UWB POC. Anchors must be 1, 2, ... */
#define UWB_POC_DEFAULT_NODE_ID CONFIG_UWB_POC_NODE_ID
#define UWB_POC_ANCHOR_COUNT CONFIG_UWB_POC_ANCHOR_COUNT
#define UWB_POC_MAX_ANCHORS 8
#define UWB_POC_CAL_ANCHOR_ID 1       /* this anchor is calibrated together with the tag */
#define UWB_POC_TAG_SLOT_GAP_MS 20
#define UWB_POC_DEFAULT_ROLE UWB_ROLE_TAG
#define UWB_POC_DEFAULT_CHANNEL 5
#define UWB_POC_DEFAULT_DATA_RATE 6800

#define UWB_POC_RANGING_TASK_STACK_BYTES 4096
#define UWB_POC_RANGING_TASK_PRIORITY 5
#if CONFIG_FREERTOS_UNICORE
#define UWB_POC_RANGING_TASK_CORE 0
#else
#define UWB_POC_RANGING_TASK_CORE 1
#endif
#define UWB_POC_DIAG_PRINT_PERIOD_MS 1000
