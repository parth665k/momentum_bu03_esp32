#include <math.h>
#include "uwb_poc.h"

#include <stdbool.h>
#include <string.h>

#include "deca_device_api.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "uwb_poc_config.h"
#include "uwb_poc_internal.h"
#include "uwb_port.h"

static const char *TAG = "UWB_RANGE";

static SemaphoreHandle_t s_range_mutex;
static uwb_range_t s_latest_range;
static volatile uwb_poc_range_cb_t s_range_cb;

static TaskHandle_t s_ranging_task_handle;
static volatile bool s_ranging_stop_requested;
static uwb_role_t s_ranging_role = UWB_ROLE_TAG;

/* Anchor id of the exchange (tag: taken from the last POLL, anchor: own id).
 * 0 = no anchor heard yet. Written by the ranging task only. */
static uint16_t s_last_anchor_id;

/* Written from the command task, consumed by the ranging task. Off at boot. */
static volatile bool s_survey_on;
static volatile uint16_t s_log_anchor; /* accuracy logging, 0 = off */
static volatile uint16_t s_pending_dly[UWB_POC_ANCHOR_COUNT + 1];
static volatile uwb_survey_cb_t s_survey_cb;

#define UWB_FRAME_MAGIC0 0x4DU
#define UWB_FRAME_MAGIC1 0x55U
#define UWB_FRAME_TYPE_POLL 0x01U
#define UWB_FRAME_TYPE_RESP 0x02U
#define UWB_FRAME_TYPE_FINAL 0x03U
#define UWB_FRAME_TYPE_REQ 0x04U   /* tag -> one anchor: "your turn" */
#define UWB_FRAME_TYPE_SURVEY 0x05U /* tag -> anchor: range the anchor in ARG */
#define UWB_FRAME_TYPE_REPORT 0x06U /* anchor -> tag: survey result */
#define UWB_FRAME_TYPE_SETDLY 0x07U /* tag -> anchor: store the delay in ARG */
#define UWB_FRAME_HEADER_LEN 8U
#define UWB_FRAME_CMD_LEN 10U
#define UWB_FRAME_REPORT_LEN 16U
#define UWB_FRAME_IDX_ARG 8U
#define UWB_SURVEY_WAIT_MS 40U
#define UWB_FRAME_RESP_LEN 11U
#define UWB_FRAME_FINAL_LEN 22U
#define UWB_FRAME_IDX_MAGIC0 0U
#define UWB_FRAME_IDX_MAGIC1 1U
#define UWB_FRAME_IDX_TYPE 2U
#define UWB_FRAME_IDX_SEQ 3U
#define UWB_FRAME_IDX_TAG_ID 4U
#define UWB_FRAME_IDX_ANCHOR_ID 6U
#define UWB_FRAME_IDX_POLL_TX_TS 8U
#define UWB_FRAME_IDX_RESP_RX_TS 12U
#define UWB_FRAME_IDX_FINAL_TX_TS 16U
#define UWB_FRAME_IDX_CMD_DLY 8U    /* RESP: delay the anchor should use */
#define UWB_FRAME_IDX_CMD_FLAGS 10U /* RESP: UWB_CAL_FLAG_* */
#define UWB_FRAME_IDX_INIT_DLY 20U  /* FINAL: delay the anchor used for this exchange */
#define UWB_RANGE_STALE_MS 200U

#define UWB_RX_TIMEOUT_UUS 10000U
#define UWB_RX_AFTER_TX_DELAY_UUS 150U
#define UWB_ANCHOR_FINAL_DELAY_US 2500U
#define UWB_RANGE_WAIT_MAX_MS 50U
#define UWB_SPEED_OF_LIGHT_MPS 299702547.0

static bool uwb_poc_range_ensure_mutex(void)
{
    if (s_range_mutex == NULL) {
        s_range_mutex = xSemaphoreCreateMutex();
    }

    return s_range_mutex != NULL;
}

static void uwb_poc_range_lock(void)
{
    if (uwb_poc_range_ensure_mutex()) {
        (void)xSemaphoreTake(s_range_mutex, portMAX_DELAY);
    }
}

static void uwb_poc_range_unlock(void)
{
    if (s_range_mutex != NULL) {
        (void)xSemaphoreGive(s_range_mutex);
    }
}

static void uwb_frame_put_u16(uint8_t *frame, uint16_t offset, uint16_t value)
{
    frame[offset] = (uint8_t)(value & 0xFFU);
    frame[offset + 1U] = (uint8_t)((value >> 8U) & 0xFFU);
}

static uint16_t uwb_frame_get_u16(const uint8_t *frame, uint16_t offset)
{
    return (uint16_t)frame[offset] | ((uint16_t)frame[offset + 1U] << 8U);
}

static void uwb_frame_put_u32(uint8_t *frame, uint16_t offset, uint32_t value)
{
    frame[offset] = (uint8_t)(value & 0xFFU);
    frame[offset + 1U] = (uint8_t)((value >> 8U) & 0xFFU);
    frame[offset + 2U] = (uint8_t)((value >> 16U) & 0xFFU);
    frame[offset + 3U] = (uint8_t)((value >> 24U) & 0xFFU);
}

static uint32_t uwb_frame_get_u32(const uint8_t *frame, uint16_t offset)
{
    return (uint32_t)frame[offset] |
           ((uint32_t)frame[offset + 1U] << 8U) |
           ((uint32_t)frame[offset + 2U] << 16U) |
           ((uint32_t)frame[offset + 3U] << 24U);
}

static void uwb_frame_init(uint8_t *frame,
                           uint8_t type,
                           uint8_t seq,
                           uint16_t tag_id,
                           uint16_t anchor_id)
{
    frame[UWB_FRAME_IDX_MAGIC0] = UWB_FRAME_MAGIC0;
    frame[UWB_FRAME_IDX_MAGIC1] = UWB_FRAME_MAGIC1;
    frame[UWB_FRAME_IDX_TYPE] = type;
    frame[UWB_FRAME_IDX_SEQ] = seq;
    uwb_frame_put_u16(frame, UWB_FRAME_IDX_TAG_ID, tag_id);
    uwb_frame_put_u16(frame, UWB_FRAME_IDX_ANCHOR_ID, anchor_id);
}

