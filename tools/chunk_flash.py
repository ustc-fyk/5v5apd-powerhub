#!/usr/bin/env python3
"""通过 CDC 串口桥（达妙 USB-CAN 的 HDSC 口）烧录 ESP32-S3 用。
把 ESP32-S3 stub 的块大小从 16 KB 改成 1 KB，其余参数和 esptool 完全一样：
  python chunk_flash.py --chip esp32s3 --port /dev/ttyACM0 --baud 115200 --before no_reset --after no_reset write_flash @flash_args
"""
from esptool.targets import esp32s3

esp32s3.ESP32S3StubLoader.FLASH_WRITE_SIZE = 0x400

import esptool

if __name__ == "__main__":
    esptool._main()
