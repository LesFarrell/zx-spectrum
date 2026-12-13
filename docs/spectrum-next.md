# ZX Spectrum Next

The emulator includes a ZX Spectrum Next model that boots NextZXOS from an SD
card image. It is a separate machine from the Sinclair models: its 2 MB of
RAM, MMU, Next registers, and SD card do not affect the classic machines or
their snapshots.

## Setting up NextZXOS

The build includes the three firmware files in `roms/next`. The installer
ships the boot SD image in `nextzxos` beside `zx-spectrum.exe` as
`zxspecemu-next-boot.img` (the renamed official template); placing the
writable SD image from the official NextZXOS emulator package in `nextzxos`
instead, either
directly or in a `sn-emulator-*` sub-folder, also works:

```text
redist\
  zx-spectrum.exe
  roms\next\
    tbblue_loader.rom
    enNextZX.rom
    enNxtmmc.rom
  nextzxos\
    zxspecemu-next-boot.img
```

| File | Purpose |
| --- | --- |
| `enNextZX.rom` | NextZXOS ROM |
| `enNxtmmc.rom` | divMMC ROM |
| `tbblue_loader.rom` | 8 KB FPGA boot loader (GPL-3.0, see `tbblue_loader-NOTICE.md`) |
| `zxspecemu-next-boot.img` | SD boot image (the renamed `cspect-next-1gb-fixed.img` template); an official `cspect-next-*.img` dropped into `nextzxos` is also accepted |

Release numbers are not built into the emulator, so a newer package can be
dropped in without rebuilding. The boot image supplies the initial card; it
is opened read/write so NextZXOS can save files, and if it cannot be opened
for writing the card is used read-only.

Firmware in `nextzxos` or its `sn-emulator-*` subfolders takes precedence over
the bundled files. Rebuilding leaves your SD image and overrides untouched.

## Using the Next

- `Machine -> ZX Spectrum Next` or `Ctrl+6` boots NextZXOS. The title bar shows
  `ZX Spectrum Emulator (Next)`.
- Opening or dropping a `.nex` file switches to the Next and starts the
  program. NEX files can also be opened from inside a `.zip`.
- Opening a `.snx` snapshot starts it through NextZXOS, which keeps the file
  open on the SD card so the game can load more data. The same file must
  therefore be present on the SD image: files kept under a `nex-corpus\games`
  folder map to `/games/...` on the card. SNX files cannot be run from a ZIP.
- Programs can also be started from the NextZXOS Browser or command line, as
  on real hardware.
- `Ctrl+1` to `Ctrl+5` return to the Sinclair models. Opening a tape, disk,
  snapshot, or other Sinclair file while the Next is running also switches
  back to the last Sinclair model first.
- If the Next was running when the emulator closed, it boots the Next again
  on the next plain launch. Starting with a model flag, ROM path, or media file
  on the command line overrides this.
- Double-clicking a `.nex` or `.snx` file that is associated with
  `zx-spectrum.exe` starts it on the Next.

The keyboard is mapped as on the other models (`Shift` is CAPS SHIFT and
`Ctrl` is SYMBOL SHIFT). Keyboard joystick presets and XInput controllers
appear as a Kempston joystick on port `1F`. Pause, the 1x-8x speed settings,
mute, fullscreen, integer scaling, and scanlines all work on the Next.
### Use the Windows SD card folder

The `sdcard` folder beside the emulator is the SD card from Windows' point
of view — there is no `sdcard.img` to manage. Copy files and folders in and
out, keep the usual card structure, and restart the emulator afterwards:
new files and files with newer timestamps are imported when the card mounts,
and saves made by NextZXOS are exported back into the folder when the
emulator closes. Files are never deleted by the sync in either direction.

The guest itself runs on a working FAT image cached at
`%APPDATA%\zxspecemu-next-sdcard.img`. Deleting it is safe: it is rebuilt
from the boot image plus the folder, and a legacy `sdcard.img` beside the
folder is migrated to the cache on first use.