static bool uwb_frame_matches(const uint8_t *frame, uint8_t type, uint8_t seq)
{
    return frame[UWB_FRAME_IDX_MAGIC0] == UWB_FRAME_MAGIC0 &&
           frame[UWB_FRAME_IDX_MAGIC1] == UWB_FRAME_MAGIC1 &&
           frame[UWB_FRAME_IDX_TYPE] == type &&
           frame[UWB_FRAME_IDX_SEQ] == seq;
}

static uint64_t uwb_get_rx_timestamp_u64(void)
{
    uint8_t ts[5] = {0};
    uint64_t value = 0;

    dwt_readrxtimestamp(ts, DWT_COMPAT_NONE);
    for (int i = 4; i >= 0; --i) {
        value <<= 8;
        value |= ts[i];
    }

    return value;
}

typedef struct {
    float gap_db;
    float pp_fp;
} uwb_rx_quality_t;

/* Worst of the two frames of the last exchange; gap_db < 0 = none. */
static uwb_rx_quality_t s_quality = { -1.0f, 0.0f };

/* Call right after a good RX, before the receiver is re-enabled. */
static void uwb_read_rx_quality(void)
{
    dwt_nlos_alldiag_t d = { .diag_type = IPATOV };
    dwt_nlos_ipdiag_t ip = { 0 };
    if (dwt_nlos_alldiag(&d) != DWT_SUCCESS) {
        return;
    }
    dwt_nlos_ipdiag(&ip);

    /* F1..F3 have 2 fraction bits. N, D and A cancel in (RX - first path). */
    const float f1 = d.F1 / 4.0f, f2 = d.F2 / 4.0f, f3 = d.F3 / 4.0f;
    const float fp = f1 * f1 + f2 * f2 + f3 * f3;
    if (fp <= 0.0f || d.cir_power == 0U) {
        return;
    }
    const float gap = 10.0f * log10f((float)d.cir_power * 2097152.0f / fp);
    if (gap > s_quality.gap_db) {
        s_quality.gap_db = gap;
        s_quality.pp_fp = ((float)ip.index_pp_u32 - (float)ip.index_fp_u32) / 64.0f;
    }
}

static float uwb_nlos_score(float gap_db)
{
    if (gap_db < 0.0f) {
        return -1.0f;
    }
    const float p = (gap_db - UWB_POC_NLOS_GAP_LOS_DB) /
                    (UWB_POC_NLOS_GAP_NLOS_DB - UWB_POC_NLOS_GAP_LOS_DB);
    return p < 0.0f ? 0.0f : (p > 1.0f ? 1.0f : p);
}

static void uwb_poc_ranging_set_latest(float distance_m, bool valid, uint16_t anchor_id)
{
    uwb_range_t snapshot;

    uwb_poc_range_lock();
    s_latest_range.anchor_id = anchor_id;
    s_latest_range.tag_id = UWB_POC_DEFAULT_NODE_ID;
    s_latest_range.distance_m = distance_m;
    s_latest_range.timestamp_ms = uwb_port_get_time_ms();
    s_latest_range.valid = valid;
    s_latest_range.gap_db = s_quality.gap_db;
    s_latest_range.pp_fp = s_quality.pp_fp;
    s_latest_range.nlos = uwb_nlos_score(s_quality.gap_db);
    snapshot = s_latest_range;
    uwb_poc_range_unlock();

    uwb_poc_diag_update_range(distance_m, valid);

    uwb_poc_range_cb_t cb = s_range_cb;
    if (cb != NULL) {
        cb(&snapshot);
    }
}

static void uwb_poc_ranging_set_invalid(void)
{
    uwb_poc_ranging_set_latest(0.0f, false, s_last_anchor_id);
}

static void uwb_clear_events(void)
{
    dwt_writesysstatuslo(DWT_INT_TXFRS_BIT_MASK |
                         SYS_STATUS_ALL_RX_GOOD |
                         SYS_STATUS_ALL_RX_TO |
                         SYS_STATUS_ALL_RX_ERR);
}

static bool uwb_wait_for_status(uint32_t mask, uint32_t *status_out)
{
    const uint32_t started_ms = uwb_port_get_time_ms();

    while (!s_ranging_stop_requested) {
        /* Check first so an already-latched event cannot be missed. */
        uint32_t status = dwt_readsysstatuslo();
        if ((status & mask) != 0U) {
            if (status_out != NULL) {
                *status_out = status;
            }
            return true;
        }

        const uint32_t elapsed_ms = uwb_port_get_time_ms() - started_ms;
        if (elapsed_ms >= UWB_RANGE_WAIT_MAX_MS) {
            if (status_out != NULL) {
                *status_out = status;
            }
            return false;
        }

        /* Sleep until the BU03 IRQ edge, with a bounded timeout as a safeguard. */
        (void)uwb_port_irq_wait(UWB_RANGE_WAIT_MAX_MS - elapsed_ms);
    }

    return false;
}
static uint32_t s_stuck_count;

