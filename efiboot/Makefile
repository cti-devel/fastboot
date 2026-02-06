ARCH=x86_64
EFIINC=/usr/include/efi
LIB=/usr/lib64
EFILIB=/usr/lib64

EFI_INCS=-I$(EFIINC) -I$(EFIINC)/$(ARCH) -I$(EFIINC)/protocol
EFI_CRT_OBJS=$(EFILIB)/crt0-efi-$(ARCH).o
EFI_LDS=$(EFILIB)/elf_$(ARCH)_efi.lds

CC=gcc
CFLAGS=-O3 -Wall -fno-stack-protector -fpic -fshort-wchar -mno-red-zone $(EFI_INCS)
LDFLAGS=-nostdlib -znocombreloc -T$(EFI_LDS) -shared -Bsymbolic -L$(EFILIB) -L$(LIB) \
        $(EFI_CRT_OBJS)

ifeq ($(ARCH),x86_64)
  CFLAGS += -DGNU_EFI_USE_MS_ABI
endif

OBJS=efiboot.o


all: efiboot.efi

efiboot.so: $(OBJS)
	$(LD) $(LDFLAGS) $(OBJS) -o $@ -lefi -lgnuefi

clean:
	rm -f *.o *.so *.efi


%.efi: %.so
	objcopy -j .text -j .sdata -j .data -j .rodata -j .dynamic -j .dynsym -j .rel -j .rela \
	-j ".rel.*" -j ".rela.*" -j .reloc --target=efi-app-$(ARCH) $^ $@

*.o: Makefile
