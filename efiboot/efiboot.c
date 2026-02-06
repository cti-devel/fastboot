/* efiboot.c - EFI fastboot companion executable */
/* Written by Byron Stanoszek <gandalf@winds.org>  - Jul  9 2023 */

// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2011-2026 The Poling Group, Inc.

#include <efi.h>
#include <efilib.h>
#include <efiprot.h>

/* Address where second-stage loader is loaded; this must match the value in fastboot.c */
#define LOADER_ADDR  0x1000

typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;

struct lba_entry {
  u64 lba;
  u16 sectors;
} __attribute__((packed));

/* Ramdisk loading support */

static EFI_STATUS EFIAPI initrd_loadfile2(
  IN EFI_LOAD_FILE_PROTOCOL *This,
  IN EFI_DEVICE_PATH_PROTOCOL *FilePath,
  IN BOOLEAN BootPolicy,
  IN OUT UINTN *BufferSize,
  IN VOID *Buffer OPTIONAL
);

static u32 ramdisk_size;
static unsigned char *ramdisk;

#define LINUX_EFI_INITRD_MEDIA_GUID \
  {0x5568e427, 0x68fc, 0x4f3d, {0xac, 0x74, 0xca, 0x55, 0x52, 0x31, 0xcc, 0x68}}

static const struct {
  VENDOR_DEVICE_PATH vendor;
  EFI_DEVICE_PATH_PROTOCOL end;
} __attribute__((packed)) initrd_dp={
  .vendor={{MEDIA_DEVICE_PATH, MEDIA_VENDOR_DP, {sizeof(VENDOR_DEVICE_PATH)}},
           LINUX_EFI_INITRD_MEDIA_GUID},
  .end={END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, {sizeof(EFI_DEVICE_PATH_PROTOCOL)}},
};

static EFI_LOAD_FILE_PROTOCOL InitrdLoadFile2;

/* Static Functions */
static EFI_STATUS get_disk_blkio(EFI_HANDLE ImageHandle, EFI_BLOCK_IO_PROTOCOL **BlkIo);
static bool is_parent_device(EFI_DEVICE_PATH_PROTOCOL *dp1, EFI_DEVICE_PATH_PROTOCOL *dp2);
static u32 utf8_to_ucs2(CHAR16 *ws, unsigned char *s);


/**** Main Program *******************************************************************************/

