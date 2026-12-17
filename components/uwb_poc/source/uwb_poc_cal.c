/*
 * Live antenna-delay calibration.
 *
 * The tag is the controller: it computes the distance and holds the dashboard
 * link. It knows the true distance (typed on the dashboard) and compares it
 * with its own measured mean. It moves its own antenna delay and the anchor's
 * by the same total amount, keeping the two values as close to each other as
 * possible, until the error is inside a small dead band. The anchor (the
 * follower, which sends Poll and Final) gets its new value inside the RESP
 * frame; it reports the delay it actually used inside every FINAL frame, and
 * the tag ignores samples until the two agree.
 *
 * Model (DS-TWR): measured distance = true distance - K * (anchor_dly + peer_dly),
 * with K = c * DWT_TIME_UNITS (about 4.69 mm per unit). Only the SUM of the two
 * delays changes the distance, so the split between the nodes is free and is
 * used to keep them equal.
 */
#include <math.h>
#include <stdbool.h>

#include "deca_device_api.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "uwb_poc.h"
#include "uwb_poc_config.h"
#include "uwb_poc_internal.h"

static const char *TAG = "UWB_CAL";

#define CAL_NVS_NS "uwb_cal"
#define CAL_NVS_KEY "dly"
#define CAL_DLY_MIN 15000
#define CAL_DLY_MAX 18000
#define CAL_BATCH 40U           /* valid samples averaged per adjustment */
#define CAL_GAIN 0.7f           /* fraction of the error corrected per step */
#define CAL_DEADBAND_M 0.008f   /* lock when |error| is below this */
#define CAL_REARM_M 0.020f      /* once locked, retune only above this */
#define CAL_M_PER_UNIT ((float)(299702547.0 * DWT_TIME_UNITS))

/* Own delay, TX and RX are kept equal. Written by the ranging task only. */
static volatile uint16_t s_dly = UWB_POC_TX_ANT_DLY;
static bool s_loaded;
static uint16_t s_saved_dly; /* value in NVS, 0 = none */

/* Set from the report task (UDP command), read by the ranging task. */
static volatile bool s_active;
static volatile float s_target_m;
static volatile uint32_t s_gen;

/* Ranging task only (tag, the controller). */
static volatile uint8_t s_state;   /* 0 idle, 1 tuning, 2 locked, 3 limit */
static volatile float s_avg_m = -1.0f;
static uint32_t s_seen_gen;
static bool s_peer_known;
static volatile uint16_t s_peer_reported;
static uint16_t s_peer_cmd;
static bool s_cmd_valid;
static double s_sum;
static uint32_t s_n;

static uint16_t clamp_dly(int32_t v)
{
    if (v < CAL_DLY_MIN) {
        return CAL_DLY_MIN;
    }
    if (v > CAL_DLY_MAX) {
        return CAL_DLY_MAX;
    }
    return (uint16_t)v;
}

static void nvs_ready(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        (void)nvs_flash_erase();
        (void)nvs_flash_init();
    }
}

static void load_once(void)
{
    if (s_loaded) {
        return;
    }
    s_loaded = true;
    nvs_ready();

    nvs_handle_t h;
    uint16_t v = 0;
    if (nvs_open(CAL_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u16(h, CAL_NVS_KEY, &v) == ESP_OK && v >= CAL_DLY_MIN && v <= CAL_DLY_MAX) {
            s_dly = v;
            s_saved_dly = v;
            ESP_LOGI(TAG, "antenna delay %u loaded from flash", (unsigned)v);
        }
        nvs_close(h);
    }
    if (s_saved_dly == 0U) {
        ESP_LOGI(TAG, "no saved delay, using default %u", (unsigned)s_dly);
    }
}

uint16_t uwb_poc_cal_delay(void)
{
    load_once();
    return s_dly;
}

static void set_radio_delay(uint16_t d)
{
    s_dly = d;
    dwt_setrxantennadelay(d);
    dwt_settxantennadelay(d);
}

