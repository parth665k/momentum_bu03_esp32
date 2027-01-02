#include "uwb_poc_internal.h"

#include "deca_device_api.h"
#include "deca_probe_interface.h"
#include "esp_log.h"
#include "uwb_poc_config.h"
#include "uwb_port.h"

static const char *TAG = "UWB_POC_CONFIG";

static bool s_driver_probed;

static esp_err_t uwb_poc_probe_driver(void)
{
    if (s_driver_probed) {
        return ESP_OK;
    }

    port_set_dw_ic_spi_slowrate();

    int32_t ret = dwt_probe((struct dwt_probe_s *)&dw3000_probe_interf);
    if (ret != DWT_SUCCESS) {
        ESP_LOGE(TAG, "dwt_probe failed: %ld", (long)ret);
        return ESP_ERR_NOT_FOUND;
    }

    s_driver_probed = true;
    return ESP_OK;
}

esp_err_t uwb_poc_read_device_id(uint32_t *device_id)
{
    if (device_id == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *device_id = 0;

    esp_err_t ret = uwb_poc_probe_driver();
    if (ret != ESP_OK) {
        return ret;
    }

    /*
     * dwt_readdevid() needs the driver's private data, which is only set up
     * by dwt_initialise(). Read DEV_ID (register 0x00) over raw SPI instead,
     * exactly as dwt_probe() does, so the ID gate works before init.
     */
    uint8_t addr = 0x00;
    uint8_t buf[4] = {0};
    if (readfromspi(sizeof(addr), &addr, sizeof(buf), buf) != 0) {
        ESP_LOGE(TAG, "DEV_ID SPI read failed");
        return ESP_FAIL;
    }

    *device_id = ((uint32_t)buf[3] << 24) |
                 ((uint32_t)buf[2] << 16) |
                 ((uint32_t)buf[1] << 8) |
                 (uint32_t)buf[0];
    ESP_LOGI(TAG, "DW3000 device ID read: 0x%08lx", (unsigned long)*device_id);
    return ESP_OK;
}

esp_err_t uwb_poc_driver_init(void)
{
    esp_err_t ret = uwb_poc_probe_driver();
    if (ret != ESP_OK) {
        return ret;
    }

    port_set_dw_ic_spi_slowrate();

    int32_t init_ret = dwt_initialise(DWT_READ_OTP_PID |
                                      DWT_READ_OTP_LID |
                                      DWT_READ_OTP_BAT |
                                      DWT_READ_OTP_TMP);
    if (init_ret != DWT_SUCCESS) {
        ESP_LOGE(TAG, "dwt_initialise failed: %ld", (long)init_ret);
        return ESP_FAIL;
    }

    (void)dwt_setdwstate(DWT_DW_IDLE);

    ESP_LOGI(TAG, "DW3000 driver initialized");
    return ESP_OK;
}

esp_err_t uwb_poc_apply_default_config(void)
{
    dwt_config_t config = {
        .chan = UWB_POC_DEFAULT_CHANNEL,
        .txPreambLength = DWT_PLEN_128,
        .rxPAC = DWT_PAC8,
        .txCode = 9,
        .rxCode = 9,
        .sfdType = DWT_SFD_IEEE_4Z,
        .dataRate = DWT_BR_6M8,
        .phrMode = DWT_PHRMODE_STD,
        .phrRate = DWT_PHRRATE_STD,
        .sfdTO = 129,
        .stsMode = (dwt_sts_mode_e)(DWT_STS_MODE_1 | DWT_STS_MODE_SDC),
        .stsLength = DWT_STS_LEN_128,
        .pdoaMode = DWT_PDOA_M0,
    };

    int32_t ret = dwt_configure(&config);
    if (ret != DWT_SUCCESS) {
        ESP_LOGE(TAG, "dwt_configure failed: %ld", (long)ret);
        return ESP_FAIL;
    }

    /* Without this the first-path and power registers read 0. */
    dwt_configciadiag(DW_CIA_DIAG_LOG_ALL);

    const uint16_t ant_dly = uwb_poc_cal_radio_delay(); /* saved value + temperature offset */
    dwt_setrxantennadelay(ant_dly);
    dwt_settxantennadelay(ant_dly);
    dwt_configuretxrf(&(dwt_txconfig_t) {
        .PGdly = 0x34,
        .power = 0xFFFFFFFFUL,
        .PGcount = 0,
    });

    /* BU03 pin 22 is DW3000 GPIO8/IRQ. Select the IRQ function explicitly. */
    dwt_setgpiomode(GPIO8_FUNC_MASK, DW3000_GPIO_PIN8_IRQ);

    /*
     * Only the events consumed by the DS-TWR state machine are routed to
     * the IRQ pin. Status is still read/cleared over SPI by the ranging task.
     */
    const uint32_t irq_mask = DWT_INT_TXFRS_BIT_MASK |
                              DWT_INT_RXFCG_BIT_MASK |
                              SYS_STATUS_ALL_RX_TO |
                              SYS_STATUS_ALL_RX_ERR;
    dwt_setinterrupt(irq_mask, 0U, DWT_ENABLE_INT_ONLY);

    port_set_dw_ic_spi_fastrate();

    ESP_LOGI(TAG,
             "DW3000 PHY configured ch=%u rate=%u kbps plen=128 sts=128 pac=8 code=9",
             UWB_POC_DEFAULT_CHANNEL,
             UWB_POC_DEFAULT_DATA_RATE);
    return ESP_OK;
}
