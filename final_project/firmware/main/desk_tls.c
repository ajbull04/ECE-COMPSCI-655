#include "desk_tls.h"

#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

#include "esp_log.h"
#include "esp_netif_sntp.h"

#if CONFIG_DESK_TLS_ENABLE
static const char *TAG = "desk_tls";
extern const unsigned char certificate[] asm("_binary_desk_pi_certificate_start");
#endif

const char *desk_tls_certificate(void)
{
#if CONFIG_DESK_TLS_ENABLE
    return (const char *)certificate;
#else
    return NULL;
#endif
}

void desk_tls_init_clock(void)
{
#if CONFIG_DESK_TLS_ENABLE
    // Pairing writes the Mac's UTC time along with the trusted certificate.
    // Use that last known time at boot, then let SNTP correct it online.
    char *end = NULL;
    long long epoch = strtoll(CONFIG_DESK_TLS_BOOTSTRAP_EPOCH, &end, 10);
    if (!end || *end || epoch < 1704067200LL || epoch > 4102444800LL) {
        ESP_LOGE(TAG, "Invalid TLS clock seed; run the pairing helper with --tls");
        return;
    }
    if (time(NULL) < epoch) {
        struct timeval now = {.tv_sec = (time_t)epoch};
        settimeofday(&now, NULL);
        ESP_LOGI(TAG, "Clock bootstrapped from pairing time for certificate validation");
    }
#endif
}

bool desk_tls_clock_ready(void)
{
    return time(NULL) >= 1704067200LL;
}

void desk_tls_start_time_sync(void)
{
#if CONFIG_DESK_TLS_ENABLE
    static bool started;
    if (!started) {
        esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
        esp_err_t err = esp_netif_sntp_init(&config);
        if (err == ESP_OK) started = true;
        else ESP_LOGW(TAG, "SNTP initialization failed: %s", esp_err_to_name(err));
    }
#endif
}
