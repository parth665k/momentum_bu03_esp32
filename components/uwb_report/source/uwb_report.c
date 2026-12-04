#include "uwb_report.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "nvs_flash.h"
#include "uwb_poc.h"

static const char *TAG = "UWB_REPORT";

#define REPORT_QUEUE_LEN 32
#define REPORT_TASK_STACK_BYTES 4096
#define REPORT_TASK_PRIORITY 3 /* below the ranging task (5) */
#define REPORT_TASK_CORE 0     /* Wi-Fi lives on core 0, ranging is pinned to core 1 */

typedef struct {
    uint32_t seq;
    uint16_t anchor_id;
    uint16_t tag_id;
    float distance_m;
    bool valid;
} report_item_t;

static QueueHandle_t s_queue;
static volatile bool s_got_ip;
static uint32_t s_seq; /* written only by the ranging task */
static struct sockaddr_in s_dest;

/* Runs in the ranging task. Must never block. */
static void on_range(const uwb_range_t *range)
{
    if (s_queue == NULL) {
        return;
    }

    report_item_t item = {
        .seq = s_seq++,
        .anchor_id = range->anchor_id,
        .tag_id = range->tag_id,
        .distance_m = range->distance_m,
        .valid = range->valid,
    };

    /* No waiting. If the queue is full the packet is dropped, and the
     * server sees the gap in seq and counts it as lost. */
    (void)xQueueSend(s_queue, &item, 0);
}

static void report_task(void *arg)
{
    (void)arg;

    int sock = -1;
    uint32_t last_err_ms = 0;
    char buf[160];

    for (;;) {
        report_item_t item;
        if (xQueueReceive(s_queue, &item, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        if (!s_got_ip) {
            continue; /* no network, drop it */
        }

        if (sock < 0) {
            sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (sock < 0) {
                ESP_LOGE(TAG, "socket() failed errno=%d", errno);
                vTaskDelay(pdMS_TO_TICKS(500));
                continue;
            }
        }

        uwb_diag_t diag = {0};
        (void)uwb_poc_get_diag(&diag);

        char dist[16];
        if (item.valid) {
            snprintf(dist, sizeof(dist), "%.3f", (double)item.distance_m);
        } else {
            snprintf(dist, sizeof(dist), "null");
        }

        int len = snprintf(buf, sizeof(buf),
                           "{\"anchor\":%u,\"tag\":%u,\"seq\":%lu,\"dist\":%s,"
                           "\"range_ok\":%lu,\"range_bad\":%lu}",
                           (unsigned)item.anchor_id,
                           (unsigned)item.tag_id,
                           (unsigned long)item.seq,
                           dist,
                           (unsigned long)diag.range_ok_count,
                           (unsigned long)diag.range_invalid_count);
        if (len <= 0 || len >= (int)sizeof(buf)) {
            continue;
        }

        int sent = sendto(sock, buf, len, 0,
                          (struct sockaddr *)&s_dest, sizeof(s_dest));
        if (sent < 0) {
            uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000ULL);
            if (now_ms - last_err_ms > 2000U) {
                ESP_LOGW(TAG, "sendto failed errno=%d", errno);
                last_err_ms = now_ms;
            }
        }
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base,
                               int32_t id, void *data)
{
    (void)arg;

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_got_ip = false;
        ESP_LOGW(TAG, "Wi-Fi disconnected, retrying");
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ev = (const ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "got IP " IPSTR ", sending to %s:%d",
                 IP2STR(&ev->ip_info.ip),
                 CONFIG_UWB_REPORT_SERVER_IP,
                 CONFIG_UWB_REPORT_SERVER_PORT);
        s_got_ip = true;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        s_got_ip = false;
    }
}

static esp_err_t wifi_start(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    if (ret != ESP_OK) {
        return ret;
    }

    ret = esp_netif_init();
    if (ret != ESP_OK) {
        return ret;
    }

    ret = esp_event_loop_create_default();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        return ret;
    }

    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ret = esp_wifi_init(&cfg);
    if (ret != ESP_OK) {
        return ret;
    }

    ret = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                              &wifi_event_handler, NULL, NULL);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID,
                                              &wifi_event_handler, NULL, NULL);
    if (ret != ESP_OK) {
        return ret;
    }

    wifi_config_t wc = {0};
    strlcpy((char *)wc.sta.ssid, CONFIG_UWB_REPORT_WIFI_SSID, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, CONFIG_UWB_REPORT_WIFI_PASSWORD,
            sizeof(wc.sta.password));
    wc.sta.threshold.authmode =
        (CONFIG_UWB_REPORT_WIFI_PASSWORD[0] == '\0') ? WIFI_AUTH_OPEN
                                                     : WIFI_AUTH_WPA2_PSK;
    wc.sta.pmf_cfg.capable = true;
    wc.sta.pmf_cfg.required = false;

    ret = esp_wifi_set_mode(WIFI_MODE_STA);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = esp_wifi_set_config(WIFI_IF_STA, &wc);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = esp_wifi_start();
    if (ret != ESP_OK) {
        return ret;
    }

    /* Modem sleep adds tens of ms of random delay to every packet. */
    (void)esp_wifi_set_ps(WIFI_PS_NONE);

    ESP_LOGI(TAG, "Wi-Fi started, joining \"%s\"", CONFIG_UWB_REPORT_WIFI_SSID);
    return ESP_OK;
}

esp_err_t uwb_report_start(void)
{
    if (s_queue != NULL) {
        return ESP_OK;
    }

    memset(&s_dest, 0, sizeof(s_dest));
    s_dest.sin_family = AF_INET;
    s_dest.sin_port = htons(CONFIG_UWB_REPORT_SERVER_PORT);
    if (inet_pton(AF_INET, CONFIG_UWB_REPORT_SERVER_IP, &s_dest.sin_addr) != 1) {
        ESP_LOGE(TAG, "bad server IP \"%s\"", CONFIG_UWB_REPORT_SERVER_IP);
        return ESP_ERR_INVALID_ARG;
    }

    s_queue = xQueueCreate(REPORT_QUEUE_LEN, sizeof(report_item_t));
    if (s_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreatePinnedToCore(report_task, "uwb_report",
                                REPORT_TASK_STACK_BYTES, NULL,
                                REPORT_TASK_PRIORITY, NULL,
                                REPORT_TASK_CORE) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t ret = wifi_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi start failed: %s", esp_err_to_name(ret));
        return ret;
    }

    return uwb_poc_set_range_callback(on_range);
}
