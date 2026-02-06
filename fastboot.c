/* fastboot.c - CTI Fastboot Installer */
/* Written by Byron Stanoszek <gandalf@winds.org>  - Nov 28 2011 */

// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2011-2026 The Poling Group, Inc.

#define _GNU_SOURCE

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <getopt.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/sendfile.h>
#include <linux/fs.h>
#include <linux/kdev_t.h>
#include <linux/major.h>
#include <linux/fiemap.h>
#include <linux/magic.h>

#define VERSION "0.12 - Feb  6 2026"

#define LOADER_ADDR  0x1000                // Address where second-stage loader is loaded
#define STAGE2_SZ    (0xfc00-LOADER_ADDR)  // Maximum size of the second-stage loader

#define quad long long
#define u16 unsigned short
#define u32 unsigned int
#define u64 unsigned long long

#define align8 __attribute__((aligned(8)))

#define isspace(c) ({ char _c=c; (_c == ' ' || (_c >= 9 && _c <= 13)); })

/* Align a size value up to the nearest 'n' (power of two) */
#define align(sz, n) (((sz)+(n-1)) & ~(n-1))

/* Generic min() and max() functions */
#undef min
#undef max
#define min(x,y) ({ typeof(x) _x=x; typeof(y) _y=y; (_x < _y)?_x:_y; })
#define max(x,y) ({ typeof(x) _x=x; typeof(y) _y=y; (_x > _y)?_x:_y; })

/* Determine the number of elements in a static array */
#define NELEM(array) (int)(sizeof(array)/sizeof(array[0]))

struct boot_entry {
  u32 ramdisk;             // Ramdisk file size (in bytes)
  u16 name;                // Pointer to the entry name
  u16 lba_info;            // Pointer to the LBA information
} __attribute__((packed));
  
struct lba_table {
  u16 magic;               // Magic number (0xFB86)
  u16 version;             // LBA table version number (1)
  u16 num_entries;         // Number of boot entries stored (hardcoded to 1 for now)

  struct boot_entry entry[1];
} __attribute__((packed));

struct lba_entry {
  u64 lba;
  u16 sectors;
} __attribute__((packed));

struct file {
  char *name;              // Filename
  int fd;                  // File descriptor
  dev_t dev;               // Master disk device containing the partitions
  u64 lba_offset;          // LBA offset into master disk

  struct lba_entry *lba;   // List of LBA addresses occupied by file
  int lba_entries;         // Number of LBA structure entries in 'lba'
  int lba_total;           // Total number of sectors in file
};

static char *user_device;         // User-specified master disk device
static int user_part;             // User-specified partition number

static char mbr_device[512];      // MBR device name used for error messages

static struct lba_entry lba_end;  // Empty lba_entry (0, 0)

enum mbr_types {
  MBR_INVALID,
  MBR_MSDOS,
  MBR_GPT,
};

/* Master Boot Record */
static const char mbr[]={
#embed "mbr.bin"
};

/* Second Stage Loader */
static const char loader[]={
#embed "loader.bin"
};

/* Define a label block that is only entered on a goto; e.g. LABEL(x) { commands; } */
#define LABEL(x) if(0) x:

/* Macro to write a NUL-padded string (with 2-byte alignment) to the stage2[] buffer */
#define PUT_STRING(p, str) (void)({ \
  u16 _len=strlen(str)+1;           \
  if(p+_len > end)                  \
    goto nomem;                     \
  memcpy(p, str, _len);             \
  p += _len;                        \
  if((uintptr_t)p & 1)              \
    *p++='\0';                      \
})

/* Macro to copy a memory area to the stage2[] buffer */
#define PUT_MEM(p, mem, len) (void)({ \
  if(p+len > end)                     \
    goto nomem;                       \
  memcpy(p, mem, len);                \
  p += len;                           \
})

/* Static Functions */
static bool  load_file(struct file *file, bool kernel);
static dev_t get_containing_device(dev_t dev);
static dev_t get_master_device(dev_t dev, u64 *lba_offset, int *partition);
static bool  get_lba_table(struct file *file);
static int   open_device(dev_t dev, char name[512], int mode);
static bool  extract_setup(struct file *kernel, struct file *setup);
static int   get_mbr_type(char *name, unsigned char *mbr);
static bool  check_partitions(char *name, unsigned char *mbr, u64 loader_lba, u64 size);
static u64   get_partition_offset(const char *name, unsigned char *mbr, int part);
static char  *get_partuuid(const char *filename);


/**** Main Program *******************************************************************************/

