# ZX Spectrum Emulator

Small ZX Spectrum emulator in C for Windows. It uses the Win32 API for display,
input, and audio, and builds with MSVC through a Premake-generated Visual
Studio solution.

It emulates the 48K, 128K, +2, +2A, and +3 Sinclair models and the ZX
Spectrum Next, and includes a debugger, an assembler, and a poke tool.

## Documentation

- [Offline manual source](docs/help/start.html) - getting started, media,
  shortcuts, tools, and troubleshooting. Build the emulator to generate the
  searchable copy in `redist/help`.

- [Spectrum Next](docs/spectrum-next.md) - setting up NextZXOS, running NEX
  and SNX files, and what the Next model emulates
- [Debugger](docs/debugger.md) - CPU flags, stepping, Run to Cursor,
  breakpoint navigation, watchpoints, and conditions
- [Assembler](docs/assembler.md) - editor shortcuts, Assemble and Debug,
  syntax, Z80N instructions, and sample programs

## Current scope

- 48K model
- 128K model with ROM switching and RAM paging through port `0x7FFD`
- Pentagon 128K uses `128p-0.rom` and `128p-1.rom`, a 3.5 MHz clock, 320
  lines of 224 T-states (71,680 per frame), a 36-T-state interrupt and
  uncontended RAM. Select it with `Ctrl+7` or `--pentagon`. Z80 and SZX
  snapshots identify the model. Select Pentagon before loading a 128K SNA
  because SNA does not distinguish the two machines.
- Spectrum +2 model with 128K-compatible paging and optional dedicated ROM
- Spectrum +2A model with four ROM banks, `0x7FFD`/`0x1FFD` paging, and
  all-RAM modes without the +3 floppy controller
- ZX Interface 1 on 48K/128K/+2 machines, with shadow-ROM paging and two
  read/write Microdrives using standard `.mdr` cartridge images
- Spectrum +3 model with four ROM banks, `0x7FFD`/`0x1FFD` paging,
  all-RAM modes, AY audio, and uPD765 floppy-controller emulation
- ULA screen rendering with border and flash attributes
- ULAplus 64-colour palette mode on ports `0xBF3B`/`0xFF3B`, including
  scanline palette changes, colour-register readback, and the optional Timex
  screen 1, hi-colour, and hi-resolution video modes through port `0xFF`
- Native CPU and frame timing: 3.5 MHz with 69,888 T-states per 48K frame,
  and 3.546894 MHz with 70,908 T-states per 128K-family frame
- Memory-side ULA contention timing for 48K and 128K RAM accesses
- Standard-screen floating-bus reads during active ULA fetches on 48K, 128K
  and +2, plus the latched bus on +2A/+3 printer-status reads such as `0x0FFD`
- Selectable standard, early, and late ULA fetch timing variants in the core
- Keyboard matrix input
- Selectable Kempston, Sinclair 1, Sinclair 2, and Cursor/Protek/AGF joystick
  interfaces for keyboard and XInput-compatible controller input, plus the
  active-low Fuller joystick interface on port `0x7F`
- Configurable keyboard joystick presets: cursor keys, WASD, or QAOP
- Selectable Kempston or interrupt-driven AMX mouse using the host mouse over
  the emulator display
- 48K beeper sound through the Windows audio device
- 128K AY sound through the Windows audio device
- Optional Fuller Audio Box AY on 48K machines, SpecDrum DAC on port `0xDF`,
  and Covox DAC on port `0xFB`
- Optional Currah uSpeech speech synthesiser (SP0256-AL2) from the Sound
  menu; place a 2 KB `uspeech.rom` in `roms` for its BASIC extension
  (direct allophone output works without it)
- Multiface 1, Multiface 128, and Multiface 3 ROM/RAM paging with software
  page ports, NMI button, lockout state, and 8 KB or 16 KB RAM modes
- ZX Spectrum Next with NextZXOS booting from an SD card image, Z80N CPU at
  3.5-28 MHz, 2 MB RAM and MMU, Layer 2, sprites, tilemap, Copper, zxnDMA,
  three AY chips, DACs, divMMC, optional host-backed ESP-AT networking, and
  `.nex`/`.snx` loading; see
  [docs/spectrum-next.md](docs/spectrum-next.md)