static void uwb_recover_radio(void)
{
    s_stuck_count++;

    /* Safe to log here: we are already recovering, nothing is time critical. */
    ESP_LOGW(TAG, "radio stuck #%lu: devid=0x%08lX status_lo=0x%08lX status_hi=0x%08lX",
             (unsigned long)s_stuck_count,
             (unsigned long)dwt_readdevid(),
             (unsigned long)dwt_readsysstatuslo(),
             (unsigned long)dwt_readsysstatushi());

    /* Level 1: turn the transceiver off and clear latched events. */
    dwt_forcetrxoff();
    uwb_clear_events();

    /* Level 2: if that did not help 3 times in a row, reset the chip and reconfigure it, same as boot. */
    if (s_stuck_count >= 3U) {
        ESP_LOGW(TAG, "radio still stuck, doing full reinit");
        uwb_port_reset();
        if (uwb_poc_driver_init() != ESP_OK ||
            uwb_poc_apply_default_config() != ESP_OK) {
            ESP_LOGE(TAG, "reinit failed");
        }
        s_stuck_count = 0;
    }
}

/*
 * Link watchdog and radio health.
 *
 * uwb_recover_radio() only runs when the DW3000 reports nothing at all. When
 * the anchor's radio goes bad it still reports TX done and RX timeouts, so it
 * is never "stuck" in that sense while the link is dead. The watchdog instead
 * asks: has a full exchange completed recently? If not, it first re-locks the
 * PLL (light fix, keeps the configuration), and only if that does not bring
 * the link back does it reset and reconfigure the chip.
 *
 * The anchor also checks its PLL lock flag and chip temperature once a second
 * and re-locks the PLL before the link drops.
 *
 * Everything here runs between exchanges, never inside the RESP -> FINAL window.
 */
#define UWB_LINK_WD_MIN_MS 1000U
#define UWB_LINK_WD_MAX_MS 8000U
#define UWB_HEALTH_PERIOD_MS 1000U
#define UWB_TEMP_RECAL_C 10.0f      /* re-cal PLL if chip temp moved this much */
#define UWB_PLL_LOCK_FLAG 0x2U      /* PLL_STATUS_PLL_LOCK_FLAG_BIT_MASK */

static uint32_t s_last_good_ms;               /* last completed exchange */
static uint32_t s_wd_period_ms = UWB_LINK_WD_MIN_MS;
static uint32_t s_err_since_good;             /* RX errors since last good exchange */
static uint32_t s_last_err_status;            /* status_lo of the latest RX error */
static uint32_t s_link_resets;
static uint32_t s_soft_tries;                 /* PLL re-locks since last good exchange */
static uint32_t s_last_health_ms;
static float s_temp_at_cal = -1000.0f;
static uint32_t s_pll_relocks;

static void uwb_link_mark_good(void)
{
    s_last_good_ms = uwb_port_get_time_ms();
    s_wd_period_ms = UWB_LINK_WD_MIN_MS;
    s_err_since_good = 0;
    s_soft_tries = 0;
}

static float uwb_read_temp_c(void)
{
    const uint16_t tv = dwt_readtempvbat();
    return dwt_convertrawtemperature((uint8_t)(tv >> 8));
}

/* Re-calibrate and re-lock the PLL. Turns the transceiver off first. */
static bool uwb_pll_relock(const char *why)
{
    dwt_forcetrxoff();
    const bool ok = (dwt_pll_cal() == DWT_SUCCESS);
    uwb_clear_events();
    s_temp_at_cal = uwb_read_temp_c();
    s_pll_relocks++;
    ESP_LOGW(TAG, "PLL re-lock #%lu (%s): %s, pll_status=0x%04lX temp=%.1f C",
             (unsigned long)s_pll_relocks, why, ok ? "ok" : "FAILED",
             (unsigned long)dwt_readpllstatus(), (double)s_temp_at_cal);
    return ok;
}

static void uwb_link_watchdog(void)
{
    const uint32_t now = uwb_port_get_time_ms();
    if ((now - s_last_good_ms) < s_wd_period_ms) {
        return;
    }

    s_link_resets++;
    /* Safe to log: the link is already down, nothing is time critical. */
    ESP_LOGW(TAG,
             "link lost %lu ms: rx_err_since_good=%lu last_err_lo=0x%08lX "
             "status_lo=0x%08lX status_hi=0x%08lX pll_status=0x%04lX temp=%.1f C",
             (unsigned long)(now - s_last_good_ms),
             (unsigned long)s_err_since_good,
             (unsigned long)s_last_err_status,
             (unsigned long)dwt_readsysstatuslo(),
             (unsigned long)dwt_readsysstatushi(),
             (unsigned long)dwt_readpllstatus(),
             (double)uwb_read_temp_c());

    /* Step 1: light fix, re-lock the PLL once and give it one period. */
    if (s_soft_tries == 0U) {
        s_soft_tries++;
        (void)uwb_pll_relock("link lost");
        s_last_good_ms = uwb_port_get_time_ms();
        return;
    }

    /* Step 2: the re-lock did not bring the link back, reset and reconfigure. */
    ESP_LOGW(TAG, "PLL re-lock did not help, full reinit #%lu", (unsigned long)s_link_resets);
    dwt_forcetrxoff();
    uwb_port_reset();
    if (uwb_poc_driver_init() != ESP_OK ||
        uwb_poc_apply_default_config() != ESP_OK) {
        ESP_LOGE(TAG, "link reinit failed");
    }
    uwb_clear_events();
    s_temp_at_cal = uwb_read_temp_c();
    s_soft_tries = 0;

    /* Back off if the peer is simply absent, so we do not reinit every second forever. */
    s_last_good_ms = uwb_port_get_time_ms();
    s_err_since_good = 0;
    if (s_wd_period_ms < UWB_LINK_WD_MAX_MS) {
        s_wd_period_ms *= 2U;
    }
}

/* Anchor only: catch a PLL problem before the link drops. */
static void uwb_health_check(void)
{
    const uint32_t now = uwb_port_get_time_ms();
    if ((now - s_last_health_ms) < UWB_HEALTH_PERIOD_MS) {
        return;
    }
    s_last_health_ms = now;

    const float temp = uwb_read_temp_c();
    if (s_temp_at_cal < -999.0f) {
        s_temp_at_cal = temp;   /* first reading after boot */
    }

    if ((dwt_readpllstatus() & UWB_PLL_LOCK_FLAG) == 0U) {
        (void)uwb_pll_relock("lock flag clear");
        return;
    }

    const float dt = temp - s_temp_at_cal;
    if (dt > UWB_TEMP_RECAL_C || dt < -UWB_TEMP_RECAL_C) {
        (void)uwb_pll_relock("temperature drift");
    }
}

