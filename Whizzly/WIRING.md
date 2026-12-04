# Whizzly wiring (Boron + Adafruit 1.8" TFT Shield v2, not stacked)

The shield is joined to the Boron with jumpers through the perfboard. These pin choices
match `src/Whizzly.cpp`. If you change a pin, change it in both places.

## Shield to Boron

| Shield pin (silkscreen) | What it does | Boron pin | Needed? |
|---|---|---|---|
| **5V** | Shield power in (goes to its 3.3 V regulator) | **3V3** | yes |
| **GND** | Ground | **GND** | yes |
| **SDA** | I2C data to the seesaw chip (joystick, A/B/C, backlight, TFT reset) | **SDA (D0)** | yes |
| **SCL** | I2C clock to the seesaw | **SCL (D1)** | yes |
| **SCK** (ICSP pin 3, or D13 if bridged) | SPI clock | **SCK (D13)** | yes |
| **MOSI** (ICSP pin 4, or D11 if bridged) | SPI data out to the TFT and SD | **MOSI (D12)** | yes |
| **D10** | TFT chip select | **D5** | yes |
| **D8** | TFT data/command | **D6** | yes |
| **MISO** (ICSP pin 1, or D12 if bridged) | SPI data in from the SD card | **MISO (D11)** | only for microSD |
| **D4** | microSD chip select | **D4** | only for microSD (firmware holds it HIGH) |
| **RESET** (ICSP pin 5) | Shield reset button | **RST** | optional (lets the shield's button reset the Boron) |

That's **6 signal wires + 3V3 + GND** for the screen, buttons and joystick, plus 2 more
signal wires (MISO, D4) if you use the microSD card later.

**Check the SPI pins first.** Arduino R3-style shields often take SCK, MOSI and MISO from
the 2x3 **ICSP** header, not from the D11, D12 and D13 holes. With a multimeter on
continuity, check ICSP-3 against D13 and ICSP-4 against D11. If they don't beep, wire to the
ICSP pins. ICSP layout (pin 1 has the dot): 1 MISO, 2 VCC, 3 SCK, 4 MOSI, 5 RESET, 6 GND.

**Power:** Adafruit says the v2 shield works with 3 V or 5 V power and logic. Running it
from the Boron's 3V3 keeps all the logic at 3.3 V, which is what the Boron's pins expect.
The backlight is about 100 mA at full brightness. The firmware turns it off after 20 s
of no button presses.

**I2C pull-ups:** the Boron has none on SDA or SCL. If the serial log says
`seesaw not found at 0x2E` and the wiring is right, add 4.7 kΩ resistors from SDA to 3V3
and from SCL to 3V3.

## Vibration motor (D8)

```
Boron D8 ──[1 kΩ]──► B   NPN (2N2222 / PN2222)
                     E ──────────────── GND
                     C ───┬──────────── motor (−)
                          │
                       ▲ 1N4148 / 1N4001  (anode at C, stripe/cathode at +)
                          │
Boron 3V3 ────────────────┴──────────── motor (+)
(optional 10 kΩ from B to GND keeps it off while the Boron boots)
```

* The diode (flyback diode) goes across the motor, with the **stripe toward 3V3**. It
  absorbs the voltage spike when the motor switches off, so the transistor doesn't die.
* Never drive the motor straight from a pin. A coin motor draws 60 to 90 mA, and a Boron
  pin can safely give only a few mA.
* A logic-level N-MOSFET works too, for example AO3400 or 2N7000: D8 → 100 Ω → gate,
  100 kΩ from gate to GND, source to GND, drain to motor (−). Use the same diode.
* For a stronger buzz, power the motor from **Li+** (the battery) instead of 3V3.

## Piezo buzzer (A2)

```
Boron A2 ──[100 Ω]── piezo (+)
GND ──────────────── piezo (−)
```

* Use a **passive** piezo, so `tone()` can set the pitch (2700 Hz in the code). An
  "active" buzzer beeps on its own when it gets DC. That still works, but every beep
  will be the same pitch.

## Why these Boron pins

* D5 and D6 for the TFT, D8 for the motor, A2 for the buzzer. This leaves out D7 (the
  blue on-board LED) and D2/D3 (SPI1 and Serial1 flow control).
* A2 is on a different PWM timer group than D8, so `tone()` on the buzzer can't
  interfere with anything on D8.

## Summary of every Boron pin used

| Boron | Connects to |
|---|---|
| 3V3 | shield 5V, motor (+) |
| GND | shield GND, NPN emitter, piezo (−) |
| D0 / SDA | shield SDA |
| D1 / SCL | shield SCL |
| D13 / SCK | shield SCK |
| D12 / MOSI | shield MOSI |
| D11 / MISO | shield MISO (SD only) |
| D4 | shield D4 (SD CS, optional) |
| D5 | shield D10 (TFT CS) |
| D6 | shield D8 (TFT D/C) |
| D8 | 1 kΩ → NPN base (motor) |
| A2 | 100 Ω → piezo (+) |
| RST | shield RESET (optional) |
