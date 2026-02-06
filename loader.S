/* loader.S - Second-stage boot loader for CTI Fastboot */

// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2011-2026 The Poling Group, Inc.

/* Code is expected to start at 0000:1000h in 16-bit real mode */
/* %ss:%sp is expected to be set to 0000:1000h */
/* %dl is expected to have the BIOS boot drive index (usually 0x80) */

	.code16
	.globl	_start
	.type	_start, @function

_start:
	# Set stack pointer to just below our program code
	mov	$_start, %sp

	# Print CTI banner
	mov	$cti_banner, %si
	call	print

	# Store BIOS boot drive index
	mov	%dl, boot_index

	# Enable gate A20 to access memory addresses >= 1 MB
	mov	$0x2401, %ax	# Try 1: Ask the BIOS
	int	$0x15
	jnc	1f		# Jump if successful

	in	$0x92, %al	# Try 2: Set bit 1 on port 0x92
	or	$0x02, %al
	and	$0xfe, %al	# Keep bit 0 clear (System Reset)
	out	%al, $0x92

	# Get pointer to LBA table from 0x07a6
1:	mov	0x07a6, %di
	add	$6, %di		# Advance to LBA entry 1

	# Save ramdisk size for later use
	mov	(%di), %ebx
	mov	%ebx, ramdisk_sz

	# Print "Loading "
	mov	$loading, %si
	call	print

	# Print name of boot entry
	mov	4(%di), %si
	call	print

	# Get pointer to LBA list
	mov	6(%di), %bx

	# Load linux kernel
	mov	$0x100000, %edi	# Set load destination in RAM
	call	load

	# Load ramdisk (if specified)
	add	$10, %bx	# Advance LBA pointer to ramdisk entry
	mov	$0x4000000,%edi	# Set load destination in RAM
	call	load

	# Load linux kernel setup into low-memory at 0xfc00
	add	$10, %bx	# Advance LBA pointer to kernel setup entry
	call	load_setup

	#### Set kernel boot parameters ####

	mov	$0xfc00, %di	# Set load address of kernel

	# Set pointer to kernel command line
	add	$10, %bx	# Advance %bx to kernel command line
	movzwl	%bx, %ebx
	mov	%ebx, 0x228(%di)

	# Set boot loader type to undefined
	movb	$0xff, 0x210(%di)

	# Set load flags
	mov	0x211(%di), %al
	or	$0x80, %al	# CAN_USE_HEAP=1: heap_end_ptr is valid
	mov	%al, 0x211(%di)

	# Set ramdisk start and size values
	mov	ramdisk_sz, %eax
	and	%eax, %eax
	jz	1f		# No ramdisk specified
	movl	$0x4000000, 0x218(%di)
	mov	%eax, 0x21c(%di)

	# Set heap_end_ptr
1:	movw	$0xfe00, 0x224(%di)

	# Print "Done"
	mov	$done, %si
	call	print

	# Prepare to jump to kernel setup area
	cli
	shr	$4, %di
	mov	%di, %ds
	mov	%di, %es
	mov	%di, %fs
	mov	%di, %gs
	mov	%di, %ss
	mov	$0xfffc, %sp

	# Run the kernel
	mov	%di, %ax
	add	$0x20, %ax
	shl	$16, %eax
	mov	%eax, 0xfffc	# Segment CS=DS+0x20, Offset=0
	ljmp	*0xfffc

#### Subroutines ####

# Load a kernel/ramdisk image from file given an LBA sector list using
# 0x10000-0x1fdff as a bounce buffer.
# Inputs:
#  %bx = Pointer to LBA sector list.
#  %edi = Destination address to load file in 32-bit memory space.
# Outputs:
#  %bx = Pointer to end of LBA sector list.
load:
	mov	%bx, lba_ptr	# Save pointer to LBA list
	mov	%edi, dest	# Save destination address

	movw	$0, dap_off
	movw	$0x1000, dap_seg

	# Load Loop

	# Determine number of sectors to load
