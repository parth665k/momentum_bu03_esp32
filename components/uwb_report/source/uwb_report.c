#include "uwb_report.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/i2c_master.h"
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
#include "uwb_poc_config.h"

static const char *TAG = "UWB_REPORT";

#define REPORT_QUEUE_LEN 32
#define REPORT_TASK_STACK_BYTES 4096
#define REPORT_TASK_PRIORITY 3 /* below the ranging task (5) */
#define REPORT_TASK_CORE 0     /* Wi-Fi core. Single-core chips share it with ranging */
#define REPORT_MAX_ANCHORS 16
#define CMD_TASK_STACK_BYTES 4096
#define CMD_TASK_PRIORITY 2

typedef struct {
    uint32_t seq;
    uint32_t t_ms; /* tag clock, same as the IMU packets */
    uint16_t anchor_id;
    uint16_t tag_id;
    float distance_m;
    bool valid;
    uint32_t range_ok;
    uint32_t range_bad;
    float nlos, gap_db, pp_fp;
    float raw_m;
    uint16_t log_anchor;
    bool survey; /* anchor_id/tag_id hold the pair i/j */
    uint16_t dly_i;
    uint16_t dly_j;
} report_item_t;

static QueueHandle_t s_queue;
static volatile bool s_got_ip;
/* Per anchor, written only by the ranging task. */
static uint32_t s_seq[REPORT_MAX_ANCHORS];
static uint32_t s_ok[REPORT_MAX_ANCHORS];
static uint32_t s_bad[REPORT_MAX_ANCHORS];
static struct sockaddr_in s_dest;

/* Runs in the ranging task. Must never block. */
static void on_range(const uwb_range_t *range)
{
    if (s_queue == NULL) {
        return;
    }

    /* The tag does not know the anchor until the first POLL arrives. Without an
     * anchor id the dashboard would invent an "anchor 0", so report nothing. */
    if (range->anchor_id == 0U || range->anchor_id > REPORT_MAX_ANCHORS) {
        return;
    }

    const unsigned i = range->anchor_id - 1U;
    if (range->valid) {
        s_ok[i]++;
    } else {
        s_bad[i]++;
    }


    report_item_t item = {
        .seq = s_seq[i]++,
        .t_ms = range->timestamp_ms,
        .range_ok = s_ok[i],
        .range_bad = s_bad[i],
        .anchor_id = range->anchor_id,
        .tag_id = range->tag_id,
        .distance_m = range->distance_m,
        .raw_m = range->distance_m,
        .valid = range->valid,
        .log_anchor = uwb_poc_get_log_anchor(),
        .nlos = range->nlos,
        .gap_db = range->gap_db,
        .pp_fp = range->pp_fp,
    };

    /* No waiting. If the queue is full the packet is dropped, and the
     * server sees the gap in seq and counts it as lost. */
    (void)xQueueSend(s_queue, &item, 0);
}

static void on_survey(uint16_t i, uint16_t j, float m, uint16_t dly_i, uint16_t dly_j)
{
    report_item_t item = {
        .survey = true, .anchor_id = i, .tag_id = j,
        .distance_m = m, .dly_i = dly_i, .dly_j = dly_j,
    };
    (void)xQueueSend(s_queue, &item, 0);
}