// Main program entry.
//
int main(int argc, char *argv[])
{
  FILE *f;
  struct statfs fs;
  struct stat st;
  struct lba_table lba_table;
  struct file kernel={}, initrd={}, setup={};
  align8 char stage2[STAGE2_SZ];
  char *efiboot_paths[]={LIBDIR"/fastboot/efiboot.efi", PREFIX"/etc/efiboot.efi",
                         "/etc/efiboot.efi"};
  char *esp_paths[]={"/boot/efi", "/boot", "/efi"};
  char *end=stage2+STAGE2_SZ, *p, *tmp, *partuuid, *root_dir=NULL, *config_file=NULL;
  char buf[34*512], *r, *r2, *s, *t;
  char *append=strdup(""), *efiboot=NULL, *config_default="/etc/fastboot.conf";
  int i, fd, fd2, ret, size, mbr_type, line=0, verbose=0, no_action=0;
  u64 loader_lba;

  /* Scan command-line arguments */
  while((i=getopt(argc, argv, "d:f:hnp:r:vV?")) != -1) {
    switch(i) {
    case 'd':  /* Disk Device */
      user_device=optarg;
      break;
    case 'f':  /* Configuration File */
      config_file=optarg;
      break;
    case 'n':  /* No Action */
      no_action=1;
      break;
    case 'p':  /* Partition */
      user_part=atoi(optarg);
      if(user_part < 1 || user_part > 128) {
        fprintf(stderr, "%s: Invalid partition number '%s'\n", *argv, optarg);
        return 1;
      }
      break;
    case 'r':  /* Root directory */
      root_dir=optarg;
      break;
    case 'v':  /* Verbose */
      verbose=1;
      break;
    case ':':
      fprintf(stderr, "%s: option requires an argument -- %i\n", *argv, optopt);
      return 1;
    case 'h':
    case '?':
      printf("Usage: %s [options]\n"
             "Options:\n"
             "  -d disk-device  Set device name for writing MBR (for loopback mounts)\n"
             "  -f config-file  Configuration file; default=%s\n"
             "  -n              Do not write any changes to disk\n"
             "  -p partition    Set partition number (for loopback mounts)\n"
             "  -r dir          Use 'dir' as the root directory for file paths\n"
             "  -v              Be verbose\n"
             "  -V              Display version information and exit\n\n",
             *argv, config_default);
      printf("CTI fastboot v%s\n", VERSION);
      return 1;
    case 'V':  /* Display version information */
      printf("CTI fastboot v%s\n", VERSION);
      return 0;
    }
  }

  /* Prefix config filename with root directory */
  if(root_dir && !config_file) {
    /* Update config filename */
    tmp=malloc(strlen(root_dir)+strlen(config_default)+2);
    strcpy(tmp, root_dir);
    for(i=strlen(tmp);i > 0 && tmp[i-1] == '/';i--);
    if(*config_default != '/')
      tmp[i++]='/';
    strcpy(tmp+i, config_default);
    config_file=tmp;
  } else if(!config_file)
    config_file=config_default;

  /* Parse config file */
  if(!(f=fopen(config_file, "r"))) {
    perror(config_file);
    return 1;
  }

  /* Read file line by line */
  while(fgets(buf, sizeof(buf), f)) {
    ++line;

    /* Trim spaces around line */
    for(s=buf+strlen(buf);s > buf && isspace(s[-1]);s--);
    *s='\0';
    for(s=buf;isspace(*s);s++);

    /* Strip # comments (if outside of quotes) */
    for(t=s;*t && *t != '"';t++)
      if(*t == '#') {
        *t='\0';
        break;
      }

    if(!*s)
      continue;  /* Blank line */

    /* Get Option=Value or Option="Value" */
    t=strchrnul(s, '=');
    if(*t)
      *t++='\0';
    while(isspace(*t))
      t++;
    if(*t == '"') {
      /* Strip Quotes */
      r=r2=++t;
      while(*r) {
        if(r[0] == '\\')  /* Escape character */
          r++;
        else if(r[0] == '"')
          break;
        *r2++=*r++;
      }
      *r2='\0';
    } else {
      /* Strip trailing spaces */
      for(r=t+strlen(t);r > t && isspace(r[-1]);r--);
      *r='\0';
    }

    if(!strcasecmp(s, "boot")) {
      if(!*t) {
        fprintf(stderr, "%s: Missing kernel filename on line %d\n", config_file, line);
        return 1;
      }
      free(kernel.name);
      kernel.name=strdup(t);
    } else if(!strcasecmp(s, "disk")) {
      if(!user_device)
        user_device=strdup(t);
    } else if(!strcasecmp(s, "initrd")) {
      free(initrd.name);
      initrd.name=strdup(t);
    } else if(!strcasecmp(s, "append")) {
      free(append);
      append=strdup(t);
    } else if(!strcasecmp(s, "efiboot")) {
      free(efiboot);
      efiboot=strdup(t);
    } else {
      fprintf(stderr, "%s: Unknown keyword '%s' on line %d\n", config_file, s, line);
      return 1;
    }
  }

  fclose(f);

  /* Make sure kernel filename exists */
  if(!kernel.name) {
    fprintf(stderr, "%s: No boot= option specified\n", config_file);
    return 1;
  }

  /* Force partition #1 if user specified option -d without option -p */
  if(user_device && !user_part)
    user_part=1;

  /* Prefix kernel and initrd filenames with root directory */
  if(root_dir) {
    /* Update kernel filename */
    tmp=malloc(strlen(root_dir)+strlen(kernel.name)+2);
    strcpy(tmp, root_dir);
    for(i=strlen(tmp);i > 0 && tmp[i-1] == '/';i--);
    if(*kernel.name != '/')
      tmp[i++]='/';
    strcpy(tmp+i, kernel.name);
    kernel.name=tmp;

    /* Update initrd filename */
    if(initrd.name) {
      tmp=malloc(strlen(root_dir)+strlen(initrd.name)+2);
      strcpy(tmp, root_dir);
      for(i=strlen(tmp);i > 0 && tmp[i-1] == '/';i--);
      if(*initrd.name != '/')
        tmp[i++]='/';
      strcpy(tmp+i, initrd.name);
      initrd.name=tmp;
    }
  }

  /* Load kernel image */
  if(!load_file(&kernel, 1))
    return 1;

  /* Load initrd image (if specified) */
  if(initrd.name) {
    if(!load_file(&initrd, 0))
      return 1;

    /* Verify kernel and initrd exist on the same disk */
    if(kernel.dev != initrd.dev) {
      fprintf(stderr, "%s: Error: initrd file is not on same disk as kernel image\n", initrd.name);
      return 1;
    }
  }

  // Extract the sectors containing the kernel setup area and move them to the
  // 'setup' object. This area gets loaded last by the boot loader.
  if(!extract_setup(&kernel, &setup))
    return 1;

  // Prepend "root=PARTUUID=... rootwait" as long as "root=", "rdinit=", or
  // "noroot" is not specified in the 'append' string.
  if(!((s=strstr(append, "root=")) && (s == append || s[-1] == ' ')) &&
     !((s=strstr(append, "rdinit=")) && (s == append || s[-1] == ' ')) &&
     !((s=strstr(append, "noroot")) && (s == append || s[-1] == ' ') && (!s[6] || s[6] == ' '))) {
    /* Lookup device and partition number for root directory */
    if(!(partuuid=get_partuuid(root_dir ?: "/")))
      return 1;

    /* Prepend new root= option along with "rootwait" */
    tmp=malloc(strlen(append)+61);
    sprintf(tmp, "root=PARTUUID=%s rootwait%s%s", partuuid, *append?" ":"", append);
    free(append);
    append=tmp;
  }


  /**** BIOS Bootloader Install ****/

  /* Read in the current MBR and partition table on the master device */
  if((fd=open_device(kernel.dev, mbr_device, O_RDWR)) == -1)
    return 1;
  if((ret=read(fd, buf, 34*512)) != 34*512) {
    fprintf(stderr, "%s: Error reading Master Boot Record: %s\n", mbr_device,
            (ret == -1)?strerror(errno):"Disk too small");
    return 1;
  }

  /* Determine if we're using a MS-DOS or GPT style partition table */
  if(!(mbr_type=get_mbr_type(mbr_device, buf)))
    return 1;

  /* Fill in our own MBR code */
  memcpy(buf, mbr, 0x1b8);

  /* If we don't know the partition's LBA offset, determine it now */
  if(!kernel.lba_offset && !(kernel.lba_offset=get_partition_offset(mbr_device, buf, user_part)))
    return 1;

  /* Add the LBA offset to each of the entries */
  for(i=0;i < kernel.lba_entries;i++)
    if(kernel.lba[i].lba)
      kernel.lba[i].lba += kernel.lba_offset;
  for(i=0;i < initrd.lba_entries;i++)
    if(initrd.lba[i].lba)
      initrd.lba[i].lba += kernel.lba_offset;
  for(i=0;i < setup.lba_entries;i++)
    if(setup.lba[i].lba)
      setup.lba[i].lba += kernel.lba_offset;

  /* Populate the LBA table header (version 2) */
  lba_table.magic=0xfb86;
  lba_table.version=2;
  lba_table.num_entries=1;
  lba_table.entry[0].ramdisk=initrd.lba_total*512;

  // This label is called by the PUT_STRING() and PUT_MEM() macros if the stage2[] buffer runs out
  // of space.
  LABEL(nomem) {
    printf("%s: Not enough memory to fit LBA table in second-stage boot loader\n", mbr_device);
    return 1;
  }

  /* Populate the second-stage loader executable */
  memset(stage2, 0, sizeof(stage2));
  p=stage2;
  PUT_MEM(p, loader, sizeof(loader));

  /* Skip over the LBA table header for now */
  p += sizeof(lba_table);

  /* Write name of entry 1 */
  lba_table.entry[0].name=LOADER_ADDR+(p-stage2);
  PUT_STRING(p, "linux");

  /* Write LBA information for entry 1 */
  lba_table.entry[0].lba_info=LOADER_ADDR+(p-stage2);
  PUT_MEM(p, kernel.lba, kernel.lba_entries*sizeof(struct lba_entry));
  PUT_MEM(p, &lba_end, sizeof(lba_end));
  PUT_MEM(p, initrd.lba, initrd.lba_entries*sizeof(struct lba_entry));
  PUT_MEM(p, &lba_end, sizeof(lba_end));
  PUT_MEM(p, setup.lba, setup.lba_entries*sizeof(struct lba_entry));
  PUT_MEM(p, &lba_end, sizeof(lba_end));

  /* Write kernel command-line parameters for entry 1 */
  PUT_STRING(p, append);

  /* Determine total size of second-stage loader, including all LBA information */
  size=align(p-stage2, 512);  /* Align up to nearest sector boundary */

  /* Write LBA table header */
  p=stage2+sizeof(loader);
  PUT_MEM(p, &lba_table, sizeof(lba_table));

  // If a GUID Partition Table (GPT) is in use, place second-stage bootloader at LBA 35 instead of
  // LBA 2 (reserve LBA 34 for other use).
  loader_lba=(mbr_type == MBR_GPT)?35:2;

  /* Check that no partitions on disk overlap the bootloader */
  if(!check_partitions(mbr_device, buf, loader_lba, size/512))
    return 1;

  /* Fill in special addresses into the MBR */
  *(u16 *)&buf[0x1a6]=LOADER_ADDR+sizeof(loader);  // Pointer to LBA table
  *(u16 *)&buf[0x1aa]=size/512;                    // Loader size (in sectors)
  *(u64 *)&buf[0x1b0]=loader_lba;                  // LBA start address

  if(verbose) {
    /* Display LBA table mapping */
    printf("Kernel LBA table:\n");
    for(i=0;i < kernel.lba_entries;i++)
      printf("%3d: %qu,%d\n", i, kernel.lba[i].lba, kernel.lba[i].sectors);
    printf("---\n");
    if(initrd.name) {
      printf("Ramdisk LBA table:\n");
      for(i=0;i < initrd.lba_entries;i++)
        printf("%3d: %qu,%d\n", i, initrd.lba[i].lba, initrd.lba[i].sectors);
      printf("---\n");
    }
    printf("Setup area:\n");
    for(i=0;i < setup.lba_entries;i++)
      printf("%3d: %qu,%d\n", i, setup.lba[i].lba, setup.lba[i].sectors);
    printf("---\n");
  }

  if(no_action)
    return 0;

  /* Write new MBR to disk */
  if((ret=pwrite(fd, buf, 512, 0)) != 512) {
    fprintf(stderr, "%s: Error writing Master Boot Record: %s\n", mbr_device,
            (ret == -1)?strerror(errno):"Short write");
    return 1;
  }

  /* Write second stage loader to disk */
  if((ret=pwrite(fd, stage2, size, loader_lba*512)) != size) {
    fprintf(stderr, "%s: Error writing second-stage boot loader: %s\n", mbr_device,
            (ret == -1)?strerror(errno):"Short write");
    return 1;
  }

  /* Flush new data to disk */
  if(fdatasync(fd) == -1) {
    perror(mbr_device);
    return 1;
  }
  close(fd);

  printf("%s: MBR written (loader at LBA %qd-%qd)\n", mbr_device,
         loader_lba, loader_lba+size/512-1);


  /*** EFI Bootloader Install ***/

  /* This section is optional; it is not an error if any of this fails */

  while(!efiboot || strcmp(efiboot, "none")) {
    /* Locate efiboot.efi */
    for(i=0;i < NELEM(efiboot_paths);i++) {
      if((fd=open(efiboot_paths[i], O_RDONLY|O_NOCTTY)) != -1)
        break;
      if(!efiboot || errno == ENOENT)
        continue;
      perror(efiboot_paths[i]);
      return 1;
    }
    if(i == NELEM(efiboot_paths)) {
      /* No efiboot.efi available */
      if(efiboot) {
        perror(efiboot_paths[0]);
        return 1;
      }
      break;
    }

    /* Get the size of efiboot.efi */
    if(fstat(fd, &st) == -1) {
      if(efiboot) {
        perror(efiboot_paths[i]);
        return 1;
      }
      close(fd);
      break;
    }

    /* Locate EFI/BOOT on the ESP partition */
    if(efiboot)
      strcpy(buf, efiboot);
    else {
      for(i=0;i < NELEM(esp_paths);i++) {
        sprintf(buf, "%s/EFI/BOOT", esp_paths[i]);
        if(access(buf, F_OK) != -1)
          break;
      }
      if(i == NELEM(esp_paths)) {
        close(fd);
        break;
      }
    }
        
    /* Verify it is on a FAT/VFAT filesystem */
    if(statfs(buf, &fs) == -1) {
      if(efiboot) {
        perror(buf);
        return 1;
      }
      close(fd);
      break;
    }
    if(fs.f_type != MSDOS_SUPER_MAGIC) {
      if(efiboot) {
        fprintf(stderr, "%s: Not a FAT filesystem\n", buf);
        return 1;
      }
      close(fd);
      break;
    }

    /* Copy the file */
    strcat(buf, "/BOOTX64.EFI");
    if((fd2=open(buf, O_WRONLY|O_CREAT|O_TRUNC|O_NOCTTY, 0644)) != -1) {
      if((ret=sendfile(fd2, fd, NULL, st.st_size)) != st.st_size) {
        fprintf(stderr, "%s: Error writing EFI loader: %s\n", buf,
                (ret == -1)?strerror(errno):"Short write");
        return 1;
      }

      /* Flush new data to disk */
      if(fdatasync(fd2) == -1) {
        perror(buf);
        return 1;
      }
      close(fd2);

      printf("%s: EFI loader written\n", buf);
    }

    close(fd);
    break;
  }

  return 0;
}