1:	mov	lba_ptr, %si	# Grab number of sectors from LBA address
	mov	8(%si), %bx
	cmp	$0, %bx
	je	8f		# If #sectors is 0, then loading is finished
	cmp	$127, %bx
	jbe	2f		# If %bx <= 127, jump
	mov	$127, %bx	# Use the lower of sectors load vs. available
2:	mov	%bx, dap_sec	# Store number of sectors to load in DAP

	# Check if LBA address is zero
	mov	(%si), %eax
	mov	4(%si), %edx
	test	%eax, %eax	# If LBA address is non-zero, jump
	jnz	3f
	test	%edx, %edx
	jnz	3f

	# Zero out memory
	call	unreal_mode	# Enter Unreal Mode
	mov	dest, %edi	# Start of Destination
	xor	%eax, %eax
	movzwl	%bx, %ecx
	shl	$7, %ecx	# Number of 4-byte words to zero
	cld
	addr32	rep stosl	# Zero memory; %edi += %ecx*4
	jmp	4f

	# Do the load
3:	mov	%eax, dap_lba
	mov	%edx, dap_lba+4
	mov	$dap, %si	# Pointer to Disk Address Packet
	mov	boot_index, %dl
	mov	$0x42, %ah	# Extended Read Sectors
	int	$0x13
	jc	disk_read_error

	# Copy loaded data to upper memory
	call	unreal_mode	# Enter Unreal Mode
	mov	$0x10000, %esi	# Start of Source
	mov	dest, %edi	# Start of Destination
	movzwl	%bx, %ecx
	shl	$7, %ecx	# Number of 4-byte words to copy
	cld
	addr32	rep movsl	# Copy memory; %edi += %ecx*4

4:	# Print one dot for every 1MB loaded
	mov	dest, %eax
	xor	%edi, %eax
	test	$0x100000, %eax
	jz	5f
	push	%bx
	mov	$0x7, %bx	# Color: Normal
	mov	$0xe2e, %ax	# Print dot
	int	$0x10
	pop	%bx

	# Update LBA pointer
5:	mov	%edi, dest	# Update destination pointer
	mov	lba_ptr, %si	# Grab number of sectors from LBA address
	mov	8(%si), %ax
	sub	%bx, %ax	# Check if we loaded all sectors for this entry
	jnz	6f
	add	$10, %si	# We did; advance LBA pointer to next entry
	mov	%si, lba_ptr
	jmp	1b		# Load more data
6:	mov	%ax, 8(%si)	# We didn't; update remaining sectors in LBA
	mov	(%si), %eax	# Read LBA entry
	mov	4(%si), %edx
	test	%eax, %eax
	jnz	7f
	test	%edx, %edx
	jz	1b		# LBA address is zero; load more data
7:	movzwl	%bx, %ebx	# Increase LBA entry value
	add	%ebx, %eax
	adc	$0, %edx
	mov	%eax, (%si)
	mov	%edx, 4(%si)
	jmp	1b		# Load more data

8:	mov	lba_ptr, %bx	# Update %bx with last entry to LBA
	ret

# Load kernel setup code from file given an LBA sector list to 0xfc00.
# Inputs:
#  %bx = Pointer to LBA sector list.
# Outputs:
#  %bx = Pointer to end of LBA sector list.
load_setup:
	mov	%bx, lba_ptr	# Save pointer to LBA list

	movw	$0, dap_off
	movw	$0xfc0, dap_seg

	# Load Loop

	# Determine number of sectors to load
1:	mov	lba_ptr, %si	# Grab number of sectors from LBA address
	mov	8(%si), %bx
	cmp	$0, %bx
	je	4f		# If #sectors is 0, then loading is finished
	mov	%bx, dap_sec	# Store number of sectors to load in DAP

	# Check if LBA address is zero
	mov	(%si), %eax
	mov	4(%si), %edx
	test	%eax, %eax	# If LBA address is non-zero, jump
	jnz	2f
	test	%edx, %edx
	jnz	2f

	# Zero out memory
	mov	dap_seg, %es
	mov	dap_off, %di
	xor	%ax, %ax
	mov	%bx, %cx
	shl	$8, %cx		# Number of 2-byte words to zero
	cld
	rep	stosw		# Zero memory; %di += %cx*2
	jmp	3f

	# Do the load
