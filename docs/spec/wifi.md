# WiFi module: Ai-WB2-12S, Combo AT commands

The X6 carries an Ai-Thinker Ai-WB2-12S (Bouffalo BL602) that speaks Ai-Thinker's "Combo AT" command set. An X100
has none unless added (`board.md`, section 10; `UPGRADES.md`, section 3). Wiring and the presence test: `board.md`.

How sure a fact is:

| mark | meaning |
|---|---|
| **D** | "Combo module general instructions", Ai-Thinker, version V4.18P_3.6.0 (public, from docs.ai-thinker.com, the Ai-WB2 page). The PDF's text loses most spaces when extracted: where a value may hold a space, the text says so |
| **U** | seen on the unit (from the reference session's notes) |
| **V** | only seen in the reference firmware |
| **S** | conclusion |
| **?** | uncertain; the text says why |

## 1. Link

- USART1: PB6 to the module, PB7 from it, 115200 8N1 (`board.md`, W). Reset: PA14 low, active low; PA14 is also SWCLK (`board.md`, 1.2).
- The module on the unit: `at version:release/V4.18_P2.19.1`, `firmware version:V4.18_P1.4.4-e15d67b` (U). The
  manual's version is of the same V4.18 family, another build (S). The manual covers other modules too (BW15/BW16):
  where it names those, it does not apply here.
- Never `AT+OTA` (module update over the network) and never the download mode command: a failed update can only be
  repaired through the module's own pins (`UPGRADES.md`).

## 2. Frames (D)

- A command is `CMD[opt][param,...]` and ends with `\r\n`; the module acts on `\n` and ignores the `\r`. Names are
  case insensitive. `?` queries, `=` sets.
- A parameter that holds a comma must be in double quotes. `\n` cannot appear in a parameter. An empty first or last
  parameter must be written as `""`. How a double quote inside an SSID or password is escaped is not stated (?): refuse
  such values rather than guess.
- Answers:
  - success: `\r\nOK\r\n`;
  - error: `\r\n+<CMD>:<code>\r\nERROR\r\n`;
  - query: result lines, then `OK`;
  - unknown command: `Unknown cmd:<the input>`.
- Echo: `ATE0` off, `ATE1` on. Echo is on by default on some series: send `ATE0` first and allow for the echoed line.

## 3. Commands for basic WiFi (D)

| command | answer | use |
|---|---|---|
| `AT` | `OK` | the module is there and its AT layer runs |
| `ATE0` | `OK` | echo off |
| `AT+GMR` | `at version:…`, `sdk version:…`, `firmware version:…`, `OK` (the label spacing is not certain, ?) | show the versions |
| `AT+WMODE?` / `AT+WMODE=<m>,<save>` | `+WMODE:<m>`; m 0 off, 1 station, 2 AP, 3 both; save 0 RAM only, 1 flash | station mode: `AT+WMODE=1,0` |
| `AT+WSCAN` | see section 4 | list networks |
| `AT+WJAP=<ssid>,<pwd>[,<bssid>]` | `OK`, or `+WJAP:<code>` and `ERROR`; events follow (section 5) | join; bssid lower case with colons, for SSIDs that occur twice |
| `AT+STAINFO?` (missing on the unit, section 7) | `+STAINFO:<status>`, `SSID:<ssid>`, `Password:<pwd>`, then `<bssid>,<security>,<MAC>,<ch>,<IP>,<gateway>`, `OK` | state; the manual prefers it to `AT+WJAP?`, which breaks on commas |
| `AT+WRSSI` | `+WRSSI:<rssi>` (the manual's example prints `+WSCANOPT:-50`, a misprint, ?) | signal of the joined network |
| `AT+WDISCONNECT` (missing on the unit, section 7) | `OK` | leave: WiFi off and on again |
| `AT+WAUTOCONN?` / `AT+WAUTOCONN=<0\|1>[,<ssid>,<pwd>[,<bssid>]]` | `+WAUTOCONN:<0\|1>` | join at power-on; `=1` alone keeps the last network that was joined. The module stores this itself and does not check it, so set it only after a join worked |
| `AT+RESTORE` | `OK`, then a restart | factory settings, also forgets the networks; not for basic use |

`status` of `AT+STAINFO?` and `AT+WJAP?`: 0 not joined (or station off), 1 joining, 2 joined without an IP, 3 joined
with an IP, 4 failed after all retries.

Security names: `Open`, `WEP`, `WPA-TKIP`, `WPA AES`, `WPA Mixed`, `WPA2 AES`, `WPA2 TKIP`, `WPA2 Mixed`, `WPA/WPA2 TKIP`,
`WPA/WPA2 AES`, `WPA/WPA2 Mixed`, `WPA2 Enterprise`, `WPA/WPA2 Enterprise`, `WPA3-SAE AES` (the manual prints
`WPA3-ASEAES`), `Unknown Type`. Spaces as here are S: the extracted text has none. Match them without spaces.

## 4. Scan (D)

`AT+WSCAN` answers a header line, one line a network, then `OK`:

```
+WSCAN:index,SSID,CH,SECURITY,RSSI,BSSID
1,<ssid>,<ch>,<security>,<rssi>,<bssid>
2,...
OK
```

- RSSI in dBm, negative. BSSID lower case with colons. Channels above 14 belong to other modules (5 GHz); the BL602
  is 2.4 GHz only (S).
- The manual's first example is sorted by RSSI, strongest first; whether that is always so is not stated (?).
- The same SSID can appear more than once (several access points); a hidden network shows an empty SSID (S, not in
  the manual).
- An SSID can hold commas, so parse a line from both ends: index from the front; bssid, rssi, security, channel from
  the back; the SSID is what is left (S).
- `AT+WSCAN=<ssid>,<mac>,<channel>,<rssi>` filters (empty fields are skipped); `AT+WSCANOPT=<bits>` chooses the
  fields shown (bit 0 ssid, 1 channel, 2 security, 3 rssi, 4 MAC; default `0xFF`). Leave it at the default.
- The event `+EVENT:WIFI_SCAN_DONE` exists (section 5). On the unit a scan that ran out of time answered `+WSCAN:71` (U).

## 5. Events and error codes (D)

Unrequested lines may arrive at any time; skip any that are not wanted:
- `+EVENT:WIFI_CONNECT`
- `+EVENT:WIFI_GOT_IP`
- `+EVENT:WIFI_DISCONNECT`
- `+EVENT:WIFI_SCAN_DONE`
- socket, MQTT and BLE events

Which events print can be chosen with `AT+SYSMSG`. Leave it at the default.

Error codes for WiFi:

| code | meaning |
|---|---|
| 3 | wrong number of parameters |
| 4 | bad parameter |
| 5 | too long |
| 45 | user name or password wrong (from the manual; never seen on the unit, ?) |
| 64 | WiFi not started |
| 65 | wrong mode |
| 66 | join failed |
| 67 | joined, but no IP (DHCP) |
| 68 | security not found |
| 69 | that network was not found in the scan |
| 70 | scan did not start |
| 71 | scan time-out |
| 74 | station or AP not running |
| 95 | unknown WiFi error |

## 6. Limits

- A network with WPA3 only was refused in a test (`UPGRADES.md`).
- How long a scan and a join take is not in the manual (?). Allow 10 s for a scan and 20 s for a join, then report a
  time-out.
- What the module prints after a reset is not in the manual's text (?); `board.md` listens 3 s after reset before `AT`.

## 7. On the unit: where the module differs from the manual

From the reference session (V: the reference firmware's code; U: seen on the unit). Where this section and sections 3 to 6 differ, this section holds.

- **Missing on this build:** `AT+STAINFO`, `AT+WDISCONNECT` and `AT+WDOMAIN` each answer `Unknown cmd:…` (U). Check
  any command against the module's own `AT+HELP` (U), not the manual. `AT+HELP` answers in bursts: wait 1–2 s for it.
- **State:** `AT+WJAP?` → `+WJAP:<status>,<ssid>,<password>,<bssid>,<security>,…` echoes the configured network
  whether joined or not. Only status 3 means joined with an IP; BSSID `00:00:00:00:00:00` when not joined (U).
  Field 3 is the password in clear: never show or log that answer whole.
- **Leaving:** `AT+WMODE=0,0` switches the radio off (V); no `AT+WDISCONNECT`.
- **Mode:** `AT+WMODE=1,1` (saved) before each scan and join. With `,0` the scan results did not survive for the join
  (U).
- **Scan fields:** `AT+WSCANOPT` is stored in the module (U). The reference firmware sets it to `1` (SSID only). After that a broad
  `AT+WSCAN` ran out of time (`+WSCAN:71`) while `AT+WSCAN=<ssid>` worked (U). Set the mask you need before every
  scan. `AT+WSCANOPT=0xFF` followed by a broad scan was never tried (?).
- **Scan output:** the rows come over several seconds after the header (U): read lines until `OK` or `ERROR`, not
  until a pause. Security strings seen (U): `WPA2 TKIP`, `WPA2 PSK/WPA3 SAE`, `WPA3-ASE AES`. Busy answer while
  the module still works: `[Busy]Cmd running` (U).
- **Join needs a scan just before:**
  - a join with no scan before it always answered `+WJAP:69` (U);
  - it worked after `AT+WSCAN=<ssid>` right before it (U);
  - waiting fixed times after a scan gave `[Busy]Cmd running`, and waiting until that ended still gave 69 (U).
  - The likely working order: targeted scan, read its rows to `OK`, then `AT+WJAP` (S).
- **Join answers:** `OK` comes first, then `+EVENT:WIFI_CONNECT` (and `+EVENT:WIFI_GOT_IP`) asynchronously. The reference firmware waits
  up to 30 s for it (V). WPA2-PSK and mixed WPA2/WPA3 networks joined (U). A WPA3-only network never joined (U). An
  open network was never tried (?).
- **the reference firmware's join quoting:** `AT+WJAP="<ssid>","<pass>"` with both values in double quotes (V). This worked for WPA2 (U).
- **After a join:** the reference firmware sends `AT+WAUTOCONN=1` 1 s later (V).
- **Start:**
  - Reset: PA14 low 10 ms, high; the module prints a banner starting `arch:BL602 … Ai-Thinker` within 3 s (U).
  - Any bytes within 3 s is the reference firmware's only presence test (V).
  - Wait about 2 s after the banner before `ATE0` (V).
  - `+++` (no terminator, 300 ms) leaves transparent mode, in case the module was left in it (V).
- **Without a module:** the reference firmware shows only a generic network error (V); there is no "no module" text.
- **Matching answers:** clear the receive buffer for each command. Stale `OK` or `WIFI_CONNECT` lines from an earlier
  command gave false successes in the vendor's program (U).
- **Version on the unit:** `at version:release/V4.18_P2.19.1`, SDK `release_bl_iot_sdk_1.6.36`, `firmware
  version:V4.18_P1.4.4-e15d67b` (U).
- **No recovery:** a failed module update cannot be repaired without opening the case. The BL602 enters download mode
  only with its GPIO8 high at power-on, which nothing on the board drives (U, S).
