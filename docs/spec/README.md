# Clean room

Every new part of OpenKey that needs knowledge from the reference firmware is
written in two separate steps, so that the code can be released under MIT.

The reference firmware is a private firmware for the X6, reconstructed from the maker's program. It is not published, and none
of its code is in OpenKey.

1. **Describe.** One agent that knows the reference firmware (the reference session) writes a specification into this
   folder.
2. **Check.** The specification is reviewed before anyone uses it.
3. **Write.** Another agent, which has never seen the reference firmware, writes the code from the specification,
   datasheets and public standards. It works in a separate folder without the reference firmware and
   `tools/emulator/`.
4. **Test.** Behaviour is compared on a real unit.

## A specification contains

Only facts needed to work with the hardware or with other people's cards and readers: pins,
registers and their values, commands, timing, data formats, expected replies, test values. Each
fact says how sure it is: datasheet, measured on a unit, or only seen in the reference firmware.

## A specification does not contain

- Code or pseudo-code from the reference firmware, or its function, variable and file names.
- How the reference firmware is built inside: its order of functions, structures, state machines, texts.
- Texts, pictures or other content of the vendor.

Keys, passwords and constants that a card or blank needs may be given, also when they were found only
in the vendor's program. The specification says so for each of them.

Facts may also come from other public projects, GPL ones included (Proxmark3, Flipper Zero), read by the
agent that writes the specification. Only facts are taken, never code; the writer of the code does not
read those projects.

## Records

| part | specification | written by | checked |
|---|---|---|---|
| board: pins, power, panel, SPI flash, keypad, clocks | `board.md` | reference session | yes |
| NSC cards and NSCK blanks | `nsck.md` | reference session | yes, test values recalculated |
| QL88 and HUID blanks for Mifare Classic | `ql88_huid.md` | reference session | yes, test values recalculated |
| other Mifare Classic blanks with a changeable UID | `mifare_blanks.md` | from a description by the reference session; P facts from public sources | read through; no test values |
| Mifare Classic source cards with a key per sector from the UID | `mfc_sector_keys.md` | reference session | yes, test values recalculated |
| 13.56 MHz readers, ISO 14443-A, keys | `reader_hf.md` | reference session | read through; no test values |
| 125 kHz: EM4100, T5577 | `lf_125k.md` | reference session | yes, test values recalculated |
| 125 kHz blanks ID8265, ID8210 | `id8265_id8210.md` | reference session | yes, test values recalculated |
| 125 kHz blank K8678 | `k8678.md` | reference session | reading, login, CRC and writing the EM4100 number confirmed on a unit with one real tag; UID and SELECT also at 175 to 500 kHz with tags made for those |
| what the CopyKEY and the reference firmware can do | `abilities.md` | reference session | read through |
| HID, SID, GID, FDX-B | `lf_formats.md` | reference session | HID and FDX-B confirmed with a Proxmark3; SID and GID by its author only |
| AWID, ioProx, Viking, Pyramid, Paradox, Jablotron, Noralsy | `lf_more.md` | from public sources | test values recalculated, most also against published sample captures; not reviewed |
| imitating 125 kHz tags | `lf_imitate.md` | reference session | confirmed with a Proxmark3 |
| 125 kHz blank EM4305 | `em4305.md` | reference session | test values by its author only |
| Ultralight and NTAG | `ntag.md` | reference session; P facts from public sources | test values by its author only |
| card mode at 13.56 MHz | `card_mode.md` | reference session | read through; CRC and key test values by its author only |
| FeliCa: reading, Lite-S, card mode | `felica.md` | from Sony's public manuals and the FM17550 manual | not reviewed; reading a Standard card and a Lite-S and writing a Lite-S confirmed on a unit, card mode with a Proxmark and a phone as readers; how a Standard card takes a write is not measured |
| finding Mifare Classic keys | `attacks.md` | reference session; P facts from public sources | read through; random number test values recalculated |
| WiFi module, AT commands | `wifi.md` | from the maker's public manual and the reference session | not reviewed; what is marked U was seen on a unit |
| a Mifare card onto a phone or wristband | `phone_wristband.md` | reference session | read through; no test values |
