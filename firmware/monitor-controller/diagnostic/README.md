# Passive S3 DDC wiring diagnostic

ESP-IDF 5.5.1 application for the owner's S3 N16R8, with SDA on GPIO8/LV2
and SCL on GPIO9/LV1. USB Serial/JTAG provides the console. PSRAM is configured
as octal 80 MHz; flash is DIO 40 MHz, 16 MB. No credentials are required.

Both DDC pins are inputs throughout application operation. There is no I2C
master, scan, bus-clear, STOP generation, output driver, LED code, Wi-Fi or BLE.
The IDF PCNT driver briefly enables each internal pull-up during channel
creation; this application immediately disables it before starting observation.

The application reports physical flash size, initialized PSRAM size, internal
free heap and GPIO configuration. Every second it logs instantaneous digital
SCL/SDA levels, approximate transition counts for each line, and LOW sample
counts from 10 ms polling. PCNT counts both edge directions in hardware, with
overflow accumulation. Short counter read/reset gaps can miss edges. Polling
can miss LOW pulses or alias traffic. Counts are not decoded I2C, proof of a
continuously idle/LOW bus, rise-time measurements or arbitration validation.
Digital inputs do not measure voltage.

Build from this directory with the ESP-IDF environment active:

```sh
idf.py -DIDF_TARGET=esp32s3 build
idf.py -p /dev/cu.usbmodem2101 flash
idf.py -p /dev/cu.usbmodem2101 monitor
```

Flashing uses normal ROM reset behavior. Application input-only operation does
not validate reset/power-off isolation. Keep the shifter/ESP USB-powered while
its HDMI branches are attached. Disconnect the HDMI signal branches before
removing ESP power. Never connect HDMI18 to the ESP 5 V rail.

This is a separate diagnostic application, not the Matter/OpenDDPM controller.
Do not include its passive-only claim in a future application that transmits.
