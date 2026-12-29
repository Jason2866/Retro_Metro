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
| Pin 14, or another GND (pin 6) | GND | GND |

These five wires are always needed: the ESP32's controller only works with RTS and CTS. The power comes on top, see below.

- Both boards use 3.3 V signals, so no level shifter is needed.
- Keep the wires short, 20 cm at most: the UART runs at 921600 baud.

### Power

Choose **one** of these, depending on the ESP32 board:

| ESP32 board | Power |
| --- | --- |
| Has a pin marked 5V or VIN | J1 pin 2 or 4 (5 V) to **5V / VIN** |
| Has only a 3V or 3V3 pin (for example boards of the LOLIN32 Lite type), or is a bare module | J1 pin 1 (3.3 V) to **3V / 3V3** |
| Any board with a USB socket | A USB cable from a power supply or a powered hub to the ESP32, and no power wire from J1. GND stays connected |

- **J1 pin 2, right next to pin 1, carries 5 V. 5 V on the ESP32's 3V pin can destroy it.** Check this wire twice before you switch the power on.
- **Never use two of them at the same time.** Unplug the power wire from J1 before you connect the ESP32's USB cable, also for flashing.
- Leave a battery socket on the ESP32 board empty: it is for a lithium battery, not for 5 V.
- VP and VN on some boards are measuring inputs (GPIO36 and GPIO39), not power pins.
- With 3.3 V, the ESP32's current peaks load the supply of the ESP32-P4 board directly. If a board restarts or the connection drops, put a capacitor of 100 to 470 µF between 3V and GND at the ESP32, or power it over USB.

## Flashing

Once, over the ESP32's own USB port and with the power wire from J1 unplugged:

```sh
cd extras/bt_controller_esp32
pio run -t upload
```

A bare module has no USB port. It needs a USB-to-UART adapter with **3.3 V signals**:

1. Connect the adapter's TX to GPIO3 (RXD0), its RX to GPIO1 (TXD0), and GND to GND.
2. Power the module with 3.3 V from a supply that delivers at least 500 mA; the 3.3 V pin of many adapters is too weak. EN needs a pull-up of 10 kΩ to 3.3 V, also later in use.
3. Connect GPIO0 to GND, then pull EN to GND for a moment. The module now waits for the firmware.
4. Run the command above, with `--upload-port` if the adapter isn't found by itself.
5. Disconnect GPIO0 from GND and pull EN to GND for a moment again, or switch the power off and on.

## Use

1. In Retro Metro, open Controller settings and switch **Bluetooth** on. **Bluetooth status** says "The ESP32 doesn't answer" if the wiring or the firmware is wrong; correct it, then switch Bluetooth off and on.
2. Choose **Pair a Bluetooth controller** and hold Create and PS on the DualSense until its light flashes quickly.
3. From then on, pressing PS connects it.

One Bluetooth controller works at a time, next to USB gamepads and keyboards. Bluetooth keyboards are not supported, but a wireless keyboard with its own USB receiver works, also behind a hub.
