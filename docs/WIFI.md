# WiFi

Basic use of the WiFi module: see whether it is there, show its version, list the networks, join one.
The module and its commands: `spec/wifi.md`. An X100 has none unless added (`UPGRADES.md`, section 3).

## Pages

Settings, row "WiFi".

| page | shows | keys |
|---|---|---|
| `wifi` | module, versions, joined network | OK networks (try again after a failure), RIGHT joined network, BACK |
| `wifi_scan` | up to 20 networks, strongest first: name, `lock` unless open, dBm | UP DOWN, OK join, C look again, BACK |
| `wifi_join` | password entry | below |
| `wifi_info` | the joined network: address, channel, security, signal, join at start | OK join at start yes / no, C leave, BACK |

- Opening a page does its work: `wifi` looks for the module, `wifi_scan` looks for networks, `wifi_info`
  asks for the joined one.
- Hidden networks and channels above 14 are left out. One row a name.
- "Join at start" is stored by the module, set only after a join. OpenKey stores no WiFi password.

## Password entry

1 to 63 printable ASCII characters. Three character sets: `abc` and digits, `ABC` and digits, symbols
(`sp` is the space).

| key | does |
|---|---|
| UP DOWN LEFT RIGHT | move on the grid |
| OK | types the character |
| C | deletes the last one |
| OTHER | next set |
| EDIT | hides or shows the text |
| WRITE | joins |
| BACK | back to the list; the text stays until the network is joined, another one is chosen or the WiFi pages are left |

A `"` in a name or a password cannot be sent to the module and is refused.

## Commands

| command | does |
|---|---|
| `wifi` | module, versions, joined network |
| `wifi scan` | the networks, one a line: `<dBm> open\|lock <name>` |
| `wifi join <ssid> [password]` | join; `"..."` for spaces |
| `wifi info` | the joined network |
| `wifi leave` | radio off |
| `wifi auto on\|off` | join at start; `on` needs a joined network |
| `wifi raw [s] <AT command>` | one command, the answer until `OK` or `ERROR`, 5 s at most or `s` seconds (1 to 30); passwords in it are hidden |
| `wifi trace [names]` | the last 24 lines to and from the module, below |

A command that waits says `wait` in between. `raw` sends only `AT`, `ATE0`, `ATE1`, `AT+HELP`, `AT+GMR`,
`AT+WMODE`, `AT+WSCAN`, `AT+WSCANOPT`, `AT+WJAP`, `AT+WRSSI`, `AT+WAUTOCONN` and `AT+SYSMSG?`: no update,
download mode or factory reset.

## Trace

One line each: `<ms> <step> <mark> <text>`. Times count from the first line shown. Marks: `>` sent, `<` received,
`!` what failed, none for the start of an operation or a step that only waits. Passwords are never in it; network
names are `<n chars>` and MAC addresses (BSSIDs) `<mac>` unless `names` is given. After three rows of a scan the rest are counted in one line. A line
is cut at 40 characters. It is kept until the unit restarts.

## PA14, radio and time

- PA14 is the module's reset and the debug clock (`spec/board.md`, 1.2). It is taken for the first
  WiFi page or command, never at start, and given back when the WiFi pages are left, on any failure, when
  switching off, and 30 s after a command without a WiFi page. While it is held a probe cannot connect.
- The radio is switched off before PA14 is given back. A session starts with a reset of the module, which
  takes a few seconds.
- No module: no byte within 3 s of the reset.
- The module stores its mode (station, set before each scan and join), the fields a scan shows (set before
  each scan) and the join at start.
- Time limits: scan 15 s from `AT+WSCAN`; join 30 s for the module's answer, then 30 s for the address. A busy module is asked again for up to 10 s.
- The session lives in the work area (`app/src/core/work.h`). It does not start while a saved card, the list, a
  write, a format or an update has it, and ends if one of them takes it.
- The hardware test ends a session and uses the port itself (`TEST.md`).
