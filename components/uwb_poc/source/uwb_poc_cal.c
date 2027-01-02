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
static uint16_t s_before_temp; /* delay to return to after logging mode, 0 = none */
static uint16_t s_saved_dly; /* value in NVS, 0 = none */

/* One calibration slot per anchor (index = anchor id - 1). */
typedef struct {
    /* Set from the report task (UDP command), read by the ranging task. */
    volatile bool active;
    volatile float target_m;
    volatile uint32_t gen;
    /* Written by the ranging task only. */
    volatile uint8_t state; /* 0 idle, 1 tuning, 2 locked, 3 limit */
    volatile float avg_m;   /* valid once has_avg is set */
    volatile bool has_avg;
    volatile uint16_t peer_reported;
    uint32_t seen_gen;
    uint16_t peer_cmd;
    bool cmd_valid;
    double sum;
    uint32_t n;
} cal_slot_t;

static cal_slot_t s_slot[UWB_POC_MAX_ANCHORS];

static cal_slot_t *slot_for(uint16_t anchor_id)
{
    if (anchor_id < 1U || anchor_id > UWB_POC_MAX_ANCHORS) {
        return NULL;
    }
    return &s_slot[anchor_id - 1U];
}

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

static int32_t s_temp_offset; /* counts added to s_dly in the radio */

uint16_t uwb_poc_cal_radio_delay(void)
{
    return (uint16_t)((int32_t)uwb_poc_cal_delay() + s_temp_offset);
}

static void write_radio_delay(void)
{
    const uint16_t d = uwb_poc_cal_radio_delay();
    dwt_setrxantennadelay(d);
    dwt_settxantennadelay(d);
}

static void set_radio_delay(uint16_t d)
{
    s_dly = d;
    write_radio_delay();
}