// Main program entry.
//
EFI_STATUS efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
  struct {
    MEMMAP_DEVICE_PATH memmap;
    EFI_DEVICE_PATH_PROTOCOL end;
  } __attribute__((packed)) kernel_dp;

  EFI_HANDLE kernel_image;
  EFI_LOADED_IMAGE_PROTOCOL *kernel_loaded_image;
  EFI_BLOCK_IO_PROTOCOL *BlkIo;
  EFI_STATUS Status;

  struct lba_entry *lba_entry, *lba_table, *setup_table;
  unsigned char mbr[512], *stage2, *kernel, *bootname, *cmdline, *s;
  CHAR16 *bootname_ucs2, *cmdline_ucs2;
  u32 lba_table_offset, lba_entry_offset, stage2_sectors, kernel_sectors=0, ramdisk_sectors=0;
  u32 bootname_offset, bootname_len, cmdline_len, cmdline_ucs2_len;
  u32 offset, total, cursor;
  u64 stage2_lba;

  InitializeLib(ImageHandle, SystemTable);

  Print(L"CTI Linux System Loader\n");

  /* Get a Block I/O handle to the parent disk of the partition we booted from */
  Status=get_disk_blkio(ImageHandle, &BlkIo);
  if(EFI_ERROR(Status))
    return Status;

  /* Read the MBR from the boot device; note this will fail on disks with a 4K sector size */
  Status=BlkIo->ReadBlocks(BlkIo, BlkIo->Media->MediaId, 0, sizeof(mbr), mbr);
  if(EFI_ERROR(Status)) {
    Print(L"Failed to read the MBR of the boot device: %r\n", Status);
    return Status;
  }

  /* Extract some parameters from the MBR */
  lba_table_offset=*(u16 *)&mbr[0x1a6]-LOADER_ADDR;
  stage2_lba=*(u64 *)&mbr[0x1b0];
  stage2_sectors=*(u16 *)&mbr[0x1aa];

  /* Allocate memory to read the second-stage loader */
  Status=BS->AllocatePool(EfiLoaderData, stage2_sectors*512, (void **)&stage2);
  if(EFI_ERROR(Status)) {
    Print(L"Failed to allocate memory for the second-stage loader: %r\n", Status);
    return Status;
  }

  /* Read the second stage loader code from the boot device */
  Status=BlkIo->ReadBlocks(BlkIo, BlkIo->Media->MediaId, stage2_lba, stage2_sectors*512, stage2);
  if(EFI_ERROR(Status)) {
    Print(L"Failed to read the second-stage loader from the boot device: %r\n", Status);
    goto out1;
  }

  /* Validate the LBA table */
  if(*(u16 *)&stage2[lba_table_offset] != 0xfb86) {
    Print(L"Failed to locate the LBA table on the boot device\n");
    Status=EFI_NOT_FOUND;
    goto out1;
  }
  if(*(u16 *)&stage2[lba_table_offset+2] == 0 ||
     *(u16 *)&stage2[lba_table_offset+2] > 2) {
    Print(L"Failed to read the LBA table from the boot device: Unsupported version %d\n",
          *(u16 *)&stage2[lba_table_offset+2]);
    Status=EFI_UNSUPPORTED;
    goto out1;
  }
  if(*(u16 *)&stage2[lba_table_offset+4] == 0) {
    Print(L"No boot entries are present on the boot device\n");
    Status=EFI_NO_MAPPING;
    goto out1;
  }

  /* Read boot entry 1 */
  ramdisk_size=*(u32 *)&stage2[lba_table_offset+6];
  bootname_offset=*(u16 *)&stage2[lba_table_offset+10]-LOADER_ADDR;
  lba_entry_offset=*(u16 *)&stage2[lba_table_offset+12]-LOADER_ADDR;

  /* Calculate the size of the Linux kernel and ramdisk */
  lba_table=(struct lba_entry *)&stage2[lba_entry_offset];
  for(lba_entry=lba_table;lba_entry->sectors;lba_entry++)
    kernel_sectors += lba_entry->sectors;
  for(lba_entry++;lba_entry->sectors;lba_entry++)
    ramdisk_sectors += lba_entry->sectors;

  /* Include setup area as part of the kernel */
  setup_table=++lba_entry;
  for(;lba_entry->sectors;lba_entry++)
    kernel_sectors += lba_entry->sectors;

  /* Get string length of entry 1's boot name */
  bootname=&stage2[bootname_offset];
  for(s=bootname;*s;s++);
  bootname_len=s-bootname+1;

  /* Allocate memory to hold the bootname */
  Status=BS->AllocatePool(EfiLoaderData, bootname_len*2, (void **)&bootname_ucs2);
  if(EFI_ERROR(Status)) {
    Print(L"Failed to allocate memory for the boot entry name: %r\n", Status);
    goto out1;
  }

  /* Convert the boot name to UCS-2 format */
  utf8_to_ucs2(bootname_ucs2, bootname);

  /* Print boot name */
  Print(L"Loading %s", bootname_ucs2);

  /* Get string length of the kernel command line */
  cmdline=(void *)(lba_entry+1);
  for(s=cmdline;*s;s++);
  cmdline_len=s-cmdline+1;

  /* Allocate memory to read the Linux kernel image */
  Status=BS->AllocatePages(AllocateAnyPages, EfiLoaderData, (kernel_sectors+7)/8,
                           (EFI_PHYSICAL_ADDRESS *)&kernel);
  if(EFI_ERROR(Status)) {
    Print(L"\nFailed to allocate memory for the Linux kernel: %r\n", Status);
    goto out2;
  }

  /* Read the Linux kernel from the boot device (concatenate setup and kernel LBA tables) */
  offset=total=cursor=0;
  for(lba_entry=setup_table;lba_entry->sectors;lba_entry++) {
    if(!lba_entry->lba)
      SetMem(kernel+offset, lba_entry->sectors*512, 0);
    else {
      Status=BlkIo->ReadBlocks(BlkIo, BlkIo->Media->MediaId, lba_entry->lba,
                               lba_entry->sectors*512, kernel+offset);
      if(EFI_ERROR(Status)) {
        Print(L"\nFailed to read the Linux kernel from the boot device: %r\n", Status);
        goto out3;
      }
    }

    offset += lba_entry->sectors*512;
    total += lba_entry->sectors*512;

    /* Print a dot for each 1MB loaded */
    while(cursor+1048576 <= total) {
      cursor += 1048576;
      Print(L".");
    }
  }

  for(lba_entry=lba_table;lba_entry->sectors;lba_entry++) {
    if(!lba_entry->lba)
      SetMem(kernel+offset, lba_entry->sectors*512, 0);
    else {
      Status=BlkIo->ReadBlocks(BlkIo, BlkIo->Media->MediaId, lba_entry->lba,
                               lba_entry->sectors*512, kernel+offset);
      if(EFI_ERROR(Status)) {
        Print(L"\nFailed to read the Linux kernel from the boot device: %r\n", Status);
        goto out3;
      }
    }

    offset += lba_entry->sectors*512;
    total += lba_entry->sectors*512;

    /* Print a dot for each 1MB loaded */
    while(cursor+1048576 <= total) {
      cursor += 1048576;
      Print(L".");
    }
  }

  /* Read the ramdisk (if present) */
  if(ramdisk_size) {
    /* Allocate memory to read the ramdisk */
    Status=BS->AllocatePages(AllocateAnyPages, EfiLoaderData, (ramdisk_sectors+7)/8,
                             (EFI_PHYSICAL_ADDRESS *)&ramdisk);
    if(EFI_ERROR(Status)) {
      Print(L"\nFailed to allocate memory for the ramdisk: %r\n", Status);
      goto out3;
    }

    /* Read the ramdisk from the boot device */
    offset=0;
    for(lba_entry++;lba_entry->sectors;lba_entry++) {
      if(!lba_entry->lba)
        SetMem(ramdisk+offset, lba_entry->sectors*512, 0);
      else {
        Status=BlkIo->ReadBlocks(BlkIo, BlkIo->Media->MediaId, lba_entry->lba,
                                 lba_entry->sectors*512, ramdisk+offset); 
        if(EFI_ERROR(Status)) {
          Print(L"\nFailed to read the ramdisk from the boot device: %r\n", Status);
          goto out4;
        }
      }

      offset += lba_entry->sectors*512;
      total += lba_entry->sectors*512;

      /* Print a dot for each 1MB loaded */
      while(cursor+1048576 <= total) {
        cursor += 1048576;
        Print(L".");
      }
    }
  }

  Print(L" done.\n");

  /* Create a memory device path for the kernel image */
  kernel_dp.memmap.Header.Type=HARDWARE_DEVICE_PATH;
  kernel_dp.memmap.Header.SubType=HW_MEMMAP_DP;
  kernel_dp.memmap.Header.Length[0]=sizeof(kernel_dp.memmap);
  kernel_dp.memmap.Header.Length[1]=0;
  kernel_dp.memmap.MemoryType=EfiLoaderData;
  kernel_dp.memmap.StartingAddress=(EFI_PHYSICAL_ADDRESS)(UINTN)kernel;
  kernel_dp.memmap.EndingAddress=(EFI_PHYSICAL_ADDRESS)(UINTN)kernel+kernel_sectors*512-1;

  kernel_dp.end.Type=END_DEVICE_PATH_TYPE;
  kernel_dp.end.SubType=END_ENTIRE_DEVICE_PATH_SUBTYPE;
  kernel_dp.end.Length[0]=sizeof(kernel_dp.end);
  kernel_dp.end.Length[1]=0;

  /* Load the kernel as an EFI application */
  Status=BS->LoadImage(0, ImageHandle, (EFI_DEVICE_PATH *)&kernel_dp, kernel,
                       kernel_sectors*512, &kernel_image);
  if(EFI_ERROR(Status)) {
    Print(L"Failed to load the Linux kernel: %r\n", Status);
    goto out4;
  }

  /* Free the original kernel image (ignore any failure here) */
  BS->FreePages((EFI_PHYSICAL_ADDRESS)(UINTN)kernel, (kernel_sectors+7)/8);
  kernel_sectors=0;

  /* Get the Loaded Image Protocol for the loaded kernel image */
  Status=BS->HandleProtocol(kernel_image, &gEfiLoadedImageProtocolGuid,
                           (void **)&kernel_loaded_image);
  if(EFI_ERROR(Status)) {
    Print(L"Failed to get the loaded image for the kernel: %r\n", Status);
    goto out5;
  }

  /* Allocate memory to hold the kernel command line */
  Status=BS->AllocatePool(EfiLoaderData, cmdline_len*2, (void **)&cmdline_ucs2);
  if(EFI_ERROR(Status)) {
    Print(L"Failed to allocate memory for the kernel command line: %r\n", Status);
    goto out5;
  }

  /* Convert the kernel command line to UCS-2 format */
  cmdline_ucs2_len=utf8_to_ucs2(cmdline_ucs2, cmdline);

  /* Store the command line as arguments to the kernel EFI stub */
  kernel_loaded_image->LoadOptions=cmdline_ucs2;
  kernel_loaded_image->LoadOptionsSize=cmdline_ucs2_len*2;

  if(ramdisk_size) {
    /* Register our own EFI_LOAD_FILE2_PROTOCOL for transferring the initrd to the kernel */
    InitrdLoadFile2.LoadFile=initrd_loadfile2;
    Status=BS->InstallMultipleProtocolInterfaces(&kernel_image,
                &gEfiLoadFile2ProtocolGuid, &InitrdLoadFile2,
                &gEfiDevicePathProtocolGuid, &initrd_dp,
                NULL);
    if(EFI_ERROR(Status)) {
      Print(L"Failed to install the LoadFile2 protocol: %r\n", Status);
      goto out6;
    }
  }

  /* Start the Linux kernel */
  Status=BS->StartImage(kernel_image, NULL, NULL);
  if(EFI_ERROR(Status))
    Print(L"Failed to start the Linux kernel: %r\n", Status);

  /* Linux failed to start; clean up resources */

  if(ramdisk_size) {
    BS->UninstallMultipleProtocolInterfaces(kernel_image,
         &gEfiLoadFile2ProtocolGuid, &InitrdLoadFile2,
         &gEfiDevicePathProtocolGuid, &initrd_dp, 
         NULL);
  }

  out6:
  BS->FreePool(cmdline_ucs2);

  out5:
  BS->UnloadImage(kernel_image);

  out4:
  if(ramdisk_size)
    BS->FreePages((EFI_PHYSICAL_ADDRESS)(UINTN)ramdisk, (ramdisk_sectors+7)/8);

  out3:
  if(kernel_sectors)
    BS->FreePages((EFI_PHYSICAL_ADDRESS)(UINTN)kernel, (kernel_sectors+7)/8);

  out2:
  BS->FreePool(bootname_ucs2);

  out1:
  BS->FreePool(stage2);

  return Status;
}

