# devices/

Board wiring. The demo boards the emulator's own tests use are in
`tests/boards/` (`bluepill`, STM32F103C8, and `f4discovery`, STM32F407VG).

```
devices/openkey/
  board.yaml        the OpenKey board
```

No firmware or SPI flash image is included.

## A board file for a firmware

Inherit the board with `extends:`, a path relative to your file, and add the
image:

```yaml
extends: path/to/devices/openkey/board.yaml
regions:
  - name: FLASH
    load: firmware.bin
```

* Mappings merge recursively; **anything else, including lists, is replaced
  outright**. Restate the whole list to change one entry.
* `extends` may be a list; later entries win, and the extending file wins over all.
* Relative paths are searched in the including file's directory first, then in the
  directory of each file it extends.

Check the result before running it:

```bash
uv run stm32emu info board.yaml --peripherals
```
