#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Join Wi-Fi and send every finished range result to the dashboard server
 * over UDP (one JSON object per datagram). Call it on the tag (the node that
 * computes the distance) before uwb_poc_start(). The ranging task only drops
 * results into a queue, so a slow or missing network can never block ranging.
 */
esp_err_t uwb_report_start(void);

#ifdef __cplusplus
}
#endif