- TAP tape loading and cassette output recording to TZX on classic and Next
  machines. Use **Tape / Record Cassette Output** to start, then select it
  again to stop and save.
- `.tzx` v1.20 tape loading, including direct recording, RLE/Z-RLE CSW,
  generalized data, loop/jump/call flow, and interactive select blocks
- `.pzx` v1.x tape loading with pulse, data, pause, browse, extension, and
  conditional stop blocks, including fast loading for standard data blocks
- Standard and extended `.dsk` disk images for the Spectrum +3, including
  sector reads, catalogs, bootable disks, sector writes, and saving changes
  back to the source image
- MGT and compatible IMG through +D or DISCiPLE, TRD and SCL through Beta Disk,
  D40 and D80 through Didaktik, and OPD/OPU through Opus Discovery. The bundled
  `plusd.rom` (G+DOS v1a) and `disciple.rom` (GDOS v3) cover +D and DISCiPLE;
  choose between them under **Disk / MGT Interface** (or `--plusd` / `--disciple`
  on the command line). The loader also recognises SAD, SDF, FDI,
  UDI, and normal TD0 images. SCL, SAD, UDI, and TD0 are read-only.
- `.z80` snapshot loading for 48K, 128K, +2, +2A, and +3 snapshots
- `.z80` snapshot saving for 48K, 128K, +2, +2A, and +3 machines
- `.sna` snapshot loading for 48K and 128K snapshots
- `.sna` snapshot saving for 48K, 128K, and +2 machines
- `.szx` ZX-State snapshot loading for 48K, 128K, +2, +2A, and +3 machines,
  including zlib-compressed RAM pages, paging, AY, ULAplus `PLTT`, Fuller AY,
  SpecDrum, Covox, and Multiface state
- Standard, ULAplus, Timex hi-colour, and Timex hi-resolution `.scr` screen
  loading and saving for the currently displayed RAM bank
- `.zip` archive loading for every supported tape, disk, Microdrive, screen,
  and snapshot format, with an entry picker when an archive contains several
  supported files
- Pause, selectable 1x/2x/4x/8x speed, borderless fullscreen, and centered
  integer display scaling
- A two-second in-memory rewind history sampled every 25 emulated frames
  (approximately 500 ms) on the Sinclair models
- A debugger with execution, memory read/write, and port breakpoints,
  conditions, hit counts, and saved breakpoints. The disassembly supports
  gutter breakpoints, previous and next breakpoint navigation, and Run to
  Cursor. Read-only checkboxes show the eight Z80 flags. Hover over flags and
  other controls for descriptions.
- A Z80 and Z80N assembler that loads code into emulated RAM and can start it
  running or open the debugger paused at its entry address.
- The bundled cycle-stepped Z80 core passes the available ZEXALL instruction
  exerciser; the harness is in `tests/run_zexall.c`
- Eight remembered recent-media paths

### Classic snapshots and Interface 1

- TR-DOS-paged 128K SNA snapshots load and save when a compatible trdos.rom
  is installed.
- SZX export covers all five classic models, including +2A/+3 paging and
  supported Interface 1 ROM state.
- Open MDR or RMD cartridges through Open Media or the Microdrive menu.
  Choose the raw blank cartridge format when creating an RMD for guest
  formatting.
- **Microdrive / Interface 1 Serial** connects guest RS-232 input and output to
  binary files. Choose the same baud rate in the guest and emulator.

## Known limitations

- Classic bitmap and attribute fetches, border colors, ULAplus palette
  changes, and Timex display modes are sampled within the scanline.
  Exact fetch phases for Timex hardware variants still need comparison.
- Flux-level floppy emulation. WD-style sector timing estimates the angular
  positions from image order and does not model physical gaps or weak bits.
  Read Track reconstructs a byte stream from sector images. Write Track
  supports complete tracks within the image's existing track geometry.
- SZX machine variants outside the five currently emulated Sinclair models;
  unrelated peripheral blocks are skipped while core state is restored