// Get the Block I/O Protocol for the parent disk device of the boot partition referenced by
// 'ImageHandle', and store it in 'BlkIo'.
//
static EFI_STATUS get_disk_blkio(EFI_HANDLE ImageHandle, EFI_BLOCK_IO_PROTOCOL **BlkIo)
{
  EFI_LOADED_IMAGE_PROTOCOL *LoadedImage;
  EFI_DEVICE_PATH_PROTOCOL *DevicePath, *BlockIoDevicePath;
  EFI_HANDLE *Handles;
  EFI_STATUS Status;
  UINTN i, HandleCount;

  /* Get the Loaded Image Protocol Instance for the application */
  Status=BS->HandleProtocol(ImageHandle, &gEfiLoadedImageProtocolGuid, (void **)&LoadedImage);
  if(EFI_ERROR(Status)) {
    Print(L"Failed to get the loaded image protocol instance: %r\n", Status);
    return Status;
  }

  /* Get the device path of the boot device */
  Status=BS->HandleProtocol(LoadedImage->DeviceHandle, &DevicePathProtocol, (void **)&DevicePath);
  if(EFI_ERROR(Status)) {
    Print(L"Failed to get the device path of the boot device: %r\n", Status);
    return Status;
  }

  /* Locate the BlockIo Protocol instances */
  Status=BS->LocateHandleBuffer(ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &HandleCount,
                                &Handles);
  if(EFI_ERROR(Status)) {
    Print(L"Failed to locate the Block I/O handles: %r\n", Status);
    return Status;
  }

  /* Loop over the handles to find the one that matches only the parent disk of our device path */
  for(i=0;i < HandleCount;i++) {
    Status=BS->HandleProtocol(Handles[i], &DevicePathProtocol, (void **)&BlockIoDevicePath);
    if(EFI_ERROR(Status))
      continue;

    if(is_parent_device(DevicePath, BlockIoDevicePath)) {
      /* Get the Block I/O Protocol for this device */
      Status=BS->HandleProtocol(Handles[i], &BlockIoProtocol, (void **)BlkIo);
      if(EFI_ERROR(Status)) {
        FreePool(Handles);
        Print(L"Failed to get the Block I/O protocol for the boot device: %r\n", Status);
        return Status;
      }

      FreePool(Handles);
      return EFI_SUCCESS;
    }
  }

  FreePool(Handles);
  Print(L"Unable to determine the boot device\n");
  return EFI_NOT_FOUND;
}

