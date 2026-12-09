/*
 * Per-task CPU usage and core placement, printed from the report/diag side
 * (core 0, main task). Nothing here runs in the ranging path.
 *
 * Needs, in menuconfig (Component config -> FreeRTOS -> Kernel):
 *   CONFIG_FREERTOS_USE_TRACE_FACILITY=y
 *   CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y
 *
 * Why it is built this way: uxTaskGetSystemState() scans every task's stack
 * inside a kernel critical section (measured ~1.35 ms with 13 tasks), which
 * blocks interrupts and the scheduler lock on both cores. So it is called only
 * to (re)build the task list. Each window then reads only the run-time counter
 * of each cached task with vTaskGetInfo(..., pdFALSE, ...), which skips the
 * stack scan. Stack high-water marks are read separately and rarely, per task
 * with uxTaskGetStackHighWaterMark(), outside any critical section (a
 * high-water mark only ever decreases, so reading it rarely loses nothing).
 *
 * cpu% is the share of ONE core's time the task used in the window. Time spent
 * in an ISR is charged to the task that was interrupted, so ISR load that hits
 * the idle task shows up as idle.
 *
 * Total time is esp_timer_get_time(), which is the default run-time-stats
 * clock (CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER). If you change that
 * clock option, change s_now() too.
 *
 * Task list is refreshed when the task count changes. A task deleted and
 * another created inside one window (same count) would go unnoticed.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "uwb_poc.h"
#include "uwb_poc_config.h"
#include "uwb_port.h"

static const char *TAG = "UWB_PERF";

#if (configGENERATE_RUN_TIME_STATS == 1) && (configUSE_TRACE_FACILITY == 1)

#define PERF_MAX_TASKS 40

typedef struct {
    TaskHandle_t handle;
    char name[configMAX_TASK_NAME_LEN];
    BaseType_t core;
    UBaseType_t prio;
    configRUN_TIME_COUNTER_TYPE run;      /* counter at the previous window */
    configRUN_TIME_COUNTER_TYPE cur;      /* counter at this window */
    uint32_t stack_min_free;              /* 0 = not measured yet */
} perf_task_t;

static perf_task_t s_t[PERF_MAX_TASKS];
static size_t s_n;
static UBaseType_t s_listed_count;
static configRUN_TIME_COUNTER_TYPE s_prev_total;
static bool s_have_prev;
static int64_t s_read_max_us;
static int64_t s_last_stack_us;

static configRUN_TIME_COUNTER_TYPE s_now(void)
{
    return (configRUN_TIME_COUNTER_TYPE)esp_timer_get_time();
}

/* Rebuild the cached task list. Uses the expensive call, so only on change. */
static bool refresh_list(void)
{
    static TaskStatus_t snap[PERF_MAX_TASKS];
    const UBaseType_t count = uxTaskGetNumberOfTasks();
    if (count > PERF_MAX_TASKS) {
        ESP_LOGW(TAG, "%u tasks, limit %d: raise PERF_MAX_TASKS", (unsigned)count, PERF_MAX_TASKS);
        return false;
    }

    configRUN_TIME_COUNTER_TYPE dummy = 0;
    const int64_t t0 = esp_timer_get_time();
    const UBaseType_t n = uxTaskGetSystemState(snap, PERF_MAX_TASKS, &dummy);
    const int64_t us = esp_timer_get_time() - t0;
    ESP_LOGI(TAG, "task list rebuilt: %u tasks, call took %lld us (one-off, not per window)",
             (unsigned)n, (long long)us);

    static perf_task_t fresh[PERF_MAX_TASKS]; /* static: main task stack is small */
    memset(fresh, 0, sizeof(fresh));
    for (UBaseType_t i = 0; i < n; ++i) {
        fresh[i].handle = snap[i].xHandle;
        strncpy(fresh[i].name, snap[i].pcTaskName, sizeof(fresh[i].name) - 1);
        fresh[i].core = xTaskGetCoreID(snap[i].xHandle);
        fresh[i].prio = snap[i].uxCurrentPriority;
        fresh[i].run = snap[i].ulRunTimeCounter;
        fresh[i].cur = snap[i].ulRunTimeCounter;
        for (size_t k = 0; k < s_n; ++k) {  /* keep known stack figures */
            if (s_t[k].handle == fresh[i].handle) {
                fresh[i].stack_min_free = s_t[k].stack_min_free;
            }
        }
    }
    memcpy(s_t, fresh, sizeof(s_t));
    s_n = n;
    s_listed_count = count;
    s_have_prev = false; /* run counters restart from this snapshot */
    return true;
}

