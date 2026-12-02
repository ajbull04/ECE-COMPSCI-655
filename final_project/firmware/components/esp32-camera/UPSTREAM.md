Source: https://github.com/espressif/esp32-camera
Commit: f5257073e2a41c945eb618570a76063b8e4eed18
License: Apache-2.0 (LICENSE retained).
Driver implementation sources are unmodified; esp_camera.h omits the convenience include of img_converters.h. Custom CMake resolves ESP-IDF version from IDF_VER and explicitly declares native driver dependencies. It excludes conversion code and its esp_jpeg dependency: bounded raw RGB565 frames are converted to JPEG on the Pi. Driver sources are built only with DESK_CAMERA_ENABLE; public includes and dependencies remain declared for ESP-IDF requirements discovery.
