# OpenKey

Board for OpenKey (it runs on the CopyKEY X6 and X100). GPL-3.0-or-later, like the emulator.

**Modelled:** STM32F401RE, 8 MB SPI flash, ST7789 panel (ID, window writes, read back), the 13-key
matrix, red button, buzzer, battery and VREFINT readings, two MFRC522 readers (the board has FM17580 or FM17550),
125 kHz data pin (no tag), WiFi UART capture, Standby as power-off.

**Not modelled:** backlight, panel reset and supply (pin levels only), LED (level only), 125 kHz
carrier, tuning and edge capture, WiFi module, watchdog reset and wake-up, the crystal. USB is the
emulator's device-mode model; nothing is attached to it unless a script does (`UsbHost`).

## Run a bootloader

Put a run file next to the images, say `run.yaml`, with the path to `board.yaml` adjusted:

```yaml
extends: devices/openkey/board.yaml
regions:
  - {name: FLASH, size: 32K, load: bootloader.bin}
  - {name: APP, start: 0x08008000, size: 480K, fill: 0xFF}   # add load: app.bin for an app
```

    uv run stm32emu run run.yaml -n 40000000 --png    # screenshot: screen.png beside run.yaml
    uv run stm32emu run run.yaml --gui                # window with clickable keys

The app's fonts are in the asset pack in the SPI flash; without it the app shows stand-in fonts.
From the repository root, put the pack from the last build into an SPI image and give that to the flash:

    python tools/openkey/assets.py flash spi.bin      # made if missing, else changed in place

```yaml
devices:
  spi_flash:
    - {name: flash, peripheral: SPI1, cs_pin: PB1, jedec_id: 0xEF4017, size: 8M, file: spi.bin}
```

## Keys and screenshots from Python

Keys: `UP DOWN LEFT RIGHT OK BACK DETECT C READ SIMULATE WRITE OTHER EDIT`, and `POWER`.
The panel takes clicks only; it has no PC keyboard binding for them.

```python
from stm32emu.harness import Target

t = Target.from_config("run.yaml")
t.press("OTHER")                               # held from start
t.run(max_instructions=40_000_000)
t.release()
t.tap("OK")                                    # press, run, release, run
t.framebuffer("LCD").save_png("shot.png")
```
