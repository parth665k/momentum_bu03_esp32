#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "uwb_poc_types.h"

esp_err_t uwb_poc_driver_init(void);
esp_err_t uwb_poc_read_device_id(uint32_t *device_id);
esp_err_t uwb_poc_apply_default_config(void);

esp_err_t uwb_poc_ranging_start(uwb_role_t role);
esp_err_t uwb_poc_ranging_stop(void);
esp_err_t uwb_poc_ranging_get_latest(uwb_range_t *range);

void uwb_poc_diag_reset(void);
void uwb_poc_diag_set_state(uwb_poc_state_t state);
void uwb_poc_diag_set_role(uwb_role_t role);
void uwb_poc_diag_set_device_id(uint32_t device_id);
void uwb_poc_diag_set_spi_ok(bool ok);
void uwb_poc_diag_set_gpio_ok(bool ok);
void uwb_poc_diag_set_irq_ok(bool ok);
void uwb_poc_diag_inc_init(void);
void uwb_poc_diag_inc_reset(void);
void uwb_poc_diag_inc_tx(void);
void uwb_poc_diag_inc_rx_ok(void);
void uwb_poc_diag_inc_rx_timeout(void);
void uwb_poc_diag_inc_rx_error(void);
void uwb_poc_diag_update_range(float distance_m, bool valid);
typedef enum {
    UWB_INIT_EV_POLL = 0,
    UWB_INIT_EV_FINAL_OK,
    UWB_INIT_EV_FINAL_LATE,
    UWB_INIT_EV_RESP_BAD,
} uwb_init_event_t;

void uwb_poc_diag_init_event(uwb_init_event_t ev, uint16_t tag_id);
esp_err_t uwb_poc_diag_get(uwb_diag_t *diag);

/* Antenna-delay calibration (uwb_poc_cal.c). */
#define UWB_CAL_FLAG_APPLY 0x01U /* RESP carries a delay the anchor must use */
#define UWB_CAL_FLAG_SAVE 0x02U  /* delay is final, anchor may store it in flash */
#define UWB_CAL_FLAG_TEMP 0x04U  /* RAM only: revert when a frame comes without it */

uint16_t uwb_poc_cal_delay(void); /* own delay at the reference temperature */
uint16_t uwb_poc_cal_radio_delay(void); /* value in the radio, temperature corrected */
void uwb_poc_cal_set_temperature(float temp_c); /* ranging task only */
void uwb_poc_cal_follower_on_resp(uint16_t cmd_dly, uint8_t flags);
void uwb_poc_cal_resp_fields(uint16_t anchor_id, uint16_t *cmd_dly, uint8_t *flags);
void uwb_poc_cal_reset(uint16_t anchor_id); /* 0 = all; ranging task only */
void uwb_poc_cal_controller_update(uint16_t anchor_id, bool valid, float dist_m, uint16_t peer_dly);