### Save states and rewind

Use Ctrl+S to save a native `.nstate` file. Open it with Ctrl+O, drag it onto
the emulator or pass its path at startup. Select one of ten slots under File.
F7 overwrites the selected slot and F8 restores it. Slots are shared by all
Next programs and stored beside the settings file. The slot menu shows each
save's local date, time and preview image.

Enable **File > Save Next State on Exit** to create a separate exit save when
closing the emulator on the Next. This option defaults to off. Use **File >
Restore Next Exit State** to resume. The next successful exit save replaces
the previous one. The ten manual slots remain independent.

Ctrl+Backspace rewinds up to two emulated seconds. Backspace sends DELETE.
The emulator samples every 25 frames and clears history on SD writes or reset.
Stop tape playback and recording and let any automatic loader finish before saving.

States use Windows profile protection and require a compatible emulator build.
Keep the original SD images mounted in the same slots. Restoring does not undo
SD writes. A warning appears if the emulator detects changes to an image.
Live connections and UART queues reset. Tape position and held keys are not saved.

### Inspectors

Open **Tools > Next Graphics Inspector** with Ctrl+Shift+G. Compare the live
frame with isolated ULA/LoRes, Layer 2, tilemap and sprite renders. Isolated
views use the current registers, so mid-frame Copper changes may only appear
in the live frame. Select a sprite to see its attributes and apply its palette
offset to the pattern sheets. The eight palette views show indices 0–255 in
row order. Point at a pixel to read its coordinates and RGB value in the
title bar. Click a pixel to pin its coordinates and click it again to release. Pattern views include the pattern number and palette index.
Palette views include the RGB333 value and priority flag. Export BMP writes the selected view at its native resolution.

Open **Tools > Next Hardware Inspector** with Ctrl+Shift+H. Check CPU and
MMU state, SD writes, NextRegs, DMA and Copper instructions, audio, CTC and
UART queues. An asterisk marks register values that changed between samples
within the last second. Sampling runs every 200 ms and can miss shorter events.
Freeze holds the inspector display while emulation continues.

Choose **NextReg differences** to compare current values with the values
when the hardware inspector opened. Use **Set register baseline** immediately
before an operation to start a new comparison. Each row shows the register,
its old and current values, and the bit mask of their differences. Registers
disappear from the list when they return to their baseline values.

### Pi accelerator and UARTs

Choose `Machine -> Next Pi Accelerator UART` to accept one raw TCP serial
connection on `127.0.0.1:8765`. Connect a local Pi service to that address.
This listener is independent of ESP host networking. It carries serial bytes
only. No Linux shell or NextPi applications run inside the emulator.

To connect guest software to that service, write `$30` to NextReg `$A0` for
Pi wiring or `$20` for HAT wiring. Select UART 1 with `$40` on port `$153B`.
Write `$18` to `$163B` for 8N1. Write bytes to `$133B`, or read its bit 0
before taking a byte from `$143B`. Select UART 0 with `$00` on `$153B` for
the ESP. Each UART keeps its own frame format and divisor.

The baud divisor is the system clock divided by the requested baud rate.
At 28 MHz, write `$81` then `$73` to `$143B` for divisor 243 (about 115200
baud). The default zero divisor selects 115200 baud automatically. Frame bit
7 holds the UART in reset until cleared. Bit 6 asserts a transmit break.
The Pi UART supports flow control on GPIO16/17. The ESP ignores flow control.

NextRegs `$90-$93` control Pi pin direction and `$98-$9B` read or write the
pins. GPIO0/1 are input-only. NextReg `$A0` can route the I2C bus to GPIO2/3
and SPI to GPIO7-11. The emulator core exposes external levels through
`next_machine_set_pi_inputs` and a byte callback for SPI devices on CE0/CE1.
These pin interfaces are separate from the TCP connection.