static void report_task(void *arg)
{
    (void)arg;

    int sock = -1;
    uint32_t last_err_ms = 0;
    char buf[448];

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

        if (item.survey) {
            const int n = snprintf(buf, sizeof(buf),
                                   "{\"survey\":1,\"i\":%u,\"j\":%u,\"dist\":%.3f,\"dly_i\":%u,\"dly_j\":%u}",
                                   (unsigned)item.anchor_id, (unsigned)item.tag_id,
                                   (double)item.distance_m, (unsigned)item.dly_i, (unsigned)item.dly_j);
            (void)sendto(sock, buf, n, 0, (struct sockaddr *)&s_dest, sizeof(s_dest));
            continue;
        }

        char dist[16];
        if (item.valid) {
            snprintf(dist, sizeof(dist), "%.3f", (double)item.distance_m);
        } else {
            snprintf(dist, sizeof(dist), "null");
        }

        char raw[16] = "null";
        if (item.valid) {
            snprintf(raw, sizeof(raw), "%.3f", (double)item.raw_m);
        }

        uwb_cal_t cal = {0};
        (void)uwb_poc_get_cal_for(item.anchor_id, &cal);
        char dly_a[16];
        char target[16];
        char cal_avg[16];
        /* On the tag own_dly is the tag's delay and peer_dly the anchor's
         * (0 = the anchor has not reported yet). */
        if (cal.peer_dly != 0U) {
            snprintf(dly_a, sizeof(dly_a), "%u", (unsigned)cal.peer_dly);
        } else {
            snprintf(dly_a, sizeof(dly_a), "null");
        }
        if (cal.target_m > 0.0f) {
            snprintf(target, sizeof(target), "%.3f", (double)cal.target_m);
        } else {
            snprintf(target, sizeof(target), "null");
        }
        if (cal.avg_m >= 0.0f) {
            snprintf(cal_avg, sizeof(cal_avg), "%.3f", (double)cal.avg_m);
        } else {
            snprintf(cal_avg, sizeof(cal_avg), "null");
        }

        char quality[64] = "\"nlos\":null,\"gap_db\":null,\"pp_fp\":null";
        if (item.nlos >= 0.0f) {
            snprintf(quality, sizeof(quality), "\"nlos\":%.2f,\"gap_db\":%.1f,\"pp_fp\":%.1f",
                     (double)item.nlos, (double)item.gap_db, (double)item.pp_fp);
        }

        int len = snprintf(buf, sizeof(buf),
                           "{\"anchor\":%u,\"tag\":%u,\"seq\":%lu,\"dist\":%s,"
                           "\"range_ok\":%lu,\"range_bad\":%lu,"
                           "\"dly_a\":%s,\"dly_t\":%u,\"cal\":%u,"
                           "\"target\":%s,\"cal_avg\":%s,%s,"
                           "\"raw\":%s,\"log\":%u,\"t_ms\":%lu}",
                           (unsigned)item.anchor_id,
                           (unsigned)item.tag_id,
                           (unsigned long)item.seq,
                           dist,
                           (unsigned long)item.range_ok,
                           (unsigned long)item.range_bad,
                           dly_a,
                           (unsigned)cal.own_dly,
                           (unsigned)cal.state,
                           target,
                           cal_avg,
                           quality,
                           raw,
                           (unsigned)item.log_anchor,
                           (unsigned long)item.t_ms);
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

/*
 * Commands from the dashboard (UDP, JSON), accepted only from the server IP:
 *   {"cmd":"target","anchor":2,"dist":1.500}  start tuning that anchor
 *   {"cmd":"stop","anchor":2}                 stop tuning, keep current delays
 *   {"cmd":"log","anchor":2}                  accuracy logging on anchor 2, 0 = off
 * "anchor" defaults to 1.
 */
static float cmd_number(const char *msg, const char *key, float fallback)
{
    const char *p = strstr(msg, key);
    p = (p != NULL) ? strchr(p, ':') : NULL;
    return (p != NULL) ? strtof(p + 1, NULL) : fallback;
}

static void handle_cmd(const char *msg)
{
    if (strstr(msg, "\"log\"") != NULL) {
        const float a = cmd_number(msg, "\"anchor\"", -1.0f);
        if (a >= 0.0f && a <= REPORT_MAX_ANCHORS) {
            uwb_poc_set_survey(false);
            uwb_poc_set_log_anchor((uint16_t)a);
        }
        return;
    }
    if (strstr(msg, "\"survey\"") != NULL) {
        uwb_poc_set_survey(cmd_number(msg, "\"on\"", 0.0f) > 0.5f);
        return;
    }
    if (strstr(msg, "\"setdly\"") != NULL) {
        const float node = cmd_number(msg, "\"anchor\"", -1.0f);
        const float dly = cmd_number(msg, "\"dly\"", 0.0f);
        if (node >= 0.0f && node <= REPORT_MAX_ANCHORS && dly >= 15000.0f && dly <= 18000.0f) {
            uwb_poc_queue_delay((uint16_t)node, (uint16_t)dly);
        }
        return;
    }
    const float a = cmd_number(msg, "\"anchor\"", 1.0f);
    if (!(a >= 1.0f && a <= REPORT_MAX_ANCHORS)) {
        return;
    }
    const uint16_t anchor_id = (uint16_t)a;

    if (strstr(msg, "\"target\"") != NULL) {
        const float v = cmd_number(msg, "\"dist\"", 0.0f);
        if (uwb_poc_cal_set_target(anchor_id, v) != ESP_OK) {
            ESP_LOGW(TAG, "ignored true distance %.3f for anchor %u", (double)v, (unsigned)anchor_id);
        }
    } else if (strstr(msg, "\"stop\"") != NULL) {
        (void)uwb_poc_cal_stop(anchor_id);
    }
}

static void cmd_task(void *arg)
{
    (void)arg;

    int sock = -1;
    for (;;) {
        if (sock < 0) {
            sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            struct sockaddr_in local = {0};
            local.sin_family = AF_INET;
            local.sin_addr.s_addr = htonl(INADDR_ANY);
            local.sin_port = htons(UWB_POC_CMD_PORT);
            if (sock < 0 || bind(sock, (struct sockaddr *)&local, sizeof(local)) != 0) {
                ESP_LOGW(TAG, "command socket not ready errno=%d, retrying", errno);
                if (sock >= 0) {
                    close(sock);
                    sock = -1;
                }
                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
            }
            ESP_LOGI(TAG, "listening for dashboard commands on UDP %d",
                     UWB_POC_CMD_PORT);
        }

        char msg[96];
        struct sockaddr_in from = {0};
        socklen_t from_len = sizeof(from);
        int n = recvfrom(sock, msg, sizeof(msg) - 1, 0,
                         (struct sockaddr *)&from, &from_len);
        if (n <= 0) {
            ESP_LOGW(TAG, "command recv failed errno=%d", errno);
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        msg[n] = '\0';
        char from_ip[16];
        char want_ip[16];
        inet_ntoa_r(from.sin_addr, from_ip, sizeof(from_ip));
        inet_ntoa_r(s_dest.sin_addr, want_ip, sizeof(want_ip));
        ESP_LOGI(TAG, "command from %s: %s", from_ip, msg);
        if (from.sin_addr.s_addr != s_dest.sin_addr.s_addr) {
            ESP_LOGW(TAG, "command ignored: sender %s is not the dashboard server %s",
                     from_ip, want_ip);
            continue;
        }
        handle_cmd(msg);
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
                 UWB_POC_SERVER_IP,
                 UWB_POC_SERVER_PORT);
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
    strlcpy((char *)wc.sta.ssid, UWB_POC_WIFI_SSID, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, UWB_POC_WIFI_PASSWORD,
            sizeof(wc.sta.password));
    wc.sta.threshold.authmode =
        (UWB_POC_WIFI_PASSWORD[0] == '\0') ? WIFI_AUTH_OPEN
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

    ESP_LOGI(TAG, "Wi-Fi started, joining \"%s\"", UWB_POC_WIFI_SSID);
    return ESP_OK;
}

#if UWB_POC_IMU_ENABLED
/* MPU-6050: gyro +/-500 deg/s, accel +/-2 g, 44 Hz low-pass. */
#define IMU_TIMEOUT_MS 5

static esp_err_t imu_write(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val)
{
    const uint8_t b[2] = { reg, val };
    return i2c_master_transmit(dev, b, sizeof(b), IMU_TIMEOUT_MS);
}

static esp_err_t imu_setup(i2c_master_dev_handle_t dev)
{
    esp_err_t ret = imu_write(dev, 0x6B, 0x01); /* wake, gyro clock */
    if (ret == ESP_OK) ret = imu_write(dev, 0x1A, 0x03); /* low-pass */
    if (ret == ESP_OK) ret = imu_write(dev, 0x1B, 0x08); /* gyro range */
    if (ret == ESP_OK) ret = imu_write(dev, 0x1C, 0x00); /* accel range */
    return ret;
}

static float imu_word(const uint8_t *p)
{
    return (float)(int16_t)(((uint16_t)p[0] << 8) | p[1]);
}

/* Runs on the Wi-Fi core. Ranging runs on the other core. */
static void imu_task(void *arg)
{
    (void)arg;

    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = UWB_POC_IMU_PIN_SDA,
        .scl_io_num = UWB_POC_IMU_PIN_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = UWB_POC_IMU_ADDR,
        .scl_speed_hz = 400000,
    };
    i2c_master_bus_handle_t bus;
    i2c_master_dev_handle_t dev;
    if (i2c_new_master_bus(&bus_cfg, &bus) != ESP_OK ||
        i2c_master_bus_add_device(bus, &dev_cfg, &dev) != ESP_OK) {
        ESP_LOGE(TAG, "IMU: I2C init failed");
        vTaskDelete(NULL);
        return;
    }

    const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    bool ready = false;
    uint32_t seq = 0;
    char buf[192];

    for (;;) {
        if (!ready) {
            ready = imu_setup(dev) == ESP_OK;
            if (!ready) {
                ESP_LOGW(TAG, "IMU not found at 0x%02x, retrying", UWB_POC_IMU_ADDR);
                (void)i2c_master_bus_reset(bus);
                vTaskDelay(pdMS_TO_TICKS(2000));
                continue;
            }
            ESP_LOGI(TAG, "IMU ready");
            vTaskDelay(pdMS_TO_TICKS(100)); /* gyro start-up */
        }

        vTaskDelay(pdMS_TO_TICKS(UWB_POC_IMU_PERIOD_MS));

        const uint8_t reg = 0x3B;
        uint8_t d[14];
        const uint32_t t_ms = (uint32_t)(esp_timer_get_time() / 1000ULL);
        if (i2c_master_transmit_receive(dev, &reg, 1, d, sizeof(d),
                                        IMU_TIMEOUT_MS) != ESP_OK) {
            ready = false;
            continue;
        }
        if (!s_got_ip || sock < 0) {
            continue;
        }

        /* accel in m/s^2, gyro in deg/s, sensor axes, bias not removed */
        const float a = 9.80665f / 16384.0f;
        const float g = 1.0f / 65.5f;
        const int len = snprintf(buf, sizeof(buf),
            "{\"imu\":1,\"seq\":%lu,\"t_ms\":%lu,"
            "\"ax\":%.3f,\"ay\":%.3f,\"az\":%.3f,"
            "\"gx\":%.2f,\"gy\":%.2f,\"gz\":%.2f}",
            (unsigned long)seq++, (unsigned long)t_ms,
            (double)(imu_word(&d[0]) * a), (double)(imu_word(&d[2]) * a),
            (double)(imu_word(&d[4]) * a), (double)(imu_word(&d[8]) * g),
            (double)(imu_word(&d[10]) * g), (double)(imu_word(&d[12]) * g));
        if (len > 0 && len < (int)sizeof(buf)) {
            (void)sendto(sock, buf, len, 0,
                         (struct sockaddr *)&s_dest, sizeof(s_dest));
        }
    }
}
#endif

esp_err_t uwb_report_start(void)
{
    if (s_queue != NULL) {
        return ESP_OK;
    }

    memset(&s_dest, 0, sizeof(s_dest));
    s_dest.sin_family = AF_INET;
    s_dest.sin_port = htons(UWB_POC_SERVER_PORT);
    if (inet_pton(AF_INET, UWB_POC_SERVER_IP, &s_dest.sin_addr) != 1) {
        ESP_LOGE(TAG, "bad server IP \"%s\"", UWB_POC_SERVER_IP);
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

    if (xTaskCreatePinnedToCore(cmd_task, "uwb_cmd", CMD_TASK_STACK_BYTES, NULL,
                                CMD_TASK_PRIORITY, NULL, REPORT_TASK_CORE) != pdPASS) {
        ESP_LOGW(TAG, "command task not started, dashboard cannot set the true distance");
    }

#if UWB_POC_IMU_ENABLED
    if (xTaskCreatePinnedToCore(imu_task, "uwb_imu", 4096, NULL,
                                CMD_TASK_PRIORITY, NULL, REPORT_TASK_CORE) != pdPASS) {
        ESP_LOGW(TAG, "IMU task not started");
    }
#endif

    (void)uwb_poc_set_survey_callback(on_survey);
    return uwb_poc_set_range_callback(on_range);
}