2:	mov	%eax, dap_lba
	mov	%edx, dap_lba+4
	mov	$dap, %si	# Pointer to Disk Address Packet
	mov	boot_index, %dl
	mov	$0x42, %ah	# Extended Read Sectors
	int	$0x13
	jc	disk_read_error

	# Increment load starting address
3:	mov	dap_off, %ax
	shl	$9, %bx		# Multiply number of sectors loaded by 512
	add	%bx, %ax
	mov	%ax, dap_off
	mov	lba_ptr, %si	# Grab number of sectors from LBA address
	add	$10, %si	# Advance LBA pointer to next entry
	mov	%si, lba_ptr

	# Load more data
	jmp	1b

4:	mov	lba_ptr, %bx	# Update %bx with last entry to LBA
	ret

# Switch CPU descriptor state to Unreal Mode (access all 32 bits of memory)
# Clobbers: %eax, %cx
unreal_mode:
	cli
	lgdtl	gdtinfo
	mov	%cr0, %eax	# Switch to Protected Mode
	or	$0x01, %al
	mov	%eax, %cr0
	mov	$8, %cx		# Select descriptor 1 for data segments
	mov	%cx, %ds
	mov	%cx, %es
	mov	%cx, %fs
	mov	%cx, %gs
	dec	%al		# Switch back to Real Mode
	mov	%eax, %cr0
	xor	%ax, %ax	# Set data segments back to 0000h
	mov	%ax, %ds
	mov	%ax, %es
	mov	%ax, %fs
	mov	%ax, %gs
	sti
	ret

# Display a disk read error on the screen and reboot.
disk_read_error:
	# Print CRLF
	mov	$crlf, %si
	call	print

	# Set color of next 11 characters Bright Red
	mov	$11, %cx
	mov	$0xc, %bx	# Color: Bright Red
	mov	$0x920, %ax	# Write spaces and attributes to screen
	int	$0x10

	# Print "Disk error" message
	mov	$err_load, %si
	call	print

	# Print "Press any key" message
	mov	$any_key, %si
	call	print

	# Wait for keypress
	xor	%ah, %ah
	int	$0x16

	# Reboot
	ljmp	$0xf000, $0xfff0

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

cti_banner:
	.string "CTI Linux System Loader\r\n"
loading:
	.string "Loading "
crlf:
	.string "\r\n"
err_load:
	.string	"Disk error: Failed to load Linux kernel (I/O error)\r\n\n"
any_key:
	.string	"Press any key to reboot.\r\n"
done:
	.string " done.\r\n"

#### Global Variables ####

	.section ".data"

# Global Descriptor Table
gdtinfo:
	.word	gdt_end-gdt-1
	.int	gdt

	# GDT Entry 0 (Unused)
	.align	16
gdt:	.zero	8

	# GDT Entry 1 (32-bit flat data segment)
	.word	0xffff
	.word	0
	.byte	0
	.byte	0x92
	.byte	0xcf
	.byte	0

	.zero	8
gdt_end:

# Disk Address Packet
dap:	.byte	0x10		# DAP Length
	.byte	0		# Unused (zero)
dap_sec:.word	0		# Number of sectors to read
dap_off:.word	0		# Offset
dap_seg:.word	0		# Segment
dap_lba:.quad	0		# LBA start address

#### BSS Variables ####

	.section ".bss"

boot_index:
	.byte	0		# BIOS boot drive index
	.zero	1
lba_ptr:
	.word	0		# Next LBA entry to load from
dest:
	.int	0		# Destination address counter
ramdisk_sz:
	.int	0		# Ramdisk size (in bytes)