static bool uwb_send_frame(uint8_t *frame,
                           uint16_t payload_len,
                           uint8_t tx_mode)
{
    if (dwt_writetxdata(payload_len, frame, 0) != DWT_SUCCESS) {
        ESP_LOGE(TAG, "dwt_writetxdata failed");
        return false;
    }

    dwt_writetxfctrl(payload_len + FCS_LEN, 0, 1);

    uint32_t status_before = dwt_readsysstatuslo();

    if (dwt_starttx(tx_mode) != DWT_SUCCESS) {
        uint32_t status_after = dwt_readsysstatuslo();

        ESP_LOGE(TAG,
                "TX START FAILED: mode=0x%02X status_before=0x%08lX status_after=0x%08lX",
                tx_mode,
                (unsigned long)status_before,
                (unsigned long)status_after);

        return false;
    }

    uwb_poc_diag_inc_tx();

    /*
     * Always acknowledge TXFRS before waiting for a response. With the
     * BU03 IRQ active-high, leaving TXFRS uncleared holds IRQ high and a
     * subsequent RX event would not create a new rising edge.
     */
    uint32_t status = 0;
    if (!uwb_wait_for_status(DWT_INT_TXFRS_BIT_MASK, &status)) {
        ESP_LOGW(TAG, "TX done wait timeout status=0x%08lx", (unsigned long)status);
        return false;
    }

    dwt_writesysstatuslo(DWT_INT_TXFRS_BIT_MASK);
    return true;
}

static bool uwb_wait_for_rx(uint32_t *status_out)
{
    const uint32_t rx_mask = DWT_INT_RXFCG_BIT_MASK |
                             SYS_STATUS_ALL_RX_TO |
                             SYS_STATUS_ALL_RX_ERR;

    uint32_t status = 0;
    bool got_status = uwb_wait_for_status(rx_mask, &status);
    if (status_out != NULL) {
        *status_out = status;
    }

    if (!got_status) {
    uwb_poc_diag_inc_rx_timeout();
    if (!s_ranging_stop_requested) {
        uwb_recover_radio();
    }
    return false;
    }

    s_stuck_count = 0;   /* the chip answered, so it is not stuck */

    if ((status & DWT_INT_RXFCG_BIT_MASK) != 0U) {
        uwb_poc_diag_inc_rx_ok();
        return true;
    }

    if ((status & SYS_STATUS_ALL_RX_TO) != 0U) {
        uwb_poc_diag_inc_rx_timeout();
    } else {
        uwb_poc_diag_inc_rx_error();
        s_last_err_status = status;
        s_err_since_good++;
    }

    dwt_writesysstatuslo(status & (SYS_STATUS_ALL_RX_TO | SYS_STATUS_ALL_RX_ERR));
    return false;
}

/* Anchor: listen until the tag asks for this anchor. Everything else on air
 * (other anchors' exchanges) is ignored without counting an error. */
static bool uwb_anchor_wait_for_req(uint8_t *seq, uint8_t *type, uint16_t *arg)
{
    uint8_t req[UWB_FRAME_CMD_LEN] = {0};

    uwb_clear_events();
    dwt_setrxtimeout(UWB_RX_TIMEOUT_UUS);
    if (dwt_rxenable(DWT_START_RX_IMMEDIATE) != DWT_SUCCESS) {
        ESP_LOGE(TAG, "dwt_rxenable failed");
        uwb_poc_diag_inc_rx_error();
        vTaskDelay(pdMS_TO_TICKS(20));
        return false;
    }

    uint32_t status = 0;
    if (!uwb_wait_for_rx(&status)) {
        return false;
    }

    dwt_readrxdata(req, sizeof(req), 0);
    dwt_writesysstatuslo(status & SYS_STATUS_ALL_RX_GOOD);

    if (!uwb_frame_matches(req, req[UWB_FRAME_IDX_TYPE], req[UWB_FRAME_IDX_SEQ]) ||
        (req[UWB_FRAME_IDX_TYPE] != UWB_FRAME_TYPE_REQ &&
         req[UWB_FRAME_IDX_TYPE] != UWB_FRAME_TYPE_SURVEY &&
         req[UWB_FRAME_IDX_TYPE] != UWB_FRAME_TYPE_SETDLY) ||
        uwb_frame_get_u16(req, UWB_FRAME_IDX_ANCHOR_ID) != UWB_POC_DEFAULT_NODE_ID) {
        return false;
    }

    *seq = req[UWB_FRAME_IDX_SEQ];
    *type = req[UWB_FRAME_IDX_TYPE];
    *arg = uwb_frame_get_u16(req, UWB_FRAME_IDX_ARG);
    return true;
}

static uint32_t s_sts_rejects;

/* False when the STS of the last good frame scored too low to trust its
 * timestamp. Call before the receiver is re-enabled. */
static bool uwb_sts_ok(void)
{
    int16_t index = 0;
    if (dwt_readstsquality(&index, 0) >= 0) {
        return true;
    }
    s_sts_rejects++;
    uwb_poc_diag_inc_rx_error();
    return false;
}

/* Between exchanges only: temperature compensation and a status line. */
static void uwb_temp_tick(void)
{
    static uint32_t last_ms, ticks;
    const uint32_t now = uwb_port_get_time_ms();
    if ((now - last_ms) < UWB_POC_TEMP_PERIOD_MS) {
        return;
    }
    last_ms = now;

    const float temp = uwb_read_temp_c();
    uwb_poc_cal_set_temperature(temp);
    if (++ticks % 10U == 0U) {
        ESP_LOGI(TAG, "temp=%.1f C delay base=%u radio=%u sts_rejects=%lu",
                 (double)temp, (unsigned)uwb_poc_cal_delay(),
                 (unsigned)uwb_poc_cal_radio_delay(), (unsigned long)s_sts_rejects);
    }
}