// Return true if 'dp2' is a parent device of 'dp1', given the device path of each.
//
static bool is_parent_device(EFI_DEVICE_PATH_PROTOCOL *dp1, EFI_DEVICE_PATH_PROTOCOL *dp2)
{
  while(!IsDevicePathEnd(dp1) && !IsDevicePathEnd(dp2)) {
    if(dp1->Type != dp2->Type || dp1->SubType != dp2->SubType ||
       DevicePathNodeLength(dp1) != DevicePathNodeLength(dp2) ||
       CompareMem(dp1, dp2, DevicePathNodeLength(dp1)) != 0) {
      return 0;
    }

    dp1=NextDevicePathNode(dp1);
    dp2=NextDevicePathNode(dp2);
  }

  return (!IsDevicePathEnd(dp1) && IsDevicePathEnd(NextDevicePathNode(dp1)) &&
          IsDevicePathEnd(dp2));
}

// Convert a UTF-8 string 's' to a 16-bit UCS-2 formatted string 'ws'. The caller must ensure 'ws'
// contains at least twice as many bytes as "strlen(s)+1". Invalid multi-byte sequences or
// characters above the FFFFh code range will be substituted with the replacement character
// (FFFDh).
//
// Returns the number of characters written to 'ws', including the terminating NUL.
//
static u32 utf8_to_ucs2(CHAR16 *ws, unsigned char *s)
{
  CHAR16 *start=ws;
  u32 mb=0, mbt=0;

  for(;;s++) {
    if(*s >= 128 && *s < 192) {  /* Continuation byte */
      ++mbt;
      if(mb) {
        *ws <<= 6;
        *ws |= (*s & 0x3f);
      }
      continue;
    }
    if(mb || mbt) {
      if(mbt != mb || mb > 2)
        *ws=0xfffd;
      ws++;
      mb=mbt=0;
    }
    if(*s < 128) {  /* ASCII character */
      *ws++=*s;
      if(!*s)
        break;
    } else if(*s >= 192 && *s < 224) {  /* 2-byte sequence */
      mb=1;
      *ws=(*s & 0x1f);
    } else if(*s >= 224 && *s < 240) {  /* 3-byte sequence */
      mb=2;
      *ws=(*s & 0x0f);
    } else if(*s >= 240 && *s < 248) {  /* 4-byte sequence */
      mb=3;
      *ws=(*s & 0x07);
    } else if(*s >= 248 && *s < 252) {  /* 5-byte sequence */
      mb=4;
      *ws=(*s & 0x03);
    } else if(*s >= 252 && *s < 254) {  /* 6-byte sequence */
      mb=5;
      *ws=(*s & 0x01);
    } else {
      *ws++=0xfffd;
    }
  }

  return ws-start;
}

// Callback function: This is called by the Linux kernel to load the initrd file into memory.
//
static EFI_STATUS EFIAPI initrd_loadfile2(
  IN EFI_LOAD_FILE_PROTOCOL *This,
  IN EFI_DEVICE_PATH_PROTOCOL *FilePath,
  IN BOOLEAN BootPolicy,
  IN OUT UINTN *BufferSize,
  IN VOID *Buffer OPTIONAL
)
{
  UINTN in_size;

  /* Validate function parameters */
  if(BootPolicy)
    return EFI_UNSUPPORTED;
  if(This != &InitrdLoadFile2 || !BufferSize)
    return EFI_INVALID_PARAMETER;
  if(!ramdisk_size)
    return EFI_NOT_FOUND;

  /* Store the total ramdisk size in *BufferSize */
  in_size=*BufferSize;
  *BufferSize=ramdisk_size;

  /* Make sure the buffer is big enough to copy the ramdisk to the target */
  if(!Buffer || in_size < ramdisk_size)
    return EFI_BUFFER_TOO_SMALL;

  /* Copy the ramdisk */
  CopyMem(Buffer, ramdisk, ramdisk_size);
  return EFI_SUCCESS;
}
