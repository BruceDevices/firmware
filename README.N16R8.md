# Bruce Firmware — ESP32-S3-DevKitC-1 (N16R8)

Кастомная сборка на базе `BruceDevices/firmware` (лицензия AGPL сохранена без изменений) для плат ESP32-S3 с **16 MB Flash** и **8 MB Octal PSRAM**.

## Внесённые изменения
- `boards/ESP-General/ESP-General.ini` (`[env:esp32-s3-devkitc-1-psram]`): включены `qio_opi`, `custom_16Mb.csv`, `flash_mode = qio`, `flash_size = 16MB`, `maximum_size = 16777216` (раздел `LittleFS` увеличен до `11.44 MB`).
- `src/core/tftLogger/tftLogger.cpp`: устранена утечка PSRAM при повторных вызовах `setLogging(true)` (проверки `if (!log)` и `if (!images)` перед `ps_malloc` + проверка свободной PSRAM).
- `src/core/serial_commands/helpers.cpp`: размер раздела `PSRamFS` ограничен `512 * 1024` байт вместо половины всей PSRAM.

## Адреса прошивки (`esptool`)

| Адрес | Файл |
| --- | --- |
| `0x00000000` | `bootloader.bin` |
| `0x00008000` | `partitions.bin` |
| `0x0000e000` | `boot_app0.bin` |
| `0x00010000` | `firmware.bin` |

```bash
esptool --chip esp32s3 --port /dev/ttyACM0 --baud 460800 write_flash \
  0x00000000 bootloader.bin \
  0x00008000 partitions.bin \
  0x0000e000 boot_app0.bin \
  0x00010000 firmware.bin
```

> Переход с `custom_8Mb.csv` на `custom_16Mb.csv` смещает раздел `LittleFS`. Перед первой прошивкой сохраните копии `bruce.conf` и `brucePins.conf`.

## Сборка из исходников
```bash
pio run -e esp32-s3-devkitc-1-psram
```