/**** File Routines ******************************************************************************/

// Load information about a kernel or initrd file into the 'file' structure. Set 'is_kernel' to 1
// to do additional verification that this is a Linux Kernel image.
//
static bool load_file(struct file *file, bool is_kernel)
{
  struct stat statbuf;

  /* Open file */
  if((file->fd=open(file->name, O_RDONLY|O_NOCTTY)) == -1) {
    perror(file->name);
    return 0;
  }

  /* Check that this is a normal file */
  fstat(file->fd, &statbuf);
  if(!S_ISREG(statbuf.st_mode)) {
    fprintf(stderr, "%s: Not a regular file\n", file->name);
    return 0;
  }
  
  if(is_kernel) {
    /* Check that this a Linux Kernel image */
    if(statbuf.st_size < 512) {
      fprintf(stderr, "%s: Not a Linux Kernel\n", file->name);
      return 0;
    }
  }

  /* Get the parent disk device (major,minor) and LBA offset for this file */
  if(!(file->dev=get_master_device(statbuf.st_dev, &file->lba_offset, NULL))) {
    /* Complain if we failed and the user did not specify a master disk */
    if(!user_device) {
      fprintf(stderr, "%s: Error: I don't know what disk image to use for major,minor: %d,%d\n",
              file->name, (int)MAJOR(statbuf.st_dev), (int)MINOR(statbuf.st_dev));
      fprintf(stderr, "Please use the \"-d disk-device\" and \"-p partition\" options.\n");
      return 0;
    }

    file->lba_offset=0;
  }

  /* Get a list of sectors that the file occupies on disk */
  if(!get_lba_table(file))
    return 0;

  return 1;
}

