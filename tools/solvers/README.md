# Key solvers from the Proxmark3 project

Four PC programs that calculate Mifare Classic keys. OpenKey's PC scripts can start them; what for: `docs/KEYS.md`.

    python tools/solvers/build.py

builds them into `tools/openkey/solvers/`. Compiler: GCC or Clang with pthread, from `CC` or `PATH`; on Windows the MinGW 64-bit GCC
of MSYS2 or ProxSpace.

## Licence

**This folder is GPL-3.0-or-later**, text in `COPYING`; only `build.py`, OpenKey's own, is MIT. It is apart from the rest of OpenKey, which is
MIT: nothing here goes into the firmware or the PC scripts, which only start the built programs. Whoever passes on a built program
must offer this source with it, as the GPL says.

## Origin

[github.com/RfidResearchGroup/proxmark3](https://github.com/RfidResearchGroup/proxmark3) (Iceman fork), commit
`4f1fe428ce8e7b0cd95748534cfc7d3c35e41287`. The files are unchanged; only the folder `tools/mfc/` is left out of the paths.

| file | origin | authors, as the file names them |
|---|---|---|
| `card_only/nonce2key.c` | `tools/mfc/card_only/nonce2key.c` | no header |
| `card_only/staticnested_1nt.c` | `tools/mfc/card_only/staticnested_1nt.c` | no licence header; "Doegox, 2024", [eprint 2024/1275](https://eprint.iacr.org/2024/1275) |
| `card_only/staticnested_2nt.c` | `tools/mfc/card_only/staticnested_2nt.c` | no header |
| `card_only/nested_util.c`, `.h` | `tools/mfc/card_only/nested_util.c`, `.h` | no header |
| `card_reader/mfkey32v2.c` | `tools/mfc/card_reader/mfkey32v2.c` | no header |
| `common/crapto1/crapto1.c`, `crapto1.h`, `crypto1.c` | `common/crapto1/` | Copyright (C) 2008-2014 bla <blapost@gmail.com>; Proxmark3 contributors |
| `common/bucketsort.c`, `.h` | `common/` | Proxmark3 contributors |
| `common/parity.h` | `common/` | Proxmark3 contributors |
| `common/util_posix.c`, `.h` | `common/` | Proxmark3 contributors |
| `include/common.h` | `include/` | Proxmark3 contributors |
| `COPYING` | `LICENSE.txt` | the text of the GPL 3; the headers call it `LICENSE.txt` |
| `AUTHORS.md` | `AUTHORS.md` | |

The files with a header state GPL version 3 or any later version. **Six files carry no licence header**: `nonce2key.c`,
`staticnested_1nt.c`, `staticnested_2nt.c`, `nested_util.c`, `nested_util.h` and `mfkey32v2.c`. They are covered by the licence of
the project, which its `README.md` gives as "GPLv3 or later", each contribution under the copyright of its author. The project's
git history names for them:

| file | commit authors |
|---|---|
| `nonce2key.c` | roel, iceman1001, Philippe Teuwen |
| `staticnested_1nt.c` | Philippe Teuwen, iceman1001 |
| `staticnested_2nt.c` | iceman1001, Philippe Teuwen, Oleg Moiseenko, Grayson Martin |
| `nested_util.c`, `.h` | iceman1001, Philippe Teuwen, Oleg Moiseenko (`.c`), Grayson Martin |
| `mfkey32v2.c` | iceman1001, Philippe Teuwen |

`nested_util.c` and `.h` came into Proxmark3 as the solver of the [Chameleon Ultra](https://github.com/RfidResearchGroup/ChameleonUltra)
project, whose licence is the GPL 3.
