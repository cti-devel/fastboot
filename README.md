Overview
========
CTI Fastboot is a minimal x86 bootloader that can boot into Linux from either Legacy BIOS (32- or
64-bit) or UEFI boot mode (64-bit only). It operates much like the original LILO, where only the
logical block addresses (LBAs) of the kernel and ramdisk files are stored in an LBA table close to
the Master Boot Record at the beginning of the boot device.

Fastboot can only be used on disks that leave some unpartitioned space between the partition table
and the start of the data partitions. Since most data partitions start on a large aligned boundary
(such as LBA 2048), fastboot uses the spare area to store the second-stage loader and LBA tables.
Most systems only require 4-8 disk sectors to store this data, or about 4KB of space.

Example partition tables are as follows:

### MS-DOS Partition

| LBA#              | Description                                 |
|-------------------|---------------------------------------------|
| LBA 0             | Master Boot Record                          |
| LBA 1             | (Reserved for use by the user)              |
| LBA 2+            | Fastboot second-stage loader and LBA tables |
| LBA 63 or higher  | Start of first partition                    |

### GPT Partition

| LBA#              | Description                                 |
|-------------------|---------------------------------------------|
| LBA 0             | Master Boot Record                          |
| LBA 1-33          | GPT Partition Table                         |
| LBA 34            | (Reserved for use by the user)              |
| LBA 35+           | Fastboot second-stage loader and LBA tables |
| LBA 128 or higher | Start of first partition                    |

The kernel and ramdisk files must exist somewhere on the boot disk, unencrypted. If disk encryption
is used, make sure to include an unencrypted partition on disk to store these files.

Note: If the first partition starts at LBA sector 1, then fastboot cannot be installed on that
disk.


Operation
=========
Fastboot is intended to be very simple to configure and use. It can be used on any block device,
including loopback mounts, as long as the underlying filesystem stores the kernel and ramdisk
files using a 512-byte or higher alignment.

Configuration File
------------------
The default config file is located at /etc/fastboot.conf. This file takes `option=value` or
`option="value"` parameters--one per line. In its basic form, only the "boot=" parameter is
required, which tells the location of the kernel vmlinuz file. The rest of the parameters use
intelligent defaults.

Comments can be placed anywhere in the file when prefixed with a # character. To insert the #
character into a `value` parameter, enclose the `value` parameter in double quotes. Doing so
enables backslashes (\\) to become escape characters, which can be used to escape double quotes or
other backslashes by prefixing that character with a \\.

Example fastboot.conf file:

```
boot=/boot/vmlinuz     # Path to kernel image
disk=/dev/sda
initrd=/boot/ramdisk.img
append="hugepagesz=1G hugepages=3"
```

### Available Parameters

#### boot=
  The location of the kernel vmlinuz file. This is the only required parameter.

#### disk=
  The disk device (or image file) whose MBR will get overwritten with the boot loader. This is
  required for loopback mounts, since it is otherwise impossible to determine the parent device.

#### initrd=
  The ramdisk file to load into the kernel (optional).

#### append=
  Extra command-line parameters to pass to the kernel (optional).

#### efiboot=
  The path to the EFI/BOOT directory on the EFI System Parition. Specify `none` to disable writing
  the EFI loader.

Running Fastboot
----------------
To install the bootloader on a disk device, run the "fastboot" command. The install process runs
as follows:

- Read the `/etc/fastboot.conf` to determine the location of the kernel and ramdisk files in the
  filesystem.
- Determine the parent disk device that contains these files. This is the device that will have the
  bootloader installed.
- Force the filesystem to reserve LBA addresses for these files somewhere on disk. This operation
  includes unwinding any tail-packing or other filesystem-specific permutations on the file.
- Determine all the runs of LBA addresses used by the kernel and ramdisk files.
- Construct an LBA table containing those runs of consecutive LBA addresses.
- Construct the list of kernel parameters. If none of the kernel parameters contains `root=`,
  `rdinit=`, or `noroot`, then the command line is prepended with the Partition UUID of the device
  containing the / root directory using the format `root=PARTUUID=<partition_uuid> rootwait`.
- Write the first-stage loader to the MBR of the disk device.
- Write the second-stage loader, containing the LBA table and kernel parameters, to the disk device
  at LBAs 2 and up (or 35 and up, depending if the disk has a GPT partition table installed).
- Write the EFI loader to the EFI System Partition's EFI/BOOT directory. If no `efiboot=` is
  specified in `fastboot.conf` and either the write fails or the EFI/BOOT directory cannot be
  located, then it is not considered an error.

