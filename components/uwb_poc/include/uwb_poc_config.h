#pragma once

#include "driver/spi_master.h"
#include "uwb_poc_types.h"

/*
 * Update these pins based on actual Momentum Robotics PCB.
 * These are placeholders and must be verified against the schematic.
 */
#define UWB_POC_SPI_HOST SPI2_HOST
#define UWB_POC_PIN_MOSI 23
#define UWB_POC_PIN_MISO 19
#define UWB_POC_PIN_SCLK 18
#define UWB_POC_PIN_CS 5
#define UWB_POC_PIN_RST 27
#define UWB_POC_PIN_IRQ 34

#define UWB_POC_TX_ANT_DLY 16365
#define UWB_POC_RX_ANT_DLY 16365

#define UWB_POC_SPI_CLOCK_HZ (8 * 1000 * 1000)

#define UWB_POC_DEFAULT_NODE_ID 1
#define UWB_POC_DEFAULT_ROLE UWB_ROLE_TAG
#define UWB_POC_DEFAULT_CHANNEL 5
#define UWB_POC_DEFAULT_DATA_RATE 6800

#define UWB_POC_RANGING_TASK_STACK_BYTES 4096
#define UWB_POC_RANGING_TASK_PRIORITY 5
#define UWB_POC_DIAG_PRINT_PERIOD_MS 1000