### Host networking

`Machine -> Next Host Networking` attaches an emulated ESP8266 to the Next
UART and routes its connections through the Windows network stack. It is off
by default. Once changed, the setting is remembered between launches.

The emulated Wi-Fi network is named `HOST NETWORK`; its credentials are not
used because Windows already owns the physical Wi-Fi, Ethernet, or VPN
connection. Next software communicates through the real UART ports `133B`,
`143B`, `153B`, and `163B`.

NextReg `$02` bit 7 holds the ESP in reset. Clear it with GPIO0 high for
normal firmware. NextRegs `$A8` and `$A9` control GPIO0, while GPIO2 is
read-only. Releasing reset with GPIO0 low enters the serial ROM monitor.
It handles SLIP SYNC and the ESP8266 chip identification register only.
Firmware upload, flash programming and execution are unsupported.

The ESP starts at 115200 baud, 8N1. The clocked UART uses a 3% baud tolerance
and checks the frame format. After an `AT+UART_CUR` or `AT+UART_DEF` change,
adjust the Next UART to match. Saved defaults survive emulated resets in the
current session. `AT+RESTORE` resets them to factory values.

The station is associated with `HOST NETWORK` by default, so `AT+CIFSR` and
connections work without an explicit `AT+CWJAP`. `AT+CWJAP` and `AT+CWQAP`
still model connecting and disconnecting. Supported ESP-AT behavior includes:

- System commands: `AT`, `ATE0`/`ATE1`, `AT+RST`, `AT+RESTORE`, `AT+GMR`,
  `AT+UART`, `AT+PING`, `AT+GSLP`, `AT+SLEEP`, `AT+RFPOWER`, `AT+CWHOSTNAME`,
  `AT+SYSMSG`, `AT+SYSSTORE`, `AT+CWAUTOCONN`, `AT+CIPV6`, and the related
  `_CUR`/`_DEF` forms.
- Station and access point setup: `AT+CWMODE`, `AT+CWJAP`, `AT+CWQAP`,
  `AT+CWLAP`, `AT+CWLAPOPT`, `AT+CWSAP`, `AT+CWDHCP`, `AT+CWJEAP`,
  `AT+CWSTARTDISCOVER`/`AT+CWSTOPDISCOVER`, `AT+CIFSR`, `AT+CIPSTA`,
  `AT+CIPAP`, `AT+CIPSTAMAC`, `AT+CIPAPMAC`, `AT+CIPDNS`, `AT+CWCOUNTRY`,
  `AT+MDNS`, and `AT+WPS`.
- Time services: `AT+CIPSNTPCFG` and `AT+CIPSNTPTIME`.
- Client connections: DNS-backed `AT+CIPSTART`/`AT+CIPSTARTEX` TCP or UDP
  (single and multiplex), `AT+CIPSEND`/`AT+CIPSENDEX`/`AT+CIPSENDBUF`,
  `AT+CIPCLOSE`, `AT+CIPSTATUS`, `AT+CIPSTATE`, and `AT+CIPDOMAIN`.
- Receive paths: `+IPD` delivery, `AT+CIPDINFO` remote address details,
  passive receive through `AT+CIPRECVCFG`/`AT+CIPRECVMODE`,
  `AT+CIPRECVDATA`, and `AT+CIPRECVLEN`.
- Server mode: `AT+CIPSERVER` with `AT+CIPSERVERMAXCONN` and `AT+CIPSTO` for
  accepted TCP clients, including `CONNECT`/`CLOSED` notices and `+IPD` data.
- Transparent mode: `AT+CIPMODE=1` with `AT+CIPSEND` streaming and `+++` to
  leave transparent transmission.
- Link tuning: `AT+CIPCLOSEMODE`, `AT+CIPCHECKSEQ`, `AT+CIPRECONNINTV`,
  `AT+CIPTCPOPT`, and `AT+CIPIOSET`.