// Determine the containing device major,minor for partition 'dev'. This is required for
// filesystems on a device-mapper.
//
// Returns 0 if no device is found.
//
static dev_t get_containing_device(dev_t dev)
{
  DIR *d;
  struct dirent *entry;
  char buf[512], *s;
  int fd, len;

  sprintf(buf, "/sys/dev/block/%d:%d/slaves", (int)MAJOR(dev), (int)MINOR(dev));
  if(!(d=opendir(buf)))
    return 0;
  while((entry=readdir(d)))
    if(entry->d_name[0] != '.')
      break;
  if(!entry) {
    closedir(d);
    return 0;
  }

  /* Read the major/minor device of the containing node */
  sprintf(buf, "/sys/class/block/%s/dev", entry->d_name);
  closedir(d);
  if((fd=open(buf, O_RDONLY|O_NOCTTY)) == -1)
    return 0;
  if((len=read(fd, buf, sizeof(buf)-1)) == -1) {
    close(fd);
    return 0;
  }
  close(fd);
  buf[len]='\0';

  /* Parse major:minor string */
  if(!(s=strchr(buf, ':')))
    return 0;
  *s++='\0';

  return MKDEV(atoi(buf), atoi(s));
}

// Lookup the master device major,minor that contains partition 'dev'. This is required for writing
// the MBR and map file to the first sector of the disk.
//
// Return the partition number in 'partition'. Also return the LBA sector offset of this partition
// from the beginning of the disk in 'lba_offset'.
//
// Returns 0 if no device is found.
//
static dev_t get_master_device(dev_t dev, u64 *lba_offset, int *partition)
{
  char buf[512], *s;
  int fd, len;

  /* Verify this is a hard disk partition and read the partition number */
  sprintf(buf, "/sys/dev/block/%d:%d/partition", (int)MAJOR(dev), (int)MINOR(dev));
  if((fd=open(buf, O_RDONLY|O_NOCTTY)) == -1)
    return 0;
  if((len=read(fd, buf, sizeof(buf)-1)) == -1) {
    close(fd);
    return 0;
  }
  close(fd);
  buf[len]='\0';
  if(partition)
    *partition=atoi(buf);

  /* Read the sector offset */
  sprintf(buf, "/sys/dev/block/%d:%d/start", (int)MAJOR(dev), (int)MINOR(dev));
  if((fd=open(buf, O_RDONLY|O_NOCTTY)) == -1)
    return 0;
  if((len=read(fd, buf, sizeof(buf)-1)) == -1) {
    close(fd);
    return 0;
  }
  close(fd);
  buf[len]='\0';
  if(lba_offset)
    *lba_offset=atoll(buf);

  /* Read the major/minor device of its parent node */
  sprintf(buf, "/sys/dev/block/%d:%d/../dev", (int)MAJOR(dev), (int)MINOR(dev));
  if((fd=open(buf, O_RDONLY|O_NOCTTY)) == -1)
    return 0;
  if((len=read(fd, buf, sizeof(buf)-1)) == -1) {
    close(fd);
    return 0;
  }
  close(fd);
  buf[len]='\0';

  /* Parse major:minor string */
  if(!(s=strchr(buf, ':')))
    return 0;
  *s++='\0';

  return MKDEV(atoi(buf), atoi(s));
}

