#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    UWB_ROLE_TAG = 0,
    UWB_ROLE_ANCHOR = 1,
} uwb_role_t;

typedef enum {
    UWB_POC_STATE_IDLE = 0,
    UWB_POC_STATE_INITIALIZED,
    UWB_POC_STATE_RUNNING,
    UWB_POC_STATE_ERROR,
} uwb_poc_state_t;

typedef struct {
    uint16_t node_id;
    uwb_role_t role;
    uint8_t channel;
    uint8_t data_rate;
} uwb_node_config_t;

typedef struct {
    uint16_t anchor_id;
    uint16_t tag_id;
    float distance_m;
    uint32_t timestamp_ms;
    bool valid;
    float nlos;      /* 0 = clear, 1 = blocked, -1 = not available */
    float gap_db;    /* total RX power minus first-path power */
    float pp_fp;     /* peak index minus first-path index, CIR samples */
} uwb_range_t;

typedef struct {
    bool spi_ok;
    bool gpio_ok;
    bool irq_ok;
    bool device_detected;
    uint32_t device_id;
    uwb_poc_state_t state;
    uwb_role_t role;
    uint32_t init_count;
    uint32_t reset_count;
    uint32_t tx_count;
    uint32_t rx_ok_count;
    uint32_t rx_timeout_count;
    uint32_t rx_error_count;
    uint32_t range_ok_count;
    uint32_t range_invalid_count;
    uint32_t last_range_ms;
    float last_range_m;
    /* Initiator-side exchange counters: the anchor sends Poll and Final. */
    uint32_t init_poll_count;       /* Polls attempted */
    uint32_t init_final_ok_count;   /* Resp received and Final transmitted */
    uint32_t init_final_late_count; /* Resp received but Final missed its slot */
    uint32_t init_resp_bad_count;   /* a frame arrived but it was not our Resp */
    uint16_t init_last_tag_id;      /* tag that answered most recently */
} uwb_diag_t;

/* Live antenna-delay calibration status (see uwb_poc_cal.c). */
typedef struct {
    uint16_t own_dly;   /* this node's antenna delay right now */
    uint16_t peer_dly;  /* tag: delay last reported by the anchor, 0 = unknown */
    float target_m;     /* true distance given by the dashboard, 0 = none */
    float avg_m;        /* mean of the last finished batch, < 0 = none yet */
    uint8_t state;      /* 0 idle, 1 tuning, 2 locked, 3 delay limit reached */
} uwb_cal_t;