Command-line Options
--------------------
The fastboot program takes the following command-line options:

#### -d disk-device
  Set the device to use to write the MBR. Either this or the `disk=` config file option is required
  when the kernel and/or ramdisk files are located on a loopback mount. Specifying this option
  overrides the `disk=` config file parameter.

#### -f config-file
  Specify the location of the fastboot config file. This is located at `/etc/fastboot.conf` by
  default.

#### -n
  Perform a dry-run; do not make any changes to the disk.

#### -p partition
  When working with loopback mounts, specify the partition number where the kernel and ramdisk
  files are located. While reading the kernel and ramdisk files, only the LBA address relative to
  the start of the device can be obtained. This parameter allows fastboot to calculate the absolute
  disk LBA by adding the starting sector of the partition to the LBA retrieved by the filesystem.
  If not specified, partition 1 is assumed by default.

#### -r dir
  Specify the real root directory of the system. This prepends a directory to all file paths in
  operation, including modifying the location of the config file, any paths specified in the config
  file, and the location of the / root directory (for determining the default `root=` partition in
  the kernel command line). This shortcut is useful when mounting the real root filesystem in a
  temporary non-root location, e.g. when booting from a rescue disk environment.

#### -v
  Be verbose. This displays the LBA table containing the locations of the kernel and ramdisk files
  on disk.

#### -V
  Display the version of the fastboot program.

#### -? or -h
  Display a short summary of command options.


UEFI Booting
============
To boot from UEFI mode, the EFI Fastboot Companion Bootloader (efiboot.efi) must be installed on an
EFI System Partition. This file can be found in the "efiboot" directory off the top level of the
fastboot source package, or in `$(PREFIX)/lib/fastboot/efiboot.efi` after installation.

The efiboot.efi command must be executed in an EFI environment (such as an EFI shell, or during an
automatic boot). It takes no arguments. Instead, all LBA tables and kernel parameters are read from
the MBR and second-stage bootloader on the boot device. The kernel and ramdisk files need not be
located in the EFI System Partition.

To automatically boot Linux using efiboot.efi, copy the efiboot.efi program to the location
EFI/BOOT/BOOTX64.EFI on the EFI System Partition.

Booting in a 32-bit UEFI boot environment is not supported.


Installation
============
Run `make` in the top-level fastboot software directory to compile, and `make install` to install
to /usr/local/bin/fastboot. Override the install directory by running e.g. `make PREFIX=/usr` to
compile and `make PREFIX=/usr install` to install.

A pre-built "efiboot.efi" is installed in $(PREFIX)/lib/fastboot/efiboot.efi. To recompile
"efiboot.efi", run `make BUILD_EFI=1` and `make BUILD_EFI=1 install` to install it. Copy
"efiboot.efi" to the location EFI/BOOT/BOOTX64.EFI on the EFI System Partition for automatic
booting.

Requirements
------------
- GCC 15 or later is required to compile "fastboot".
- For UEFI boot mode, the kernel "boot=" file to be loaded must be compiled with the kernel config
  option `CONFIG_EFI_STUB` enabled.
- gnu-efi 4.0 or later is required to recompile "efiboot.efi".


Additional Information
======================

Limitations
-----------
- Disks configured for a 4096-byte sector size are not supported.
- The current version of the software is limited to 1 bootloader entry.

LBA table binary format
-----------------------
### LBA Table version 1-2
- In version 2, an LBA address can be 0 in the kernel or ramdisk sections to denote a hole in a
  sparse file. These blocks should be zeroed instead of read from disk.

```
u16: Magic number (0xFB86)
u16: LBA table version number (0x0001)
u16: Number of boot entries stored = n
Loop(n) {
  u32: Ramdisk size in bytes
  u16: Pointer to name of entry (NUL-padded string, 2-byte-aligned)
  u16: Pointer to LBA Information
}

LBA Information {
  Loop() {
    u64: Kernel LBA address (vmlinuz file; Excludes setup information at beginning)
    u16: Number of blocks to read at this address
  }
  u64: 0 (End of kernel file)
  u16: 0

  Loop() {
    u64: Ramdisk LBA address (initrd file)
    u16: Number of blocks to read at this address
  }
  u64: 0 (End of initrd file)
  u16: 0

  Loop() {
    u64: Setup LBA address (vmlinuz file; setup information only)
    u16: Number of blocks to read at this address
  }
  u64: 0 (End of setup file)
  u16: 0

  string: Kernel command-line parameters (NUL-padded string, 2-byte-aligned)
}
```
