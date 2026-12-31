# Included third-party code

| folder | what | licence |
|---|---|---|
| `lvgl/` | LVGL 9.6.1 | MIT; parts under `src/libs` have their own licence files |
| `tinyusb/` | TinyUSB 0.21.0 | MIT |
| `fatfs/` | FatFs R0.16 with the author's patches 1 and 2 (security fixes); `ffconf_template.h` is its `ffconf.h`, ours is in `app/src/drive/` | BSD-1-Clause style, `LICENSE.txt` |
| `cmsis/core/` | ARM CMSIS 5.9.0 core headers | Apache-2.0 |
| `cmsis/device/` | ST cmsis-device-f4 2.6.12 headers | Apache-2.0 |

Outside this folder: `tools/emulator/` is GPL-3.0-or-later, its `svd/` under ST's own licence. It is a separate test tool; none of
its code goes into the firmware. `tools/solvers/` holds key solvers of the Proxmark3 project, GPL-3.0-or-later; the PC scripts start
them as programs, none of their code goes into the firmware or the scripts. Everything else in this repo is under the MIT `LICENSE`.
