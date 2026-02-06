# Revision History
   
## v0.12 - 2026-02-06
 - Drop quotefile and use #embed to include bootloader binaries in fastboot.c.
 - Add `efiboot=` option to specify the location of the ESP EFI/BOOT directory.
 - Automatically update BOOTX64.EFI on the ESP partition.
 - Initial public release

## v0.11 - 2026-01-23
 - Add support for GNU-EFI 4.x and GCC 15.
 - Properly free resources in efiboot if the Linux kernel fails to load.
 - Fix several bugs in loader.S and efiboot.
 - Add support for sparse kernel and ramdisk files.
 - Increase maximum second-stage loader size to 60416 bytes.

## v0.10 - 2023-07-19
 - Expand LBA tables to use 64-bit LBA integers.
 - Redesign the LBA table to support versioning and multiple boot entries (future).
 - Introduce the EFI Fastboot Companion executable, for booting from UEFI mode.

## v0.5 - 2023-06-28
 - Append rootwait whenever the `root=` option is filled in automatically.
 - Fix compiling for when GCC defaults to using PIE mode.

## v0.4 - 2022-07-24
 - Use the `FS_IOC_FIEMAP` ioctl on filesystems that do not support `FIBMAP`.
 - Automatically fill in `root=` option if not specified in append=.

## v0.3 - 2021-03-15
 - Fix compiling for when GCC was configured with --enable-linker-build-id.
 - Install bootloader code at sector 35 instead of 2 if GPT is in use.
 - Error out if bootloader placement would overlap an existing partition.
 - Add -r option to prefix a root directory to the `boot=` and `initrd=` files.
 - Add -n to attempt everything except write the new MBR to disk.
 - Add automatic device detection for /dev/md* and /dev/nvme* drives.

## v0.2 - 2018-04-16
 - Move ramdisk load destination from 0x2000000 to 0x4000000 to avoid being overwritten by early
   kernel structures.

## v0.1 - 2011-11-28
 - Initial version
