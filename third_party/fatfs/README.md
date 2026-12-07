# FatFs

FatFs R0.16 by ChaN is vendored from the [upstream release](https://elm-chan.org/fsw/ff/).
The license is included at the top of the upstream source files.

The local configuration uses 512-byte sectors, FAT12/16/32, UTF-8 paths, and
long filenames. The emulator uses FatFs to import Windows files into the Next
SD image before mounting it through the emulated SPI device.
