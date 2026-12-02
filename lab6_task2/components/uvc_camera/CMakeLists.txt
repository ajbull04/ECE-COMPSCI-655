idf_component_register(SRCS "uvc_camera.c"
                    INCLUDE_DIRS "include"
                    REQUIRES usb
                    PRIV_REQUIRES esp_timer)
