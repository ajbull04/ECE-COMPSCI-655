idf_component_register(SRCS "app_main.c" "network.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES esp_system esp_hw_support esp_wifi esp_event
                                     esp_netif esp_http_client nvs_flash json)
