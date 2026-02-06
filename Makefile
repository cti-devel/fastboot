CC = gcc
CFLAGS ?= -O2
LDFLAGS ?=
ASFLAGS = -m32

PREFIX ?= /usr/local
DESTDIR ?=
LIBDIR ?= $(PREFIX)/lib
BUILD_EFI ?= 0

EXTRA = -Wall -Wno-pointer-sign -DPREFIX="\"$(PREFIX)\"" -DLIBDIR="\"$(LIBDIR)\""
CFLAGS += $(EXTRA)
LDFLAGS += $(EXTRA)

DEPS=Makefile

.PRECIOUS: %.out

%.o: $(DEPS)

%.bin: %.out %.lds $(DEPS)
	objcopy -O binary $< $@

%.out: %.o $(DEPS)
	$(CC) -m32 -o $@ $< -nostartfiles -nostdlib -no-pie -Wl,-T$*.lds
	size $@


all: fastboot
ifeq ($(BUILD_EFI),1)
all: efiboot/efiboot.efi
endif

install: all
	install -D -m755 fastboot $(DESTDIR)$(PREFIX)/bin/fastboot
ifeq ($(BUILD_EFI),1)
	install -D -m644 efiboot/efiboot.efi $(DESTDIR)$(LIBDIR)/fastboot/efiboot.efi
else
	install -D -m644 efiboot/efiboot.efi.prebuilt $(DESTDIR)$(LIBDIR)/fastboot/efiboot.efi
endif

clean:
	rm -f *.o *.out *.bin fastboot
	$(MAKE) -C efiboot clean


fastboot.o: mbr.bin loader.bin

efiboot/efiboot.efi:
	$(MAKE) -C efiboot