void uwb_poc_cal_set_temperature(float temp_c)
{
    const int32_t offset = (int32_t)lroundf(UWB_POC_TEMP_K_PER_C * (temp_c - UWB_POC_TEMP_REF_C));
    if (offset != s_temp_offset) {
        s_temp_offset = offset;
        write_radio_delay();
    }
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
    if ((flags & UWB_CAL_FLAG_TEMP) != 0U) { /* RAM only, never saved */
        if (s_before_temp == 0U) {
            s_before_temp = uwb_poc_cal_delay();
        }
        if (cmd_dly != s_dly) {
            set_radio_delay(clamp_dly(cmd_dly));
        }
        return;
    }
    if (s_before_temp != 0U) {
        set_radio_delay(s_before_temp);
        s_before_temp = 0U;
    }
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

void uwb_poc_cal_resp_fields(uint16_t anchor_id, uint16_t *cmd_dly, uint8_t *flags)
{
    const cal_slot_t *c = slot_for(anchor_id);
    *cmd_dly = 0;
    *flags = 0;
    if (c == NULL || !c->cmd_valid) {
        return;
    }
    *cmd_dly = c->peer_cmd;
    *flags = (uint8_t)(UWB_CAL_FLAG_APPLY | (c->state == 2U ? UWB_CAL_FLAG_SAVE : 0U));
}

void uwb_poc_cal_controller_update(uint16_t anchor_id, bool valid, float dist_m, uint16_t peer_dly)
{
    cal_slot_t *c = slot_for(anchor_id);
    if (c == NULL) {
        return;
    }
    /* With the tag's delay shared, only anchor UWB_POC_CAL_ANCHOR_ID may move it. */
    const bool tune_tag = (anchor_id == UWB_POC_CAL_ANCHOR_ID);

    c->peer_reported = peer_dly;

    if (c->gen != c->seen_gen) {  /* new target or stop from the dashboard */
        c->seen_gen = c->gen;
        c->sum = 0.0;
        c->n = 0;
        c->has_avg = false;
        c->cmd_valid = false;
        c->state = c->active ? 1U : 0U;
    }

    if (!c->cmd_valid) {
        c->peer_cmd = peer_dly; /* follow the anchor until we command it */
    }

    if (!c->active || !valid) {
        return;
    }
    if (peer_dly != c->peer_cmd) {
        return; /* anchor has not adopted the new value yet */
    }

    c->sum += (double)dist_m;
    if (++c->n < CAL_BATCH) {
        return;
    }
    const float mean = (float)(c->sum / (double)c->n);
    c->sum = 0.0;
    c->n = 0;
    c->avg_m = mean;
    c->has_avg = true;

    const float err = mean - c->target_m;
    const float band = (c->state == 2U) ? CAL_REARM_M : CAL_DEADBAND_M;
    if (fabsf(err) <= band) {
        if (c->state != 2U) {
            c->state = 2U;
            c->cmd_valid = true; /* so that SAVE reaches the anchor */
            if (tune_tag) {
                save_own();
            }
            ESP_LOGI(TAG, "anchor %u locked: tag=%u anchor=%u error=%.1f mm",
                     (unsigned)anchor_id, (unsigned)s_dly, (unsigned)c->peer_cmd,
                     (double)(err * 1000.0f));
        }
        return;
    }

    /* Longer measured distance than true -> raise the delays. */
    const int32_t total = (int32_t)lroundf(CAL_GAIN * err / CAL_M_PER_UNIT);
    bool limited;
    if (tune_tag) {
        const int32_t sum = (int32_t)s_dly + (int32_t)c->peer_cmd + total;
        const int32_t own = sum / 2;
        const int32_t peer = sum - own; /* equal split, differ by at most 1 */
        const uint16_t own_new = clamp_dly(own);
        const uint16_t peer_new = clamp_dly(peer);
        limited = (own_new != own || peer_new != peer);
        set_radio_delay(own_new);
        c->peer_cmd = peer_new;
    } else {
        const int32_t peer = (int32_t)c->peer_cmd + total;
        const uint16_t peer_new = clamp_dly(peer);
        limited = (peer_new != peer);
        c->peer_cmd = peer_new;
    }
    c->cmd_valid = true;
    c->state = limited ? 3U : 1U;
    ESP_LOGI(TAG, "anchor %u: mean=%.3f m target=%.3f m err=%.1f mm -> tag=%u anchor=%u",
             (unsigned)anchor_id, (double)mean, (double)c->target_m,
             (double)(err * 1000.0f), (unsigned)s_dly, (unsigned)c->peer_cmd);
}

void uwb_poc_cal_reset(uint16_t anchor_id)
{
    for (uint16_t id = 1; id <= UWB_POC_MAX_ANCHORS; ++id) {
        if (anchor_id == 0U || anchor_id == id) {
            cal_slot_t *c = &s_slot[id - 1U];
            c->active = false;
            c->cmd_valid = false;
            c->state = 0;
            c->seen_gen = c->gen;
        }
    }
}

/* ---- public API ---- */

esp_err_t uwb_poc_cal_stop(uint16_t anchor_id)
{
    cal_slot_t *c = slot_for(anchor_id);
    if (c == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (c->active) {
        c->active = false;
        c->gen++;
        ESP_LOGI(TAG, "anchor %u: tuning stopped", (unsigned)anchor_id);
    }
    return ESP_OK;
}

esp_err_t uwb_poc_cal_set_target(uint16_t anchor_id, float true_m)
{
    cal_slot_t *c = slot_for(anchor_id);
    if (c == NULL || !(true_m > 0.0f && true_m < 200.0f)) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Only one anchor is tuned at a time. */
    for (uint16_t id = 1; id <= UWB_POC_MAX_ANCHORS; ++id) {
        if (id != anchor_id) {
            (void)uwb_poc_cal_stop(id);
        }
    }
    c->target_m = true_m;
    c->active = true;
    c->gen++;
    ESP_LOGI(TAG, "anchor %u: true distance %.3f m, tuning", (unsigned)anchor_id, (double)true_m);
    return ESP_OK;
}

esp_err_t uwb_poc_get_cal_for(uint16_t anchor_id, uwb_cal_t *cal)
{
    const cal_slot_t *c = slot_for(anchor_id);
    if (c == NULL || cal == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cal->own_dly = uwb_poc_cal_delay();
    cal->peer_dly = c->peer_reported;
    cal->target_m = c->active ? c->target_m : 0.0f;
    cal->avg_m = c->has_avg ? c->avg_m : -1.0f;
    cal->state = c->state;
    return ESP_OK;
}

esp_err_t uwb_poc_get_cal(uwb_cal_t *cal)
{
    return uwb_poc_get_cal_for(UWB_POC_CAL_ANCHOR_ID, cal);
}
