# Espressif codec drivers

Source: official `espressif/esp_codec_dev` registry archive version 1.5.4, Apache-2.0.

https://components.espressif.com/components/espressif/esp_codec_dev/versions/1.5.4

Shared C sources, headers, platform adapters, AW88298 and ES7210 drivers, and LICENSE are copied unchanged. Other codec implementations, tests, and the registry manifest are omitted. The local CMake and Kconfig files build the two supported codec drivers with the installed ESP-IDF 5.5 toolchain, without network dependency resolution. No Arduino code is used.
