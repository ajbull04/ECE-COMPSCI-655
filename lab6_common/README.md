# Lab 6: Common Files

| File | Purpose |
| --- | --- |
| `uart_bridge/` | Optional firmware that turns a second ESP32-S3-BOX-3 into a USB-to-UART adapter for reading the console of your board (see its README) |
| `coco_labels.h` | Names of the 80 COCO categories, indexed by `result_t::category` of the detector |
| `test_image.jpg` | 320x240 baseline JPEG test image (cropped from the `bus.jpg` image of Espressif's [yolo11_detect](https://github.com/espressif/esp-dl/tree/master/examples/yolo11_detect) example) |

`coco_labels.h` and `test_image.jpg` are already included in the `main` folder of the
`lab6_task1` template (`coco_labels.h` also in `lab6_task3`); the copies here are for reference.

Templates (all in C++, one per task):

- `lab6_task1`: Task 1. Display setup, ESP-DL with the detector, and the test image.
- `lab6_task2`: Task 2. Display setup and the USB camera wrapper (`components/uvc_camera`).
- `lab6_task3`: Task 3. Display setup, ESP-DL with the detector, and the USB camera wrapper.
