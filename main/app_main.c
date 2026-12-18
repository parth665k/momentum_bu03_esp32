#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_err.h"
#include "esp_log.h"
#include "uwb_report.h"

#include "uwb_poc.h"
#include "uwb_poc_config.h"

static const char *TAG = "MOMENTUM_UWB_APP";

void app_main(void)
{
    ESP_LOGI(TAG, "Momentum BU03 ESP32 POC boot: %s (id %d)", UWB_POC_NODE_NAME, UWB_POC_DEFAULT_NODE_ID);

    esp_err_t ret = uwb_poc_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "uwb_poc_init failed: %s", esp_err_to_name(ret));
        return;
    }

    ret = uwb_poc_set_role(UWB_POC_DEFAULT_ROLE);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "uwb_poc_set_role failed: %s", esp_err_to_name(ret));
        return;
    }

    /* The tag computes the distance, so the tag reports it over Wi-Fi. */
    if (UWB_POC_DEFAULT_ROLE == UWB_ROLE_TAG) {
        ret = uwb_report_start();
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "uwb_report_start failed: %s (ranging continues without Wi-Fi)",
                     esp_err_to_name(ret));
        }
    }

    ret = uwb_poc_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "uwb_poc_start failed: %s", esp_err_to_name(ret));
        return;
    }

    while (1) {
        uwb_diag_t diag = {0};

        if (uwb_poc_get_diag(&diag) == ESP_OK) {
            ESP_LOGI(TAG,
                     "Diag: dev=0x%08lx state=%d role=%d tx=%lu rx_ok=%lu "
                     "rx_to=%lu rx_err=%lu range_ok=%lu range_bad=%lu",
                     (unsigned long)diag.device_id,
                     diag.state,
                     diag.role,
                     (unsigned long)diag.tx_count,
                     (unsigned long)diag.rx_ok_count,
                     (unsigned long)diag.rx_timeout_count,
                     (unsigned long)diag.rx_error_count,
                     (unsigned long)diag.range_ok_count,
                     (unsigned long)diag.range_invalid_count);

            if (UWB_POC_DEFAULT_ROLE == UWB_ROLE_ANCHOR) {
                /* The anchor never computes a distance (the tag does), so
                 * show how the exchanges are going instead. */
                const uint32_t answered = diag.init_final_ok_count +
                                          diag.init_final_late_count +
                                          diag.init_resp_bad_count;
                const uint32_t no_resp = (diag.init_poll_count > answered)
                                             ? diag.init_poll_count - answered
                                             : 0U;
                const unsigned pct = (diag.init_poll_count > 0U)
                                         ? (unsigned)((100ULL * diag.init_final_ok_count) /
                                                      diag.init_poll_count)
                                         : 0U;
                ESP_LOGI(TAG,
                         "ANCHOR exchanges: polls=%lu completed=%lu (%u%%) no_resp=%lu "
                         "bad_resp=%lu final_late=%lu last_tag=%u "
                         "(distance is computed and shown on the tag)",
                         (unsigned long)diag.init_poll_count,
                         (unsigned long)diag.init_final_ok_count,
                         pct,
                         (unsigned long)no_resp,
                         (unsigned long)diag.init_resp_bad_count,
                         (unsigned long)diag.init_final_late_count,
                         (unsigned)diag.init_last_tag_id);
            } else {
                uwb_range_t range = {0};
                if (uwb_poc_get_latest_range(&range) == ESP_OK && range.valid) {
                    ESP_LOGI(TAG,
                             "TAG range: anchor=%u distance=%.2f m",
                             (unsigned)range.anchor_id,
                             range.distance_m);
                } else {
                    ESP_LOGW(TAG, "TAG range: no fresh range (waiting for an anchor)");
                }
            }
        }

        uwb_cal_t cal = {0};
        if (uwb_poc_get_cal(&cal) == ESP_OK) {
            ESP_LOGI(TAG, "Delay: own=%u peer=%u target=%.3f avg=%.3f state=%u",
                     (unsigned)cal.own_dly, (unsigned)cal.peer_dly,
                     (double)cal.target_m, (double)cal.avg_m, (unsigned)cal.state);
        }

        vTaskDelay(pdMS_TO_TICKS(UWB_POC_DIAG_PRINT_PERIOD_MS));
    }
}