static int64_t stack_pass(void)
{
    const int64_t t0 = esp_timer_get_time();
    for (size_t i = 0; i < s_n; ++i) {
        s_t[i].stack_min_free = (uint32_t)uxTaskGetStackHighWaterMark(s_t[i].handle);
    }
    s_last_stack_us = esp_timer_get_time();
    return s_last_stack_us - t0;
}

static void core_str(BaseType_t core, char *out, size_t n)
{
    if (core == 0 || core == 1) {
        snprintf(out, n, "%d", (int)core);
    } else {
        snprintf(out, n, "any");
    }
}

void uwb_poc_perf_report(void)
{
    int64_t stack_us = -1;

    if (s_n == 0 || uxTaskGetNumberOfTasks() != s_listed_count) {
        if (!refresh_list()) {
            return;
        }
        stack_us = stack_pass();
    }

    /* Cheap read: run-time counter of each cached task, no stack scan. */
    const int64_t t0 = esp_timer_get_time();
    const configRUN_TIME_COUNTER_TYPE total = s_now();
    for (size_t i = 0; i < s_n; ++i) {
        TaskStatus_t st;
        vTaskGetInfo(s_t[i].handle, &st, pdFALSE, eRunning);
        s_t[i].cur = st.ulRunTimeCounter;
        s_t[i].prio = st.uxCurrentPriority;
    }
    const int64_t read_us = esp_timer_get_time() - t0;
    if (read_us > s_read_max_us) {
        s_read_max_us = read_us;
    }

    if ((esp_timer_get_time() - s_last_stack_us) >= (int64_t)UWB_POC_PERF_STACK_PERIOD_MS * 1000) {
        stack_us = stack_pass();
    }

    if (s_have_prev) {
        const configRUN_TIME_COUNTER_TYPE dtotal = total - s_prev_total;
        if (dtotal > 0) {
            uint32_t pct10[PERF_MAX_TASKS];
            uint32_t idle10[2] = {0, 0};

            for (size_t i = 0; i < s_n; ++i) {
                const configRUN_TIME_COUNTER_TYPE d = s_t[i].cur - s_t[i].run;
                pct10[i] = (uint32_t)(((uint64_t)d * 1000ULL) / (uint64_t)dtotal);
                if (strncmp(s_t[i].name, "IDLE", 4) == 0 && (s_t[i].core == 0 || s_t[i].core == 1)) {
                    idle10[s_t[i].core] = pct10[i];
                }
            }

            ESP_LOGI(TAG, "---- window %llu ms | caller core %d | UWB IRQ ISR core %d ----",
                     (unsigned long long)(dtotal / 1000), (int)xPortGetCoreID(),
                     uwb_port_irq_core());
            ESP_LOGI(TAG, "core0 busy %u.%u%%   core1 busy %u.%u%%   stats read last %lld us, max %lld us",
                     (unsigned)((1000U - idle10[0]) / 10U), (unsigned)((1000U - idle10[0]) % 10U),
                     (unsigned)((1000U - idle10[1]) / 10U), (unsigned)((1000U - idle10[1]) % 10U),
                     (long long)read_us, (long long)s_read_max_us);
            if (stack_us >= 0) {
                ESP_LOGI(TAG, "stack pass took %lld us (per-task, preemptible, every %d s)",
                         (long long)stack_us, UWB_POC_PERF_STACK_PERIOD_MS / 1000);
            }
            ESP_LOGI(TAG, "%-16s core prio   cpu%%  stack_min_free", "task");

            /* Print highest cpu% first. */
            bool printed[PERF_MAX_TASKS] = {false};
            for (size_t k = 0; k < s_n; ++k) {
                int best = -1;
                for (size_t i = 0; i < s_n; ++i) {
                    if (!printed[i] && (best < 0 || pct10[i] > pct10[best])) {
                        best = (int)i;
                    }
                }
                printed[best] = true;
                char c[8];
                core_str(s_t[best].core, c, sizeof(c));
                ESP_LOGI(TAG, "%-16s %-4s %4u  %3u.%u  %lu", s_t[best].name, c,
                         (unsigned)s_t[best].prio,
                         (unsigned)(pct10[best] / 10U), (unsigned)(pct10[best] % 10U),
                         (unsigned long)s_t[best].stack_min_free);
            }
        }
    }

    for (size_t i = 0; i < s_n; ++i) {
        s_t[i].run = s_t[i].cur;
    }
    s_prev_total = total;
    s_have_prev = true;
}

#else

void uwb_poc_perf_report(void)
{
    static bool warned;
    if (!warned) {
        warned = true;
        ESP_LOGW(TAG, "run-time stats off: enable CONFIG_FREERTOS_USE_TRACE_FACILITY and "
                      "CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS");
    }
}

#endif