// Open a device FD given major,minor device specification 'dev'. If the user specified a
// 'user_device', then open that path instead.
//
static int open_device(dev_t dev, char name[512], int mode)
{
  char buf[512], link[512], *s;
  int fd, len;

  if(!dev) {
    /* The user specified what disk device to use for the MBR */
    if((fd=open(user_device, mode|O_NOCTTY)) == -1) {
      perror(user_device);
      return -1;
    }
    snprintf(name, 512, "%s", user_device);
    return fd;
  }

  /* Create temporary device node */
  sprintf(buf, "/dev/device %d,%d", (int)MAJOR(dev), (int)MINOR(dev));
  unlink(buf);
  if(mknod(buf, 0600|S_IFBLK, dev) == -1) {
    fprintf(stderr, "Unable to mknod \"%s\": %s\n", buf, strerror(errno));
    return -1;
  }

  /* Open device */
  if((fd=open(buf, mode)) == -1) {
    fprintf(stderr, "Unable to open device %d,%d: %s\n", (int)MAJOR(dev), (int)MINOR(dev),
            strerror(errno));
    unlink(buf);
    return -1;
  }

  /* Remove device node from disk */
  unlink(buf);

  /* Extract internal kernel name for device */
  sprintf(buf, "/sys/dev/block/%d:%d", (int)MAJOR(dev), (int)MINOR(dev));
  if((len=readlink(buf, link, sizeof(link)-1)) != -1) {
    link[len]='\0';
    if((s=strrchr(link, '/')) && s[1]) {
      snprintf(name, 512, "/dev/%s", s+1);
      return fd;
    }
  }

  sprintf(name, "device %d,%d", (int)MAJOR(dev), (int)MINOR(dev));
  return fd;
}