/*
 * Anchor: when asked by the tag, sends Poll, receives Resp, sends a delayed
 * Final with its three timestamps. The distance is computed by the tag.
 */
static bool uwb_exchange(uint16_t target, uint8_t seq, bool survey,
                         float *out_m, uint16_t *out_peer_dly);

/* Anchor: act as the tag toward another anchor and send the result to the tag. */
static void uwb_anchor_survey(uint16_t peer, uint8_t seq)
{
    float m = 0.0f;
    uint16_t peer_dly = 0;
    if (!uwb_exchange(peer, seq, true, &m, &peer_dly)) {
        return;
    }
    uint8_t rep[UWB_FRAME_REPORT_LEN] = {0};
    uwb_frame_init(rep, UWB_FRAME_TYPE_REPORT, seq, 0, UWB_POC_DEFAULT_NODE_ID);
    uwb_frame_put_u32(rep, 8U, (uint32_t)(m * 1000.0f));
    uwb_frame_put_u16(rep, 12U, uwb_poc_cal_delay());
    uwb_frame_put_u16(rep, 14U, peer_dly);
    esp_rom_delay_us(1500); /* let the tag get back into RX */
    uwb_clear_events();
    (void)uwb_send_frame(rep, sizeof(rep), DWT_START_TX_IMMEDIATE);
}

static void uwb_anchor_step(void)
{
    uint8_t poll[UWB_FRAME_HEADER_LEN] = {0};
    uint8_t resp[UWB_FRAME_RESP_LEN] = {0};
    uint8_t final[UWB_FRAME_FINAL_LEN] = {0};
    uint8_t seq = 0;

    uint8_t type = 0;
    uint16_t arg = 0;
    if (!uwb_anchor_wait_for_req(&seq, &type, &arg)) {
        return;
    }
    if (type == UWB_FRAME_TYPE_SURVEY) {
        uwb_anchor_survey(arg, seq);
        return;
    }
    if (type == UWB_FRAME_TYPE_SETDLY) {
        uwb_poc_cal_follower_on_resp(arg, UWB_CAL_FLAG_APPLY | UWB_CAL_FLAG_SAVE);
        return;
    }

    uwb_frame_init(poll,
                   UWB_FRAME_TYPE_POLL,
                   seq,
                   0,
                   UWB_POC_DEFAULT_NODE_ID);

    uwb_poc_diag_init_event(UWB_INIT_EV_POLL, 0);
    uwb_clear_events();
    dwt_setrxaftertxdelay(UWB_RX_AFTER_TX_DELAY_UUS);
    dwt_setrxtimeout(UWB_RX_TIMEOUT_UUS);

    if (!uwb_send_frame(poll,
                        sizeof(poll),
                        DWT_START_TX_IMMEDIATE | DWT_RESPONSE_EXPECTED)) {
        uwb_poc_ranging_set_invalid();
        return;
    }

    uint32_t status = 0;
    if (!uwb_wait_for_rx(&status)) {
        return;
    }

    const uint32_t poll_tx_ts = dwt_readtxtimestamplo32();
    const uint64_t resp_rx_ts_40 = uwb_get_rx_timestamp_u64();
    const uint32_t resp_rx_ts = (uint32_t)resp_rx_ts_40;

    dwt_readrxdata(resp, sizeof(resp), 0);
    const bool resp_sts_ok = uwb_sts_ok();
    dwt_writesysstatuslo(status & SYS_STATUS_ALL_RX_GOOD);
    if (!resp_sts_ok) {
        uwb_poc_ranging_set_invalid();
        return;
    }

if (!uwb_frame_matches(resp, UWB_FRAME_TYPE_RESP, seq)) {
    ESP_LOGW(TAG,
             "BAD RESP: expected_seq=%u received=[%02X %02X %02X %02X %02X %02X %02X %02X]",
             seq,
             resp[0], resp[1], resp[2], resp[3],
             resp[4], resp[5], resp[6], resp[7]);

    uwb_poc_diag_inc_rx_error();
    uwb_poc_diag_init_event(UWB_INIT_EV_RESP_BAD, 0);
    uwb_poc_ranging_set_invalid();
    return;
}

    const uint16_t tag_id = uwb_frame_get_u16(resp, UWB_FRAME_IDX_TAG_ID);
    const uint16_t cmd_dly = uwb_frame_get_u16(resp, UWB_FRAME_IDX_CMD_DLY);
    const uint8_t cmd_flags = resp[UWB_FRAME_IDX_CMD_FLAGS];
    const uint16_t my_dly = uwb_poc_cal_delay(); /* reported to the tag's calibration */
    /* DX_TIME is bits 39:8 of the 40-bit clock, which is the same unit as US_TO_DTU(). Shift first, then add. */
    const uint32_t final_tx_time = (uint32_t)(resp_rx_ts_40 >> 8) + US_TO_DTU(UWB_ANCHOR_FINAL_DELAY_US);
    const uint32_t final_tx_ts = (uint32_t)((((uint64_t)(final_tx_time & 0xFFFFFFFEUL)) << 8) + uwb_poc_cal_radio_delay());
    uwb_frame_init(final,
                   UWB_FRAME_TYPE_FINAL,
                   seq,
                   tag_id,
                   UWB_POC_DEFAULT_NODE_ID);
    uwb_frame_put_u32(final, UWB_FRAME_IDX_POLL_TX_TS, poll_tx_ts);
    uwb_frame_put_u32(final, UWB_FRAME_IDX_RESP_RX_TS, resp_rx_ts);
    uwb_frame_put_u32(final, UWB_FRAME_IDX_FINAL_TX_TS, final_tx_ts);
    uwb_frame_put_u16(final, UWB_FRAME_IDX_INIT_DLY, my_dly);

    uwb_clear_events();
    dwt_setdelayedtrxtime(final_tx_time);

    /* NO logging between here and a successful starttx. UART is slow. */
    if (!uwb_send_frame(final,
                        sizeof(final),
                        DWT_START_TX_DELAYED)) {
        ESP_LOGW(TAG, "FINAL late: target=0x%08lX now=0x%08lX",
                 (unsigned long)final_tx_time,
                 (unsigned long)dwt_readsystimestamphi32());
        uwb_poc_diag_init_event(UWB_INIT_EV_FINAL_LATE, tag_id);
        uwb_poc_ranging_set_invalid();
        return;
    }

    uwb_poc_diag_init_event(UWB_INIT_EV_FINAL_OK, tag_id);
    uwb_link_mark_good();

    /* Exchange is finished: now it is safe to change the delay (and touch flash). */
    uwb_poc_cal_follower_on_resp(cmd_dly, cmd_flags);
}

