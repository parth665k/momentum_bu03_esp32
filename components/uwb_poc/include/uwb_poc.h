#pragma once

#include "esp_err.h"
#include "uwb_poc_types.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t uwb_poc_init(void);
esp_err_t uwb_poc_set_role(uwb_role_t role);
esp_err_t uwb_poc_start(void);
esp_err_t uwb_poc_stop(void);
esp_err_t uwb_poc_get_latest_range(uwb_range_t *range);
esp_err_t uwb_poc_get_diag(uwb_diag_t *diag);

/*
 * Called from the ranging task after every finished range attempt (valid or
 * not). The callback must return quickly and must not block.
 */
typedef void (*uwb_poc_range_cb_t)(const uwb_range_t *range);
esp_err_t uwb_poc_set_range_callback(uwb_poc_range_cb_t cb);

/*
 * Live antenna-delay calibration (tag). Give the true tag-anchor distance in
 * metres; the tag then tunes its own delay and the anchor's until the
 * measured mean matches it. Safe to call from any task.
 */
esp_err_t uwb_poc_cal_set_target(uint16_t anchor_id, float true_m);
esp_err_t uwb_poc_cal_stop(uint16_t anchor_id);
esp_err_t uwb_poc_get_cal_for(uint16_t anchor_id, uwb_cal_t *cal);
esp_err_t uwb_poc_get_cal(uwb_cal_t *cal);

/* Anchor survey (tag). The callback runs in the ranging task and must not block. */
typedef void (*uwb_survey_cb_t)(uint16_t i, uint16_t j, float m, uint16_t dly_i, uint16_t dly_j);
esp_err_t uwb_poc_set_survey_callback(uwb_survey_cb_t cb);
void uwb_poc_set_survey(bool on);
/* Accuracy logging (tag): range only this anchor, 0 = off. */
void uwb_poc_set_log_anchor(uint16_t anchor_id);
uint16_t uwb_poc_get_log_anchor(void);
void uwb_poc_queue_delay(uint16_t node, uint16_t dly); /* node 0 = tag, else anchor id */

#ifdef __cplusplus
}
#endif