// Determine the list of logical block addresses (512-byte sectors) that are in use by the file.
// Each LBA is referenced to the beginning of its own device space (and not the master disk).
//
static bool get_lba_table(struct file *file)
{
  align8 char buf[sizeof(struct fiemap)+1024*sizeof(struct fiemap_extent)];
  struct fiemap *fiemap=(void *)buf;
  struct statfs fsbuf;
  struct stat statbuf;
  struct lba_entry *lba=NULL;
  u64 addr, cursor, bytes, size, blocks;
  u32 i, block, count=0, next=0;
  int sectors_per_block, max_entry, num_entries=0;

  /* If we're on a ReiserFS filesystem, undo any tail packing on the file */
  fstatfs(file->fd, &fsbuf);
  if(fsbuf.f_type == 0x52654973 ||  // ReiserFS Magic
     fsbuf.f_type == 0x52345362) {  // ReiserFS4 Magic
    if(ioctl(file->fd, _IOW(0xCD, 1, long), 1) == -1) {
      fprintf(stderr, "%s: Unable to unpack ReiserFS file: %s\n", file->name,
              strerror(errno));
      return 0;
    }
  }

  /* Obtain a list of LBA addresses for every sector the file belongs to */
  fstat(file->fd, &statbuf);
  sectors_per_block=statbuf.st_blksize/512;
  max_entry=(65536-sectors_per_block)*512;

  /* Use FIEMAP to get a list of extents for this file */
  fiemap->fm_start=0;
  fiemap->fm_length=statbuf.st_size;
  fiemap->fm_flags=FIEMAP_FLAG_SYNC;  /* Write any pending data to disk */
  fiemap->fm_mapped_extents=0;
  fiemap->fm_extent_count=1024;
  fiemap->fm_reserved=0;
  if(!ioctl(file->fd, FS_IOC_FIEMAP, &buf)) {
    if(!fiemap->fm_mapped_extents) {
      fprintf(stderr, "%s: File is empty\n", file->name);
      return 0;
    }
    for(i=0,cursor=0;i < fiemap->fm_mapped_extents;i++) {
      /* Add a file hole to our list of LBA addresses as block 0 */
      while(cursor < fiemap->fm_extents[i].fe_logical) {
        size=align(min(fiemap->fm_extents[i].fe_logical-cursor, max_entry), 512);

        /* Grow our list of entries */
        if(!(num_entries & 15))
          lba=realloc(lba, sizeof(*lba)*(num_entries+16));
        lba[num_entries].lba=0;
        lba[num_entries].sectors=size/512;
        num_entries++;
        count += size/512;
        cursor += size;
      }

      /* Validate extent */
      if(fiemap->fm_extents[i].fe_flags & (FIEMAP_EXTENT_UNKNOWN|FIEMAP_EXTENT_UNWRITTEN)) {
        fprintf(stderr, "%s: File contains unwritten data\n", file->name);
        goto error;
      }
      if(fiemap->fm_extents[i].fe_flags & FIEMAP_EXTENT_ENCODED) {
        fprintf(stderr, "%s: File is encrypted on disk\n", file->name);
        goto error;
      }
      if(fiemap->fm_extents[i].fe_flags & FIEMAP_EXTENT_NOT_ALIGNED) {
        fprintf(stderr, "%s: File data is not block-aligned on disk\n", file->name);
        goto error;
      }

      /* Add extent to our list of LBA addresses */
      for(bytes=0;bytes < fiemap->fm_extents[i].fe_length;bytes += size) {
        size=align(min(fiemap->fm_extents[i].fe_length-bytes, max_entry), 512);

        /* Grow our list of entries */
        if(!(num_entries & 15))
          lba=realloc(lba, sizeof(*lba)*(num_entries+16));
        addr=(fiemap->fm_extents[i].fe_physical+bytes)/512;
        lba[num_entries].lba=addr;
        lba[num_entries].sectors=size/512;
        num_entries++;
        count += size/512;
      }

      cursor += fiemap->fm_extents[i].fe_length;

      /* Stop if this is the last extent */
      if(fiemap->fm_extents[i].fe_flags & FIEMAP_EXTENT_LAST)
        break;
    }
    if(i == fiemap->fm_mapped_extents) {
      fprintf(stderr, "%s: File too fragmented\n", file->name);
      goto error;
    }

  } else {
    /* FIEMAP did not work on this filesystem */

    /* Ensure that all pending writes for this file are flushed to disk */
    fdatasync(file->fd);

    // Use FIBMAP to lookup the LBA of each block in the file one by one.
    // Note: FIBMAP can set 'block' to 0 if the file contains holes.
    blocks=align(statbuf.st_size, statbuf.st_blksize)/statbuf.st_blksize;
    for(i=0;i < blocks;i++) {
      block=i;
      if(ioctl(file->fd, FIBMAP, &block) == -1) {
        fprintf(stderr, "%s: FIBMAP failed: %s\n", file->name, strerror(errno));
        goto error;
      }

      /* Grow our list of entries if the blocks on disk are not consecutive */
      if(!num_entries || block != next || lba[num_entries-1].sectors >= 65536-sectors_per_block) {
        if(!(num_entries & 15))
          lba=realloc(lba, sizeof(*lba)*(num_entries+16));
        addr=(u64)block*sectors_per_block;
        lba[num_entries].lba=addr;
        lba[num_entries].sectors=0;
        num_entries++;
      }
      lba[num_entries-1].sectors += sectors_per_block;
      next=block?(block+1):0;
      count += sectors_per_block;
    }
  }

  /* Store list of LBA addresses */
  file->lba=lba;
  file->lba_entries=num_entries;
  file->lba_total=count;

  return 1;

error:

  free(lba);
  return 0;
}