/*
 * Tag: asks one anchor (Req), receives its Poll, answers with Resp, receives
 * Final, computes the distance and runs the delay calibration. Returns true
 * after a completed exchange. A silent anchor costs one RX timeout and is not
 * reported.
 */
static bool uwb_exchange(uint16_t target, uint8_t seq, bool survey,
                         float *out_m, uint16_t *out_peer_dly)
{
    uint8_t req[UWB_FRAME_HEADER_LEN] = {0};
    uint8_t poll[UWB_FRAME_HEADER_LEN] = {0};
    uint8_t resp[UWB_FRAME_RESP_LEN] = {0};
    uint8_t final[UWB_FRAME_FINAL_LEN] = {0};

    s_last_anchor_id = target;
    s_quality = (uwb_rx_quality_t){ -1.0f, 0.0f };
    uwb_frame_init(req, UWB_FRAME_TYPE_REQ, seq, UWB_POC_DEFAULT_NODE_ID, target);

    uwb_clear_events();
    dwt_setrxaftertxdelay(UWB_RX_AFTER_TX_DELAY_UUS);
    dwt_setrxtimeout(UWB_RX_TIMEOUT_UUS);

    if (!uwb_send_frame(req,
                        sizeof(req),
                        DWT_START_TX_IMMEDIATE | DWT_RESPONSE_EXPECTED)) {
        return false;
    }

    uint32_t status = 0;
    if (!uwb_wait_for_rx(&status)) {
        return false;
    }

    const uint32_t poll_rx_ts = dwt_readrxtimestamplo32(DWT_COMPAT_NONE);

    dwt_readrxdata(poll, sizeof(poll), 0);
    uwb_read_rx_quality();
    const bool poll_sts_ok = uwb_sts_ok();
    dwt_writesysstatuslo(status & SYS_STATUS_ALL_RX_GOOD);
    if (!poll_sts_ok) {
        if (!survey) uwb_poc_ranging_set_invalid();
        return false;
    }

    if (!uwb_frame_matches(poll, UWB_FRAME_TYPE_POLL, seq) ||
        uwb_frame_get_u16(poll, UWB_FRAME_IDX_ANCHOR_ID) != target) {
        ESP_LOGW(TAG, "unexpected frame while waiting for POLL from anchor %u", (unsigned)target);
        uwb_poc_diag_inc_rx_error();
        return false;
    }

    uwb_frame_init(resp,
                   UWB_FRAME_TYPE_RESP,
                   seq,
                   UWB_POC_DEFAULT_NODE_ID,
                   target);
    {
        uint16_t cmd_dly = 0;
        uint8_t cmd_flags = 0;
        if (!survey) {
            uwb_poc_cal_resp_fields(target, &cmd_dly, &cmd_flags);
        }
        if (!survey && s_log_anchor != 0U) {
            cmd_dly = UWB_POC_LOG_ANT_DLY;
            cmd_flags = UWB_CAL_FLAG_TEMP;
        }
        uwb_frame_put_u16(resp, UWB_FRAME_IDX_CMD_DLY, cmd_dly);
        resp[UWB_FRAME_IDX_CMD_FLAGS] = cmd_flags;
    }

    uwb_clear_events();
    dwt_setrxaftertxdelay(UWB_RX_AFTER_TX_DELAY_UUS);
    dwt_setrxtimeout(UWB_RX_TIMEOUT_UUS);

    if (!uwb_send_frame(resp,
                        sizeof(resp),
                        DWT_START_TX_IMMEDIATE | DWT_RESPONSE_EXPECTED)) {
        if (!survey) uwb_poc_ranging_set_invalid();
        return false;
    }

    if (!uwb_wait_for_rx(&status)) {
        return false;
    }

    const uint32_t resp_tx_ts = dwt_readtxtimestamplo32();
    const uint32_t final_rx_ts = dwt_readrxtimestamplo32(DWT_COMPAT_NONE);

    dwt_readrxdata(final, sizeof(final), 0);
    uwb_read_rx_quality();
    const bool final_sts_ok = uwb_sts_ok();
    dwt_writesysstatuslo(status & SYS_STATUS_ALL_RX_GOOD);
    if (!final_sts_ok) {
        if (!survey) uwb_poc_ranging_set_invalid();
        return false;
    }

    if (!uwb_frame_matches(final, UWB_FRAME_TYPE_FINAL, seq) ||
        uwb_frame_get_u16(final, UWB_FRAME_IDX_ANCHOR_ID) != target) {
    ESP_LOGW(TAG,
             "BAD FINAL: expected_seq=%u received=[%02X %02X %02X %02X %02X %02X %02X %02X]",
             (unsigned)seq,
             final[0], final[1], final[2], final[3],
             final[4], final[5], final[6], final[7]);

    uwb_poc_diag_inc_rx_error();
    if (!survey) uwb_poc_ranging_set_invalid();
    return false;
}

    const uint32_t poll_tx_ts = uwb_frame_get_u32(final, UWB_FRAME_IDX_POLL_TX_TS);
    const uint32_t resp_rx_ts = uwb_frame_get_u32(final, UWB_FRAME_IDX_RESP_RX_TS);
    const uint32_t final_tx_ts = uwb_frame_get_u32(final, UWB_FRAME_IDX_FINAL_TX_TS);
    const uint16_t peer_dly = uwb_frame_get_u16(final, UWB_FRAME_IDX_INIT_DLY);

    const double ra = (double)(uint32_t)(resp_rx_ts - poll_tx_ts);
    const double rb = (double)(uint32_t)(final_rx_ts - resp_tx_ts);
    const double da = (double)(uint32_t)(final_tx_ts - resp_rx_ts);
    const double db = (double)(uint32_t)(resp_tx_ts - poll_rx_ts);
    const double denominator = ra + rb + da + db;

    if (denominator <= 0.0) {
        if (!survey) uwb_poc_cal_controller_update(target, false, 0.0f, peer_dly);
        if (!survey) uwb_poc_ranging_set_invalid();
        return false;
    }

    const double tof_dtu = ((ra * rb) - (da * db)) / denominator;
    const float distance_m = (float)(tof_dtu * DWT_TIME_UNITS * UWB_SPEED_OF_LIGHT_MPS);

    /* Calibration needs the raw value even when a wrong delay makes it slightly negative. */
    if (!survey) uwb_poc_cal_controller_update(target, distance_m > -20.0f && distance_m <= 200.0f, distance_m, peer_dly);

    /* Logging mode keeps slightly negative results for error analysis. */
    const float min_m = (!survey && s_log_anchor != 0U) ? -20.0f : 0.0f;
    if (distance_m < min_m || distance_m > 200.0f) {
        ESP_LOGW(TAG, "invalid range %.2f m", distance_m);
        if (!survey) uwb_poc_ranging_set_invalid();
        return false;
    }

    ESP_LOGI(TAG, "range tag=%u anchor=%u distance=%.2f m",
             UWB_POC_DEFAULT_NODE_ID,
             target,
             distance_m);
    uwb_link_mark_good();
    *out_m = distance_m;
    *out_peer_dly = peer_dly;
    if (!survey) uwb_poc_ranging_set_latest(distance_m, true, target);
    return true;
}

