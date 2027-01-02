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

/* MPU-6050 on the LLC board (S3 tag only), header IMUGPIO1. */
#if defined(CONFIG_IDF_TARGET_ESP32S3)
#define UWB_POC_IMU_ENABLED 1
#else
#define UWB_POC_IMU_ENABLED 0
#endif
#define UWB_POC_IMU_PIN_SDA 8
#define UWB_POC_IMU_PIN_SCL 9
#define UWB_POC_IMU_ADDR 0x68
#define UWB_POC_IMU_PERIOD_MS 20

#define UWB_POC_TX_ANT_DLY 16365
#define UWB_POC_RX_ANT_DLY 16365

/* Antenna delay temperature compensation. Units: delay counts per deg C
 * (1 count = 4.69 mm). 0 = off until measured on your boards. */
#define UWB_POC_TEMP_K_PER_C 0.0f
#define UWB_POC_TEMP_REF_C 35.0f /* saved delays are valid at this chip temperature */
#define UWB_POC_TEMP_PERIOD_MS 1000U

#define UWB_POC_SPI_CLOCK_HZ (8 * 1000 * 1000)

/*
 * Pick what THIS board is. This is the only line to change between builds.
 * Role and node id are derived from it.
 */
#define UWB_NODE_TAG     0
#define UWB_NODE_ANCHOR1 1
#define UWB_NODE_ANCHOR2 2
#define UWB_NODE_ANCHOR3 3

#define UWB_POC_NODE UWB_NODE_TAG /* or UWB_NODE_ANCHOR1/2/3 for anchors */

#if UWB_POC_NODE == UWB_NODE_TAG
#define UWB_POC_DEFAULT_ROLE UWB_ROLE_TAG
#define UWB_POC_DEFAULT_NODE_ID 1   /* tag id; anchors are addressed by their own id */
#define UWB_POC_NODE_NAME "TAG"
#elif UWB_POC_NODE == UWB_NODE_ANCHOR1
#define UWB_POC_DEFAULT_ROLE UWB_ROLE_ANCHOR
#define UWB_POC_DEFAULT_NODE_ID 1
#define UWB_POC_NODE_NAME "ANCHOR1"
#elif UWB_POC_NODE == UWB_NODE_ANCHOR2
#define UWB_POC_DEFAULT_ROLE UWB_ROLE_ANCHOR
#define UWB_POC_DEFAULT_NODE_ID 2
#define UWB_POC_NODE_NAME "ANCHOR2"
#elif UWB_POC_NODE == UWB_NODE_ANCHOR3
#define UWB_POC_DEFAULT_ROLE UWB_ROLE_ANCHOR
#define UWB_POC_DEFAULT_NODE_ID 3
#define UWB_POC_NODE_NAME "ANCHOR3"
#else
#error "UWB_POC_NODE must be UWB_NODE_TAG or UWB_NODE_ANCHOR1/2/3"
#endif

/*
 * Wi-Fi and dashboard settings. Only the tag joins Wi-Fi and reports.
 * Edit them here. To keep the password out of git, create
 * components/uwb_poc/include/uwb_poc_secrets.h (git-ignored, see
 * uwb_poc_secrets.h.example) and define any of these there instead.
 */
#if __has_include("uwb_poc_secrets.h")
#include "uwb_poc_secrets.h"
#endif


#ifndef UWB_POC_SERVER_IP
#define UWB_POC_SERVER_IP "192.168.1.9"       /* laptop running dashboard/server.py */
#endif
#ifndef UWB_POC_SERVER_PORT
#define UWB_POC_SERVER_PORT 4210               /* tag sends reports here */
#endif
#ifndef UWB_POC_CMD_PORT
#define UWB_POC_CMD_PORT 4211                  /* tag listens here; match --cmd-port */
#endif

/* NLOS score: 0 at or below LOS_DB, 1 at or above NLOS_DB. Logged only. */
#define UWB_POC_NLOS_GAP_LOS_DB 6.0f
#define UWB_POC_NLOS_GAP_NLOS_DB 10.0f

/* Antenna delay both nodes use in accuracy-logging mode. The saved calibrated
 * value in flash is left untouched. */
#define UWB_POC_LOG_ANT_DLY UWB_POC_TX_ANT_DLY

#define UWB_POC_ANCHOR_COUNT 3      /* the tag ranges anchors 1..3 in turn */
#define UWB_POC_MAX_ANCHORS 8
#define UWB_POC_CAL_ANCHOR_ID 1       /* this anchor is calibrated together with the tag */
#define UWB_POC_TAG_SLOT_GAP_MS 5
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