// This routine looks at the Linux Kernel header to read the size of the setup code (in sectors).
// It will then remove that consecutive number of sectors from the front of the 'kernel' file
// mapping and add them to the 'setup' file mapping.
//
// This allows the bootloader to separately load the kernel code at the 1MB memory area and the
// setup code in low memory.
//
static bool extract_setup(struct file *kernel, struct file *setup)
{
  struct lba_entry *new_lba=NULL;
  unsigned char buf[512];
  int i, count, num_entries=0;
  u32 next=0;

  /* Read in the kernel boot record */
  if(read(kernel->fd, buf, 512) != 512) {
    perror(kernel->name);
    return 0;
  }

  /* Get a count of the number of sectors contained in the setup area */
  count=(buf[0x1f1] ?: 4)+1;
  if(count >= kernel->lba_total) {
    fprintf(stderr, "%s: Corrupt Linux Kernel image\n", kernel->name);
    return 0;
  }

  /* Remove these sectors from the LBA list from 'kernel' and add to 'setup' */
  for(i=0;i < count;i++) {
    if(!num_entries || kernel->lba->lba != next) {
      if(!(num_entries & 15))
        new_lba=realloc(new_lba, sizeof(*new_lba)*(num_entries+16));
      new_lba[num_entries].lba=kernel->lba->lba;
      new_lba[num_entries].sectors=0;
      num_entries++;
    }
    new_lba[num_entries-1].sectors++;
    next=kernel->lba->lba+1;
    kernel->lba->lba++;
    kernel->lba_total--;

    if(!--kernel->lba->sectors) {
      kernel->lba_entries--;
      memmove(kernel->lba, kernel->lba+1,
              kernel->lba_entries*sizeof(*kernel->lba));
    }
  }

  /* Store new setup LBA addresses */
  setup->lba=new_lba;
  setup->lba_entries=num_entries;
  setup->lba_total=count;

  return 1;
}

// Check that the disk has a valid master boot record, and determine if it's using a MS-DOS or GPT
// partition table.
//
// Returns MBR_INVALID if the MBR is invalid, MBR_MSDOS if MS-DOS partitioning is in use, or
// MBR_GPT if GPT partitioning is in use.
//
static int get_mbr_type(char *name, unsigned char *mbr)
{
  bool gpt_in_use=0;
  int i;

  /* Look for a boot signature */
  if(*(u16 *)&mbr[0x1fe] != 0xaa55) {
    fprintf(stderr, "%s: Error: MBR is missing boot signature\n", name);
    return MBR_INVALID;
  }

  /* Check if a GPT partition is in use */
  for(i=0;i < 4;i++)
    if(mbr[0x1c2+i*0x10] == 0xee) {
      gpt_in_use=1;
      break;
    }

  if(!gpt_in_use)
    return MBR_MSDOS;  /* MS-DOS partitioning in use */

  /* Check for a valid GPT header */
  if(memcmp(&mbr[0x200], "EFI PART", 8) ||
     *(u64 *)&mbr[0x248] != 2 ||
     *(u32 *)&mbr[0x250] != 128 ||
     *(u32 *)&mbr[0x254] != 128) {
    fprintf(stderr, "%s: Error: Unsupported GPT partition header\n", name);
    return MBR_INVALID;
  }

  return MBR_GPT;  /* GPT partitioning in use */
}