static bool uwb_tag_step(uint16_t target, uint8_t seq)
{
    float m = 0.0f;
    uint16_t dly = 0;
    return uwb_exchange(target, seq, false, &m, &dly);
}

/* Tag: ask anchor i to range anchor j, then wait for its REPORT. The tag
 * overhears the anchors' own frames meanwhile and skips them. */
static bool uwb_tag_survey(uint16_t i, uint16_t j, uint8_t seq)
{
    uint8_t cmd[UWB_FRAME_CMD_LEN] = {0};
    uint8_t rep[UWB_FRAME_REPORT_LEN] = {0};

    uwb_frame_init(cmd, UWB_FRAME_TYPE_SURVEY, seq, UWB_POC_DEFAULT_NODE_ID, i);
    uwb_frame_put_u16(cmd, UWB_FRAME_IDX_ARG, j);
    uwb_clear_events();
    dwt_setrxaftertxdelay(UWB_RX_AFTER_TX_DELAY_UUS);
    dwt_setrxtimeout(UWB_RX_TIMEOUT_UUS);
    if (!uwb_send_frame(cmd, sizeof(cmd), DWT_START_TX_IMMEDIATE | DWT_RESPONSE_EXPECTED)) {
        return false;
    }

    const uint32_t start = uwb_port_get_time_ms();
    while ((uwb_port_get_time_ms() - start) < UWB_SURVEY_WAIT_MS) {
        uint32_t status = 0;
        if (uwb_wait_for_rx(&status)) {
            dwt_readrxdata(rep, sizeof(rep), 0);
            dwt_writesysstatuslo(status & SYS_STATUS_ALL_RX_GOOD);
            if (uwb_frame_matches(rep, UWB_FRAME_TYPE_REPORT, seq) &&
                uwb_frame_get_u16(rep, UWB_FRAME_IDX_ANCHOR_ID) == i) {
                uwb_survey_cb_t cb = s_survey_cb;
                uwb_link_mark_good();
                if (cb != NULL) {
                    cb(i, j, (float)uwb_frame_get_u32(rep, 8U) / 1000.0f,
                       uwb_frame_get_u16(rep, 12U), uwb_frame_get_u16(rep, 14U));
                }
                return true;
            }
        }
        if (dwt_rxenable(DWT_START_RX_IMMEDIATE) != DWT_SUCCESS) {
            return false;
        }
    }
    return false;
}

/* Tag: deliver delays queued by the dashboard (index 0 = the tag itself). */
static void uwb_tag_apply_delays(uint8_t *seq)
{
    for (uint16_t id = 0; id <= UWB_POC_ANCHOR_COUNT; ++id) {
        const uint16_t dly = s_pending_dly[id];
        if (dly == 0U) {
            continue;
        }
        s_pending_dly[id] = 0;
        uwb_poc_cal_reset(id);
        if (id == 0U) {
            uwb_poc_cal_follower_on_resp(dly, UWB_CAL_FLAG_APPLY | UWB_CAL_FLAG_SAVE);
            continue;
        }
        /* No acknowledgement: send a few times. The next survey shows the value in use. */
        for (int n = 0; n < 5; ++n) {
            uint8_t cmd[UWB_FRAME_CMD_LEN] = {0};
            uwb_frame_init(cmd, UWB_FRAME_TYPE_SETDLY, (*seq)++, UWB_POC_DEFAULT_NODE_ID, id);
            uwb_frame_put_u16(cmd, UWB_FRAME_IDX_ARG, dly);
            uwb_clear_events();
            (void)uwb_send_frame(cmd, sizeof(cmd), DWT_START_TX_IMMEDIATE);
            vTaskDelay(pdMS_TO_TICKS(30));
        }
    }
}