ESPAT is driver `N` (78), so its command channel is `OPEN #7,"D>N"`;
`D>E` is not an ESPAT channel. The Plus pack auto-installs the driver. To do it
manually, run `.install /nextzxos/espat.drv`, load `/nextzxos/espat.sys` into a
bank, and initialise it with the `DRIVER 78,...` calls used by `ESPINS.BAS`.
Only one command channel and one outbound channel are available at a time.

The usual BASIC/ESPAT setup sequence therefore works unchanged: `ATE0`,
`AT+CWMODE=1`, `AT+CWLAP`, `AT+CWJAP=...`, `AT+CIFSR`, `AT+CIPMUX`,
`AT+CIPSTART`, `AT+CIPSEND`, and `AT+CIPCLOSE`, followed by
`AT+CIPSERVER`/`AT+CIPRECVDATA` when acting as a server. Read forms (`?`) and
test forms (`=?`) are implemented for most supported commands.

A Next program therefore gets the same outbound and local-network access as
the emulator process, and can also accept inbound connections on the host.

These commands are classic-only and are greyed out on the Next: Save Screen,
Save Program/RAM To Tape, Save/Eject Disk,
the external Multiface menu entries, and Poke. The Next has its own
Multiface, which NextZXOS uses itself.

## What is emulated

- **CPU**: Z80N with all Next extended instructions, at 3.5, 7, 14, or 28 MHz
  (NextReg `07`)
- **Memory**: 2 MB RAM in 8 KB pages through the eight-slot MMU, legacy
  `7FFD`/`1FFD`/`DFFD` paging, ROM selection, and Layer 2 memory mapping
- **Video**: ULA screen with the Next palettes and ULANext, Timex hi-colour
  and hi-res modes, LoRes, Layer 2 at 256x192, 320x256, and 640x256, the
  tilemap in 40- and 80-column modes, 128 hardware sprites, per-layer clip
  windows and scrolling, layer priority, and the Copper
- **Sound**: three AY chips (TurboSound) with per-chip stereo panning, the
  four 8-bit DACs, and the beeper, mixed in stereo
- **DMA**: the zxnDMA, including burst and continuous modes and the
  prescaler
- **Storage**: divMMC with automatic mapping and SD card access to the
  NextZXOS image
- **Networking**: both UART FIFO interfaces and an optional ESP-AT device
  backed by asynchronous Windows TCP/UDP sockets
- **Other**: Multiface NMI (NextZXOS uses it to finish launching snapshots),
  stackless NMI, the real-time clock, and line interrupts

## Debugging Next programs

The debugger (`Ctrl+Shift+D`) works on the Next. It disassembles Z80N
instructions, shows the MMU slots, CPU speed, and layer state, and can break on
Next register values with `NR(n)` in a condition. See [debugger.md](debugger.md).

The built-in assembler accepts the Z80N instructions too; see
[assembler.md](assembler.md).

## Known limitations

- SNX snapshots only run when the matching file exists on the SD image (see
  above).
- Native `.nstate` saves are separate from `.snx` files.
- The FPGA bitstream itself is not emulated; the boot loader ROM stands in for
  it.
- TLS/SSL ESP-AT connections are not implemented; use plain TCP or UDP.
  `AT+CIPSSLSIZE` and related SSL configuration commands are accepted but do
  not enable encryption, and `SSL` connection types fail with `ERROR`.
- The ESP emulation presents a fixed `HOST NETWORK` access point and a fixed
  default station address (`127.0.0.1`). `AT+CIPSTA`, `AT+CIPAP`, `AT+CWDHCP`,
  and the MAC commands update the reported configuration, but traffic still
  uses the host's network stack and routing. The host's real SSID, DHCP lease,
  and Wi-Fi link state are not exposed.
- `AT+PING` uses Windows ICMP and may be blocked by firewalls even when TCP
  and UDP connections work.
