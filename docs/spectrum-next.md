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

The default card uses the boot image as a template. NextZXOS writes to a
separate working image. See [how files are copied](#use-the-windows-sd-card-folder)
and [how to mount either slot](#mount-sd-card-images).

Firmware in `nextzxos` or its `sn-emulator-*` subfolders takes precedence over
the bundled files. Rebuilding leaves your SD image and overrides untouched.

## Using the Next

- `Machine -> ZX Spectrum Next` or `Ctrl+6` boots NextZXOS. The title bar shows
  `ZX Spectrum Emulator (Next)`.
- Opening or dropping a `.nex` file switches to the Next and starts the
  program. NEX files can also be opened from inside a `.zip`.
- SNX snapshots can load directly from Windows or a ZIP archive. Some
  bundled titles use a matching path on the SD card to launch through
  NextZXOS. Keep companion files with the game on the card.
- Programs can also be started from the NextZXOS Browser or command line, as
  on real hardware.
- `Ctrl+1` through `Ctrl+5` select Sinclair models. `Ctrl+7` selects Pentagon
  128K. See the [machine guide](help/machines.html) for the individual keys.
- Use **Tape > Open Tape** to insert a TAP, TZX or PZX while keeping the Next
  running. Press `F3` to play and `F4` to stop. Dragging a TZX or PZX onto
  the window switches to 128K before loading.
- If the Next was running when the emulator closed, it boots the Next again
  on the next plain launch. Starting with a model flag, ROM path, or media file
  on the command line overrides this.
- Double-clicking a `.nex` or `.snx` file that is associated with
  `zx-spectrum.exe` starts it on the Next.

The keyboard is mapped as on the other models (`Shift` is CAPS SHIFT and
`Ctrl` is SYMBOL SHIFT). Pause, the 1x-8x speed settings, mute, fullscreen,
integer scaling and scanlines all work on the Next.

### Controllers, mouse and NMI buttons

The Next accepts two XInput controllers. The keyboard joystick preset shares
the first connector. NextReg `$05` selects keyboard, Kempston or Mega Drive
input for each connector. The two joystick ports are `$1F` and `$37`.
If both players control the same character, check that the connectors use
different ports. See the [controller mappings](help/hardware.html#next-input).

Choose **Input > Kempston Mouse** for movement, three buttons and the wheel.
The upper four bits of port `$FADF` hold the cumulative wheel count.

Under **Machine**, **Next NMI (M1 Button)** and **Next Drive (divMMC NMI)**
simulate the two hardware buttons. NextReg `$06` bits 3 and 4 enable M1 and
Drive respectively. Drive also requires the divMMC port to be enabled.

### Use the Windows SD card folder

For everyday use, put files in `sdcard` beside `zx-spectrum.exe`. The Next
reads a FAT disk image, so changes in Windows are not visible immediately.

1. Close the emulator. Copy the entire game folder, including its data files,
   into `sdcard`. For example, put `demo.nex` in `sdcard\games\demo\`.
2. Start the emulator and press `Ctrl+6` to boot the Next. Open
   `/games/demo/demo.nex` in the NextZXOS Browser. Launching this way gives
   the game access to its companion files and NextZXOS services.
3. Save inside the program, finish any disk activity and exit the emulator
   normally. Check the corresponding folder in Windows for your save.

#### Where the files live

| Location | Purpose |
| --- | --- |
| `nextzxos\zxspecemu-next-boot.img` | Boot template used to create the default card. Replacing the template does not refresh an existing working image. |
| `sdcard\` beside the executable | Windows folder for exchanging files with the default card. In a repository build this is `redist\sdcard\`. |
| `%APPDATA%\zxspecemu-next-sdcard.img` | Working image for slot 1. NextZXOS reads and writes sectors here. The emulator uses the executable directory if the Windows application data path is unavailable. |

On first use, the emulator copies the boot template and imports the folder.
If the working image is missing and an older `sdcard.img` exists beside the
executable, the emulator migrates that image first. Installations using the
same Windows profile normally share the working image.

#### When files are copied

- **At mount**, the emulator first exports eligible files from an existing
  card, then imports missing or newer Windows files. Restart the emulator
  after editing the folder. Resetting the CPU does not remount the card.
- **At normal exit**, or before switching slot 1 to a custom image, the
  emulator closes the default card and tries to export its changes.
- **If both copies exist**, the newer modification time wins. Equal FAT
  timestamps leave both copies unchanged, even if the contents differ.
  Avoid editing the same file in Windows and NextZXOS at the same time.
- **If only the card has a file**, export skips files dated before the
  working image was created. This keeps old system files out of the Windows
  folder. A save with an old date can also be skipped.
- **Deletions do not sync.** A file removed on one side can reappear from
  the other. Renaming a file can leave both names present.

Keep a backup of the folder and working image with the emulator closed.
The folder alone may omit files. Rebuilding the image can lose card-only
changes and invalidate saved states. Importing changed files uses a temporary
copy, so leave room for another full image on the working image drive.

### Mount SD card images

Switch to the Next with `Ctrl+6` and use the **Disk** menu. Choose an existing
raw image with a nonzero size divisible by 512 bytes. Copying an `.img`
into `sdcard` stores it as an ordinary file. It does not mount the image.

| Disk command | Effect |
| --- | --- |
| **Open Next SD Card Image** | Replaces slot 1 for this session and resets the Next. Choose a bootable image to start NextZXOS. Restart the emulator to return to the default folder-backed card. |
| **Open Next Second SD Card Image** | Mounts or replaces slot 2 without resetting the Next. Use this to keep the default boot card while accessing another image. |
| **Eject Next Second SD Card** | Closes slot 2 without resetting the Next. Finish writes and close files in the guest first. |

Both commands try read/write access first, then read-only. Writes go directly
to the selected image. Custom images do not sync with the Windows folder.
Make a copy before experimenting. If the image cannot be opened for writing,
check its permissions and whether another application has it open.

**Save states and card changes.** Mount the original images in the same slots
before restoring a `.nstate`. Leave slot 2 empty if it was empty when saved.
The emulator checks Windows file identity, so a copy with the same name and
contents can still be rejected. Importing files can replace the working image
and change that identity. If the original file has changed, the emulator may
ask whether to continue. Restoring memory never rolls back card writes.
Mounting, ejecting or writing to either card clears rewind history.

**For programmers.** With the SD ports enabled, write `$FE` to port `$E7` to
select slot 1, `$FD` for slot 2 or `$FF` to deselect both. NextReg `$0A` bit 5
swaps the slot selections. Port `$EB` transfers SPI data. Both cards use
512-byte sectors.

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
Tape playback, cassette recording and automatic Next program loading also
clear rewind history. New checkpoints resume when these operations finish.
Stop tape playback and recording and let any automatic loader finish before saving.

States use Windows profile protection and require a compatible emulator build.
Keep the original SD images mounted in the same slots. Restoring does not undo
SD writes. A warning appears if the emulator detects changes to an image.
Live connections and UART queues reset. Tape position and held keys are not saved.

### Inspectors

Both inspectors sample the machine every 200 ms. Click **Freeze** to hold
the current sample while emulation continues. Click it again to resume
updates and unlock the view selector.

### Next Graphics Inspector

Open **Tools > Next Graphics Inspector** with Ctrl+Shift+G. Compare the live
frame with isolated ULA/LoRes, Layer 2, tilemap and sprite renders. Isolated
views use the current registers, so mid-frame Copper changes may only appear
in the live frame. Select a sprite to see its attributes and apply its palette
offset to the pattern sheets. The eight palette views show indices 0–255 in
row order. Point at a pixel to read its coordinates and RGB value in the
title bar. Click a pixel to pin its coordinates and click it again to release. Pattern views include the pattern number and palette index.
Palette views include the RGB333 value and priority flag. Export BMP writes the selected view at its native resolution.

Pinning tracks the same pixel as its colour changes. To save a particular
sample, click **Freeze** before **Export BMP**. Unfreeze the view to
select another sprite or page.

### Next Hardware Inspector

Open **Tools > Next Hardware Inspector** with Ctrl+Shift+H. Check CPU and
MMU state, SD writes, NextRegs, DMA and Copper instructions, audio, CTC and
UART queues. An asterisk marks register values that changed between samples
within the last second. Changes between samples can go undetected.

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
- **Storage** includes divMMC automatic mapping, two SD slots, a default
  folder-backed card and direct access to raw images.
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

- Opening a snapshot from a ZIP does not install its companion files on
  the SD card.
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
