# Bluetooth radio for Retro Metro

The ESP32-P4 has no radio, and the ESP32-C6 on the ESP32-P4-Function-EV-Board only does Bluetooth LE. A PS5 DualSense needs Bluetooth Classic. This firmware turns a board with an **original ESP32** (not an S2, S3, C3 or C6) into the radio: it runs only the Bluetooth controller and passes its data to the ESP32-P4 over a UART. Everything else runs on the ESP32-P4 (`src/input/bt_gamepad.c`, `src/input/bt_hci_uart.c`).

## Wiring

Disconnect the power from both boards first.

| ESP32-P4-Function-EV-Board, header J1 | Signal of the P4 | ESP32 |
| --- | --- | --- |
| Pin 13 (GPIO20) | TX | GPIO18 (RX) |
| Pin 11 (GPIO21) | RX | GPIO5 (TX) |
| Pin 12 (GPIO22) | RTS | GPIO23 (CTS) |
| Pin 7 (GPIO23) | CTS | GPIO19 (RTS) |
| Pin 14, or another GND | GND | GND |
| Pin 2 or 4 | 5 V | 5V / VIN |

- All six wires are needed: the ESP32's controller only works with RTS and CTS.
- Both boards use 3.3 V signals, so no level shifter is needed.
- Keep the wires short, 20 cm at most: the UART runs at 921600 baud.
- **Never power the ESP32 from the 5 V pin and its own USB cable at the same time.** Unplug the 5 V wire before you connect the cable.

## Flashing

Once, over the ESP32's own USB port and with the 5 V wire unplugged:

```sh
cd extras/bt_controller_esp32
pio run -t upload
```

## Use

1. In Retro Metro, open Controller settings and switch **Bluetooth** on. **Bluetooth status** says "The ESP32 doesn't answer" if the wiring or the firmware is wrong; correct it, then switch Bluetooth off and on.
2. Choose **Pair a Bluetooth controller** and hold Create and PS on the DualSense until its light flashes quickly.
3. From then on, pressing PS connects it.

One Bluetooth controller works at a time, next to USB gamepads.