- Changing an existing DSK track's sector count or sizes during guest formatting.
  **Disk / Create Blank +3 Disk** creates a standard 40-track image, and the
  guest can format tracks within that layout.
- The SNA format cannot preserve +2A/+3 paging. Save those models as SZX or Z80.
- Sinclair Network connections and physical RS-232 devices

See [docs/spectrum-next.md](docs/spectrum-next.md#known-limitations) for the
Next model's limitations.

## Build

Install Visual Studio with the **Desktop development with C++** workload.
Then run:

```powershell
.\src\build.bat
```

When Premake and the Visual Studio 2022 toolset are available, the script
generates and builds the 64-bit Release solution in build/msvc. Otherwise it
builds the same executable directly with the installed x64 MSVC toolchain.

The build uses the static MSVC runtime and writes `zx-spectrum.exe` and
`Scintilla.dll` to `redist`. It copies the classic ROMs to `redist/roms`,
packages the offline manual in `redist/help`, and creates `redist/sdcard`
for importing Next files. Next firmware is in `redist/roms/next`. The writable SD image stays separate.

From the repository root, run the automated tests in PowerShell.

```powershell
.\tests\build-tests.bat
```

The runner covers the emulator core, CPU and display timing, floating-bus
reads, screen rendering, audio output, and Next SD-card folder imports, Wi-Fi, TLS, and UART behavior.
Test build files go under
`build/tests/`. The TLS tests use Windows PowerShell, a temporary
certificate, and a loopback server.

## Run

Press **F1** or choose **Help / Help Contents** to open the offline manual.
The build packages the HTML manual and its offline search index in `redist/help`.
The manual opens in your default browser. F1 in the Debugger or Assembler
source editor opens that tool's topic. Rebuild after editing the HTML source
in `docs/help` to refresh the packaged files and search index.

With no arguments, the emulator looks for `plus3.rom`, `plus2a.rom`,
`plus2.rom`, `128.rom`, and `48.rom` in `.\redist\roms`. It enables Interface 1 on
48K/128K/+2 machines when `Interface1-v2.rom` is present there. When dedicated +2
or +2A ROMs are absent, the 128K or +3 ROM set is used as a compatible
fallback. Pentagon uses `128.rom` if its dedicated pair is incomplete. Beta Disk uses `trdos.rom`.
MGT images use the interface selected under **Disk / MGT Interface**: `plusd.rom`
for +D or `disciple.rom` for DISCiPLE (both bundled in `roms`). The choice is
remembered across runs; if the selected ROM is absent, the other is used.
A plain launch restores the last available model, including the Next
when its boot files are installed. Without a saved model, the classic startup
order is +3, 128K, then 48K.

The ZX Spectrum Next needs the SD image from the NextZXOS emulator package in
`.\redist\nextzxos`; see [docs/spectrum-next.md](docs/spectrum-next.md#setting-up-nextzxos).
Put Windows files in `redist/sdcard`: that folder is the SD card you see and
edit. At mount, new files and files with newer timestamps are imported into
the guest's working card image (kept in your Windows profile as
`zxspecemu-next-sdcard.img`, regenerated from the boot template plus the
folder whenever it is missing), and guest saves are exported back to the
folder when the emulator closes. Restart the emulator to import changes made
to the folder while the card was mounted.
See [Use the Windows SD card folder](docs/spectrum-next.md#use-the-windows-sd-card-folder).

Optional Multiface ROMs are discovered in the same folder as
`multiface1.rom`, `multiface128.rom`, and `multiface3.rom`. The matching image
must be exactly 8 KB; enable it from the Machine menu before pressing its NMI
button.

```powershell
.\redist\zx-spectrum.exe
```

48K:

```powershell
.\redist\zx-spectrum.exe --48 path\to\48k.rom
```

128K with two 16 KB ROMs:

```powershell
.\redist\zx-spectrum.exe --128 path\to\128-0.rom path\to\128-1.rom
```

128K with one combined 32 KB ROM:

```powershell
.\redist\zx-spectrum.exe --128 path\to\128k-combined.rom
```

Spectrum +2 with one combined 32 KB ROM:

```powershell
.\redist\zx-spectrum.exe --plus2 path\to\plus2.rom
```

Spectrum +2A with one combined 64 KB ROM:

```powershell
.\redist\zx-spectrum.exe --plus2a path\to\plus2a.rom
```

Spectrum +3 with one combined 64 KB ROM:

```powershell
.\redist\zx-spectrum.exe --plus3 path\to\plus3.rom
```

Select the MGT disk interface for MGT/IMG images (`--plusd` is the default):

```powershell
.\redist\zx-spectrum.exe --disciple
.\redist\zx-spectrum.exe --plusd
```

## Keyboard

- `Shift` maps to `CAPS SHIFT`
- `Ctrl` maps to `SYMBOL SHIFT`
- Raw key presses still drive the Spectrum matrix for held keys and games
- Printable keys use the active Windows keyboard layout, so symbols such as `"` follow the host layout
- `Input -> Keyboard Joystick` selects no keyboard joystick, cursor keys plus
  Space, WASD plus Space, or QAOP plus M
- `Input -> Joystick Interface` selects Kempston, Sinclair 1, Sinclair 2,
  Cursor/Protek/AGF, or Fuller; both keyboard presets and controllers use it
- `Input -> Kempston Mouse` exposes host movement and three buttons through
  ports `FBDF`, `FFDF`, and `FADF`
- `Input -> AMX Mouse` emulates the Z80 PIO X/Y data ports at `1F`/`3F`,
  control ports at `5F`/`7F`, programmed IM2 movement vectors, and active-low
  buttons at `DF`; Kempston and AMX mouse modes are mutually exclusive, and
  the selected mode is remembered

## Controller

- An XInput-compatible pad is exposed through the interface selected under
  `Input -> Joystick Interface`; select `Kempston` for Kempston joystick games
- D-pad or left stick maps to directions
- `A`, `B`, `X`, `Y`, shoulders, or triggers map to fire

## Menu

- `File -> Open Media or Snapshot...` opens NEX, SNX, ZIP, TAP, TZX, PZX,
  MDR, RMD, supported floppy images, SCR, Z80, SNA, and SZX files.
- Opening a NEX or SNX switches to the Next. Launch through the NextZXOS
  Browser when a title needs NextZXOS services, companion data files, or
  an open handle to its own NEX file. Keep the whole game folder on the card.
- `File -> Save Snapshot...` exports Z80 and SZX on all five classic models
  and SNA on 48K, 128K, and +2.
- `File -> Save Screen...` exports the displayed classic screen as SCR,
  including the extra data for ULAplus and Timex modes when active.
- `File -> Recent Media` remembers the eight most recently opened media files
- Drag one supported media, screen, archive, or snapshot file onto the emulator
  window to load it through the same media handling
- ZIP archives support stored and deflated entries. Disk and Microdrive images
  opened from an archive are mounted read-only so the archive cannot be
  overwritten accidentally. Multi-disk, encrypted, ZIP64-sized, and
  compression methods other than stored/Deflate are rejected with a clear
  error.
- Opening a `.dsk` inserts it as +3 drive `A:`, switches to the +3 model,
  and starts the ROM Loader so bootable disks run automatically
- `Disk -> Open Drive 1...` selects the controller and resets to a compatible
  classic model. Drive 2 takes a compatible image. At startup, use
  `--disk2=path` to mount the second image.
- Use `Save Drive 1` or `Save Drive 2` to write changes to a writable image.
  Ejecting a modified disk offers to save the changes.
- `Microdrive -> Drive 1` and `Drive 2` insert and eject MDR or RMD cartridges
  and control their write-protect state. New Empty Cartridge... creates a
  formatted 254-sector image whose cartridge label comes from the filename;
  changed cartridges can be saved explicitly or on eject/exit
- Opening or dropping an `.mdr` inserts it into the first free Microdrive. If
  +2A or +3 is active, the emulator switches to an Interface 1-compatible model.
- On classic models, `Tape -> Auto-load Tapes On Open` starts a BASIC or ROM
  tape loader when you open a tape. With the setting off, the emulator
  inserts and rewinds the tape for manual loading.
- On the Next, opening a tape inserts and rewinds it while leaving the current
  program running. Use `Play Tape` for a custom loader that needs live pulses.
- Tape and snapshot files are read in the background so opening larger `.tap`,
  `.tzx`, `.pzx`, `.z80`, `.sna`, or `.szx` files does not stall the main window
- Standard ROM `LOAD ""` operations fast-load automatically for `.tap`,
  standard-block `.tzx`, and standard-data `.pzx` files
- `Tape -> Use Fast Tape Loading` runs custom and turbo tape loaders as quickly as the host CPU allows, without generating intermediate audio or frames; it is enabled by default
- Use `F3` or `Tape -> Play Tape` only for custom loaders or real-time tape playback
- Press `F4` or use `Tape -> Stop Tape` to stop real-time playback
- `Machine -> Reset` resets the active machine
- `Tape -> Save BASIC Program to Tape...` writes the current BASIC program as a
  standard two-block `.tap` image
- `Tape -> Save RAM to Tape...` writes the visible `0x4000`-`0xFFFF` RAM range
  as a CODE block in a `.tap` image
- `File -> Exit` closes the emulator
- `Machine` switches among 48K, 128K, +3, +2, +2A, and ZX Spectrum Next. The
  machine in use when the emulator closes is started again next time; a model
  flag, ROM path, or media file on the command line takes precedence
- A `.tap` file opened from Explorer or the command line starts on the 128K
  (when `128.rom` is available) so the 128K Tape Loader runs it; this does not
  change the saved model. A model flag such as `--48` overrides it
- `Ctrl+1` through `Ctrl+7` select 48K, 128K, +3, +2, +2A, Next and Pentagon 128K
- `Machine -> Speed` selects 1x, 2x, 4x, or 8x and remembers the selection
- `F2` pauses and `F6` cycles through the speed choices
- On Sinclair models, `Backspace` or `Machine -> Rewind 2 Seconds` rewinds two
  emulated seconds, or to the oldest available half-second checkpoint when less
  history exists. On the Next use `Ctrl+Backspace` to rewind and `Backspace` for DELETE.
- Next supports `Ctrl+S` for Windows profile-protected `.nstate` files and
  `F7`/`F8` to save/load the selected slot. SD writes persist across restores.
- Open the Next graphics inspector with `Ctrl+Shift+G` and hardware inspector
  with `Ctrl+Shift+H`. See [Next controls and limitations](docs/spectrum-next.md).
- `F11` toggles fullscreen; `Escape` leaves fullscreen
- `View -> Integer Scaling` keeps the image at a centered whole-number scale
- `View -> Scanlines` applies a lightweight alternating-line display filter;
  the setting is remembered between runs
- `Sound -> Mute Sound` or `Ctrl+M` toggles all emulator audio and remembers the choice between runs
- The Sound menu also enables Fuller AY, SpecDrum, Covox, and the Currah
  uSpeech; the Machine menu attaches the matching Multiface and `Alt+F5`
  presses its NMI button
- `Tools -> Assembler...` (`Ctrl+Shift+A`) opens a small RAM patching
  assembler. Press `Ctrl+F5` to assemble and run, or `Ctrl+Shift+F5` to
  assemble and start paused in the debugger. See [Assembler](docs/assembler.md).
- `Tools -> Debugger...` (`Ctrl+Shift+D`) opens the debugger on any model,
  including the Next. Use `Ctrl+F10` to run to the disassembly cursor and
  `Ctrl+PgUp` / `Ctrl+PgDn` to browse enabled execution breakpoints.
  See [Debugger](docs/debugger.md).
- `Tools -> Poke...` (`Ctrl+Shift+P`) opens a small RAM poke tool for writing
  one or more byte values directly to memory on classic models.

## Settings

Settings are stored in `%APPDATA%\zxspecemu.ini`: the selected machine, speed,
mute, input choices, tape options, recent media, and debugger breakpoints.
Delete the file to return to the defaults.

## Notes

This is a deliberately simple emulator shell built around the vendored `chips`
ZX Spectrum core under the zlib/libpng license. The license text is in
[third_party/chips/LICENSE.txt](third_party/chips/LICENSE.txt).