static void uwb_poc_ranging_task(void *arg)
{
    (void)arg;

    ESP_LOGI(TAG, "DS-TWR task started role=%d", s_ranging_role);

    uint8_t seq = 0;
    uint16_t target = 1;
    unsigned pair = 0;
    bool logging = false;
    static const uint8_t pairs[3][2] = {{1, 2}, {1, 3}, {2, 3}};
    while (!s_ranging_stop_requested) {
        if (s_ranging_role == UWB_ROLE_ANCHOR) {
            uwb_anchor_step();
            uwb_health_check();
        } else if (s_log_anchor != 0U) {
            uwb_poc_cal_reset(0); /* no tuning while logging */
            uwb_poc_cal_follower_on_resp(UWB_POC_LOG_ANT_DLY, UWB_CAL_FLAG_TEMP);
            logging = true;
            const bool done = uwb_tag_step(s_log_anchor, seq++);
            vTaskDelay(done ? pdMS_TO_TICKS(UWB_POC_TAG_SLOT_GAP_MS) : 1);
        } else if (logging) {
            uwb_poc_cal_follower_on_resp(0, 0); /* back to the saved delay */
            logging = false;
        } else if (s_survey_on) {
            uwb_tag_apply_delays(&seq);
            (void)uwb_tag_survey(pairs[pair][0], pairs[pair][1], seq++);
            pair = (pair + 1U) % 3U;
            vTaskDelay(pdMS_TO_TICKS(UWB_POC_TAG_SLOT_GAP_MS));
        } else {
            uwb_tag_apply_delays(&seq);
            const bool done = uwb_tag_step(target, seq++);
            target = (uint16_t)((target % UWB_POC_ANCHOR_COUNT) + 1U);
            vTaskDelay(done ? pdMS_TO_TICKS(UWB_POC_TAG_SLOT_GAP_MS) : 1);
        }
        uwb_link_watchdog();
        uwb_temp_tick();
    }

    dwt_forcetrxoff();
    s_ranging_task_handle = NULL;
    vTaskDelete(NULL);
}

esp_err_t uwb_poc_ranging_start(uwb_role_t role)
{
    if (role != UWB_ROLE_TAG && role != UWB_ROLE_ANCHOR) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!uwb_poc_range_ensure_mutex()) {
        return ESP_ERR_NO_MEM;
    }

    uwb_poc_range_lock();
    memset(&s_latest_range, 0, sizeof(s_latest_range));
    s_latest_range.valid = false;
    uwb_poc_range_unlock();

    if (s_ranging_task_handle != NULL) {
        return ESP_OK;
    }

    s_ranging_role = role;
    s_last_anchor_id = (role == UWB_ROLE_ANCHOR) ? UWB_POC_DEFAULT_NODE_ID : 0U;
    uwb_link_mark_good();
    s_link_resets = 0;
    s_last_health_ms = 0;
    s_ranging_stop_requested = false;

    /* Core 1: Wi-Fi runs on core 0, keep it away from the UWB timing. */
    BaseType_t created = xTaskCreatePinnedToCore(uwb_poc_ranging_task,
                                                "uwb_range",
                                                UWB_POC_RANGING_TASK_STACK_BYTES,
                                                NULL,
                                                UWB_POC_RANGING_TASK_PRIORITY,
                                                &s_ranging_task_handle,
                                                UWB_POC_RANGING_TASK_CORE);
    if (created != pdPASS) {
        s_ranging_task_handle = NULL;
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "ranging task started role=%d", s_ranging_role);
    return ESP_OK;
}

esp_err_t uwb_poc_ranging_stop(void)
{
    if (s_ranging_task_handle == NULL) {
        return ESP_OK;
    }

    s_ranging_stop_requested = true;

    for (int i = 0; i < 20 && s_ranging_task_handle != NULL; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    if (s_ranging_task_handle != NULL) {
        ESP_LOGW(TAG, "ranging task did not stop before timeout");
        return ESP_ERR_TIMEOUT;
    }

    ESP_LOGI(TAG, "ranging task stopped");
    return ESP_OK;
}

esp_err_t uwb_poc_ranging_get_latest(uwb_range_t *range)
{
    if (range == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!uwb_poc_range_ensure_mutex()) {
        return ESP_ERR_NO_MEM;
    }

    uwb_poc_range_lock();
    *range = s_latest_range;
    uwb_poc_range_unlock();
    if (range->valid &&
        (uint32_t)(uwb_port_get_time_ms() - range->timestamp_ms) > UWB_RANGE_STALE_MS) {
        range->valid = false;
    }
    return ESP_OK;
}

esp_err_t uwb_poc_get_latest_range(uwb_range_t *range)
{
    return uwb_poc_ranging_get_latest(range);
}

esp_err_t uwb_poc_set_survey_callback(uwb_survey_cb_t cb)
{
    s_survey_cb = cb;
    return ESP_OK;
}

void uwb_poc_set_survey(bool on)
{
    s_survey_on = on;
}

void uwb_poc_set_log_anchor(uint16_t anchor_id)
{
    if (anchor_id <= UWB_POC_ANCHOR_COUNT) {
        s_log_anchor = anchor_id;
    }
}

uint16_t uwb_poc_get_log_anchor(void)
{
    return s_log_anchor;
}

void uwb_poc_queue_delay(uint16_t node, uint16_t dly)
{
    if (node <= UWB_POC_ANCHOR_COUNT) {
        s_pending_dly[node] = dly;
    }
}

esp_err_t uwb_poc_set_range_callback(uwb_poc_range_cb_t cb)
{
    s_range_cb = cb;
    return ESP_OK;
}