static void save_own(void)
{
    if (s_dly == s_saved_dly) {
        return;
    }
    nvs_handle_t h;
    if (nvs_open(CAL_NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    if (nvs_set_u16(h, CAL_NVS_KEY, s_dly) == ESP_OK && nvs_commit(h) == ESP_OK) {
        s_saved_dly = s_dly;
        ESP_LOGI(TAG, "antenna delay %u saved", (unsigned)s_dly);
    }
    nvs_close(h);
}

/* ---- follower side (anchor) ---- */

void uwb_poc_cal_follower_on_resp(uint16_t cmd_dly, uint8_t flags)
{
    if ((flags & UWB_CAL_FLAG_APPLY) == 0U) {
        return;
    }
    const uint16_t d = clamp_dly(cmd_dly);
    if (d != s_dly) {
        set_radio_delay(d);
        ESP_LOGI(TAG, "anchor delay now %u", (unsigned)d);
    }
    if ((flags & UWB_CAL_FLAG_SAVE) != 0U && d == s_dly) {
        save_own();
    }
}

/* ---- controller side (tag) ---- */

void uwb_poc_cal_resp_fields(uint16_t *cmd_dly, uint8_t *flags)
{
    *cmd_dly = s_peer_cmd;
    *flags = (uint8_t)((s_cmd_valid ? UWB_CAL_FLAG_APPLY : 0U) |
                       (s_state == 2U ? UWB_CAL_FLAG_SAVE : 0U));
}

void uwb_poc_cal_controller_update(bool valid, float dist_m, uint16_t peer_dly)
{
    if (!s_peer_known) {
        s_peer_known = true;
        s_peer_cmd = peer_dly;
    }
    s_peer_reported = peer_dly;

    if (s_gen != s_seen_gen) {  /* new target from the dashboard */
        s_seen_gen = s_gen;
        s_sum = 0.0;
        s_n = 0;
        s_state = s_active ? 1U : 0U;
    }

    if (!s_active || !valid) {
        return;
    }
    if (peer_dly != s_peer_cmd) {
        return; /* tag has not adopted the new value yet */
    }

    s_sum += (double)dist_m;
    if (++s_n < CAL_BATCH) {
        return;
    }
    const float mean = (float)(s_sum / (double)s_n);
    s_sum = 0.0;
    s_n = 0;
    s_avg_m = mean;

    const float err = mean - s_target_m;
    const float band = (s_state == 2U) ? CAL_REARM_M : CAL_DEADBAND_M;
    if (fabsf(err) <= band) {
        if (s_state != 2U) {
            s_state = 2U;
            save_own();
            ESP_LOGI(TAG, "locked: tag=%u anchor=%u error=%.1f mm",
                     (unsigned)s_dly, (unsigned)s_peer_cmd, (double)(err * 1000.0f));
        }
        return;
    }

    /* Longer measured distance than true -> raise the delays. */
    const int32_t total = (int32_t)lroundf(CAL_GAIN * err / CAL_M_PER_UNIT);
    const int32_t sum = (int32_t)s_dly + (int32_t)s_peer_cmd + total;
    const int32_t own = sum / 2;
    const int32_t peer = sum - own;  /* equal split, differ by at most 1 */
    const uint16_t own_new = clamp_dly(own);
    const uint16_t peer_new = clamp_dly(peer);

    set_radio_delay(own_new);
    s_peer_cmd = peer_new;
    s_cmd_valid = true;
    s_state = (own_new != own || peer_new != peer) ? 3U : 1U;
    ESP_LOGI(TAG, "mean=%.3f m target=%.3f m err=%.1f mm -> tag=%u anchor=%u",
             (double)mean, (double)s_target_m, (double)(err * 1000.0f),
             (unsigned)own_new, (unsigned)peer_new);
}

/* ---- public API ---- */

esp_err_t uwb_poc_cal_set_target(float true_m)
{
    if (!(true_m > 0.0f && true_m < 200.0f)) {
        return ESP_ERR_INVALID_ARG;
    }
    s_target_m = true_m;
    s_avg_m = -1.0f;
    s_active = true;
    s_state = 1U;
    s_gen++;
    ESP_LOGI(TAG, "true distance set to %.3f m, tuning", (double)true_m);
    return ESP_OK;
}

esp_err_t uwb_poc_cal_stop(void)
{
    s_active = false;
    s_cmd_valid = false;
    s_state = 0U;
    s_gen++;
    ESP_LOGI(TAG, "tuning stopped");
    return ESP_OK;
}

esp_err_t uwb_poc_get_cal(uwb_cal_t *cal)
{
    if (cal == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cal->own_dly = uwb_poc_cal_delay();
    cal->peer_dly = s_peer_known ? s_peer_reported : 0U;
    cal->target_m = s_active ? s_target_m : 0.0f;
    cal->avg_m = s_avg_m;
    cal->state = s_state;
    return ESP_OK;
}
