/* mbr.S - Master boot record for CTI Fastboot */

// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2011-2026 The Poling Group, Inc.

/* Code is expected to start at 0000:7c00h in 16-bit real mode */
/* %dl is expected to have the boot device bios code (usually 0x80) */

	.code16
	.globl	_start
	.type	_start, @function

_start:
	# Set stack pointer to 0000:1000
	xor	%ax, %ax
	cli
	mov	%ax, %ss
	mov	$0x1000, %sp
	sti

	# Set segment registers to 0000h
	mov	%ax, %ds
	mov	%ax, %es
	mov	%ax, %fs
	mov	%ax, %gs

	# Relocate self to 0x0600
	mov	$0x7c00, %si
	mov	$0x0600, %di
	mov	$256, %cx
	cld
	rep	movsw

	# Jump to self at 0x0600
	ljmp	$0x0000, $reloc
reloc:

	# Read X sectors from disk starting at LBA Y to address 0x1000
	# "X" & "Y" are filled in by the installer program that writes the MBR
	mov	$dap, %si	# Pointer to Disk Address Packet
	mov	$0x42, %ah	# Extended Read Sectors (uses %dl from bios)
	int	$0x13
	jc	disk_read_error

	# Run second-stage boot loader
	ljmp	$0x0000, $0x1000

#### Subroutines ####

# Display a disk read error on the screen and exit.
disk_read_error:
	# Set text color of next 11 characters to Bright Red
	mov	$11, %cx
	mov	$0xc, %bx	# Color: Bright Red
	mov	$0x920, %ax	# Write spaces and attributes to screen
	int	$0x10

	# Print error message
	mov	$err_stage2, %si
	call	print

	# Exit to BIOS
	int	$0x18

# Display a string on the screen and move the cursor.
# %si = String pointer.
# Clobbers: %ax, %bx
print:	mov	$0x7, %bx	# Color: Normal (only on some PCs)
	mov	$0xe, %ah	# Teletype output
1:	lodsb
	and	%al, %al
	jz	2f
	int	$0x10
	jmp	1b
2:	ret
	
#### Messages ####

err_stage2:
	.string	"Disk error: Failed to read the second-stage boot loader\r\n\n"

#### Structures ####

	.org	0x1a6

	# Pointer to LBA table
	.zero	2

	# Disk Address Packet
dap:	.byte	0x10		# DAP Length
	.byte	0		# Unused (zero)
	.word	0		# Number of sectors to read
	.word	0x1000		# Offset
	.word	0x0000		# Segment
	.quad	0		# LBA start address

	# Disk ID
	.zero	6

	# Partition Table
	.zero	64

	# MBR Signature
	.word	0xaa55