// Check if any partitions will overlap the bootloader we're going to write at
// sector 'loader_lba' size 'size'.
//
// Returns 1 if no overlap will occur (successful check), or 0 on error.
//
static bool check_partitions(char *name, unsigned char *mbr,
                             u64 loader_lba, u64 size)
{
  u64 start, end;
  bool gpt_in_use=0;
  int i;

  /* Check MBR partitions for overlap */
  for(i=0;i < 4;i++) {
    if(mbr[0x1c2+i*0x10] == 0xee) {
      gpt_in_use=1;
      continue;
    }

    start=*(u32 *)&mbr[0x1c6+(i*0x10)];
    end=start + *(u32 *)&mbr[0x1ca+(i*0x10)] - 1;
    if(start && end >= start &&
       ((loader_lba >= start && loader_lba <= end) || 
        (loader_lba+size-1 >= start && loader_lba+size-1 <= end) ||
        (loader_lba < start && loader_lba+size-1 > end))) {
      fprintf(stderr, "%s: Error: MBR partition %d overlaps with the bootloader\n", name, i+1);
      return 0;
    }
  }

  if(!gpt_in_use)
    return 1;  /* No MBR partitions overlap */

  /* Check GPT partitions for overlap */
  for(i=0;i < 128;i++) {
    start=*(u64 *)&mbr[0x420+(i*0x80)];
    end=*(u64 *)&mbr[0x428+(i*0x80)];
    if(start && end >= start &&
       ((loader_lba >= start && loader_lba <= end) || 
        (loader_lba+size-1 >= start && loader_lba+size-1 <= end) ||
        (loader_lba < start && loader_lba+size-1 > end))) {
      fprintf(stderr, "%s: Error: GPT partition %d overlaps with the bootloader\n", name, i+1);
      return 0;
    }
  }

  return 1;  /* All is well */
}

// Determine the sector offset of the start of partition number 'part' in the MBR. Returns 0 on
// error.
//
static u64 get_partition_offset(const char *name, unsigned char *mbr, int part)
{
  u64 sector;
  bool gpt_in_use=0;
  int i;

  /* Check if a GPT partition is in use */
  for(i=0;i < 4;i++)
    if(mbr[0x1c2+i*0x10] == 0xee) {
      gpt_in_use=1;
      break;
    }

  if(gpt_in_use) {
    if(!(sector=*(u64 *)&mbr[0x420+((part-1)*0x80)]))
      fprintf(stderr, "%s: Error: Partition %d does not exist\n", name, part);
    return sector;
  }

  if(part > 4) {
    fprintf(stderr, "%s: Error: Extended partitions are not supported\n", name);
    return 0;
  }

  if(!(sector=*(u32 *)&mbr[0x1c6+((part-1)*0x10)]))
    fprintf(stderr, "%s: Error: Partition %d does not exist\n", name, part);
  return sector;
}

// Lookup a partition UUID for the partition where 'filename' resides on disk. This returns a
// string in format 00112233-4455-6677-8899-AABBCCDDEEFF if the disk uses GPT formatting, or
// SSSSSSSS-PP if the disk uses MBR formatting.
//
// Returns NULL on error.
//
static char *get_partuuid(const char *filename)
{
  static char uuid[40];

  struct stat statbuf;
  unsigned char mbr[34*512];
  int fd, ret, part, mbr_type;
  dev_t dev;

  /* Get the file's device */
  if(stat(filename, &statbuf)) {
    perror(filename);
    return NULL;
  }

  if(user_device) {
    dev=0;
    part=user_part;
  } else {
    /* Get the parent disk device (major,minor) and partition number that this file resides on */
    if(!(dev=get_master_device(statbuf.st_dev, NULL, &part))) {
      /* Try again using its containing device, if it exists */
      if(!(statbuf.st_dev=get_containing_device(statbuf.st_dev)) ||
         !(dev=get_master_device(statbuf.st_dev, NULL, &part))) {
        fprintf(stderr, "%s: Unable to determine the root disk device\n", filename);
        fprintf(stderr, "Please use the \"-d disk-device\" and \"-p partition\" options.\n");
        return NULL;
      }
    }
  }

  /* Read in the current MBR and partition table on the master device */
  if((fd=open_device(dev, mbr_device, O_RDONLY)) == -1)
    return NULL;
  if((ret=read(fd, mbr, 34*512)) != 34*512) {
    fprintf(stderr, "%s: Error reading Master Boot Record: %s\n", mbr_device,
            (ret == -1)?strerror(errno):"Disk too small");
    close(fd);
    return NULL;
  }
  close(fd);

  /* Determine if we're using a MS-DOS or GPT style partition table */
  if(!(mbr_type=get_mbr_type(mbr_device, mbr)))
    return NULL;

  if(mbr_type == MBR_MSDOS)
    sprintf(uuid, "%08X-%02X", *(u32 *)&mbr[0x1b8], part);
  else  // GPT
    sprintf(uuid, "%08X-%04X-%04X-%04X-%04X%08X",
            *(u32 *)&mbr[0x410+((part-1)*0x80)],
            *(u16 *)&mbr[0x414+((part-1)*0x80)],
            *(u16 *)&mbr[0x416+((part-1)*0x80)],
            __builtin_bswap16(*(u16 *)&mbr[0x418+((part-1)*0x80)]),
            __builtin_bswap16(*(u16 *)&mbr[0x41a+((part-1)*0x80)]),
            __builtin_bswap32(*(u32 *)&mbr[0x41c+((part-1)*0x80)]));

  return uuid;
}
