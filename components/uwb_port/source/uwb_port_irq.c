#include "uwb_port.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "uwb_poc_config.h"

static const char *TAG = "UWB_PORT_IRQ";

/*
 * BU03 pin 22 is DW3000 GPIO8/IRQ.
 * The IRQ output is active-high by default, so use a rising-edge interrupt.
 * Internal pull-up and pull-down resistors are disabled.
 */
static SemaphoreHandle_t s_irq_semaphore;
static bool s_irq_initialized;
static volatile int s_isr_core = -1;

static void uwb_port_irq_gpio_isr(void *arg)
{
    (void)arg;
    s_isr_core = (int)xPortGetCoreID();

    BaseType_t higher_priority_task_woken = pdFALSE;
    if (s_irq_semaphore != NULL) {
        (void)xSemaphoreGiveFromISR(s_irq_semaphore,
                                    &higher_priority_task_woken);
    }

    if (higher_priority_task_woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

esp_err_t uwb_port_irq_init(void)
{
    if (s_irq_initialized) {
        return ESP_OK;
    }

    s_irq_semaphore = xSemaphoreCreateBinary();
    if (s_irq_semaphore == NULL) {
        ESP_LOGE(TAG, "failed to create IRQ semaphore");
        return ESP_ERR_NO_MEM;
    }

    gpio_config_t irq_config = {
        .pin_bit_mask = 1ULL << UWB_POC_PIN_IRQ,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_POSEDGE,
    };

    esp_err_t ret = gpio_config(&irq_config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "IRQ GPIO config failed: %s", esp_err_to_name(ret));
        vSemaphoreDelete(s_irq_semaphore);
        s_irq_semaphore = NULL;
        return ret;
    }

    ret = gpio_install_isr_service(0);
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "GPIO ISR service install failed: %s", esp_err_to_name(ret));
        vSemaphoreDelete(s_irq_semaphore);
        s_irq_semaphore = NULL;
        return ret;
    }

    ret = gpio_isr_handler_add(UWB_POC_PIN_IRQ, uwb_port_irq_gpio_isr, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "GPIO ISR handler registration failed: %s",
                 esp_err_to_name(ret));
        vSemaphoreDelete(s_irq_semaphore);
        s_irq_semaphore = NULL;
        return ret;
    }

    ret = gpio_intr_enable(UWB_POC_PIN_IRQ);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "GPIO IRQ enable failed: %s", esp_err_to_name(ret));
        (void)gpio_isr_handler_remove(UWB_POC_PIN_IRQ);
        vSemaphoreDelete(s_irq_semaphore);
        s_irq_semaphore = NULL;
        return ret;
    }

    s_irq_initialized = true;
    ESP_LOGI(TAG, "IRQ interrupt initialized GPIO=%d edge=positive", UWB_POC_PIN_IRQ);
    return ESP_OK;
}

int uwb_port_irq_core(void)
{
    return s_isr_core;
}

bool uwb_port_irq_is_asserted(void)
{
    return gpio_get_level(UWB_POC_PIN_IRQ) != 0;
}

bool uwb_port_irq_wait(uint32_t timeout_ms)
{
    if (s_irq_semaphore == NULL) {
        return false;
    }

    TickType_t timeout_ticks = pdMS_TO_TICKS(timeout_ms);
    if (timeout_ms > 0U && timeout_ticks == 0U) {
        timeout_ticks = 1U;
    }

    return xSemaphoreTake(s_irq_semaphore, timeout_ticks) == pdTRUE;
}
