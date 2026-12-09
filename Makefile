CC      = gcc
AS      = nasm
LD      = ld

CFLAGS  = -Wall -Wextra -std=c11 -ffreestanding -fno-stack-protector \
          -fno-pic -fno-pie -mno-red-zone -mcmodel=kernel -O2 -m64 \
          -fno-asynchronous-unwind-tables -mgeneral-regs-only -MMD -MP
ASFLAGS = -f elf64
LDFLAGS = -nostdlib -static --build-id=none -z noexecstack -T linker.ld

OBJS = obj/boot.o obj/isr.o obj/term.o obj/idt.o obj/timer.o \
       obj/kb.o obj/shell.o obj/initrd.o obj/dev.o obj/panic.o \
       obj/mm.o obj/heap.o obj/font.o obj/gfx.o obj/mouse.o \
       obj/wm.o obj/apps.o obj/ramfs.o obj/files.o obj/path.o obj/js.o obj/ext.o obj/browser.o \
       obj/fsops.o obj/fileicon.o obj/exview.o obj/explorer.o obj/web.o obj/r3d.o obj/hop3d.o obj/boardmgr.o obj/bsod.o obj/pci.o obj/nic.o obj/e1000.o obj/rtl8139.o obj/rtl8169.o obj/net.o obj/tcp.o \
       obj/getspgk.o obj/http.o obj/news.o obj/desktop.o obj/kmain.o obj/ata.o obj/tar.o obj/store.o \
       obj/png.o obj/paint.o obj/kupdate.o obj/part.o obj/dns.o obj/internet.o obj/settings.o obj/marks.o obj/vram.o obj/curie.o \
       obj/menu.o obj/music.o obj/dlapp.o obj/updapp.o obj/appbar.o \
       obj/gpu.o obj/nv.o obj/codeapp.o \
       obj/logo.o obj/taskbar.o obj/icons.o obj/rtc.o obj/splash.o \
       obj/sha256.o obj/aes.o obj/rand.o obj/safecrypt.o obj/filesafe.o obj/pcsafe.o obj/skyhop.o obj/wallpaper.o obj/ctxmenu.o obj/shot.o obj/toast.o \
       obj/cpu.o obj/vm.o obj/proc.o obj/sys.o obj/ansi.o obj/sock.o

all: openos.iso

obj/boot.o: boot/boot.asm | obj
	$(AS) $(ASFLAGS) -o $@ $<

obj/isr.o: kernel/isr.asm | obj
	$(AS) $(ASFLAGS) -o $@ $<

obj/%.o: kernel/%.c kernel/version.h | obj
	$(CC) $(CFLAGS) -c -o $@ $<

obj:
	mkdir -p obj

# every object also depends on the headers it includes (2.2: a struct grew
# in a header and an old object kept the old size -- heap corruption)
-include $(wildcard obj/*.d)

# ring-3 programs (2.2): user/*.c -> initrd/bin/<name>, static ELF at
# 0x400000 talking Linux system calls (they run on Linux too)
USER_SRCS := $(filter-out user/vx.c,$(wildcard user/*.c))
USER_BINS := $(patsubst user/%.c,initrd/bin/%,$(USER_SRCS))
USER_CFLAGS = -static -nostdlib -fno-pie -no-pie -ffreestanding               -fno-stack-protector -O2 -Wall -Wextra -std=c11 -Iuser -s -Wa,--noexecstack -Wl,-z,noexecstack

initrd/bin/%: user/%.c user/vx.c user/vx.h user/crt0.S
	mkdir -p initrd/bin
	$(CC) $(USER_CFLAGS) -o $@ user/crt0.S user/vx.c $<

user: $(USER_BINS)
.PHONY: user

# PCsafe's rules: fingerprints of every official program (base system +
# the official package server), rebuilt whenever one of them changes
PROGRAM_FILES := $(shell find initrd packages extras -type f 2>/dev/null) $(USER_BINS)

kernel/pcsafe_rules.h: tools/mkrules.py $(PROGRAM_FILES)
	python3 tools/mkrules.py $@ initrd packages $(wildcard extras)

obj/pcsafe.o: kernel/pcsafe_rules.h

kernel.bin: $(OBJS) linker.ld
	$(LD) $(LDFLAGS) -o kernel.bin $(OBJS)
	grub-file --is-x86-multiboot2 kernel.bin

iso_root/boot/grub/grub.cfg: grub/grub.cfg kernel.bin initrd.tar
	mkdir -p iso_root/boot/grub
	cp grub/grub.cfg iso_root/boot/grub/grub.cfg
	cp kernel.bin iso_root/boot/kernel.bin
	cp initrd.tar iso_root/boot/initrd.tar

INITRD_FILES := $(shell find initrd -type f)

initrd.tar: $(INITRD_FILES)
	tar -cf initrd.tar -C initrd .

openos.iso: kernel.bin iso_root/boot/grub/grub.cfg
	grub-mkrescue -o openos.iso iso_root

# --- OpenBIOS: our own bootloader, no GRUB ---------------------------------

kernel.flat: kernel.bin
	objcopy -O binary kernel.bin kernel.flat

bios/mbr.bin: bios/mbr.asm bios/layout.inc
	$(AS) -f bin -I bios/ -o $@ bios/mbr.asm

bios/stage2.bin: bios/stage2.asm bios/layout.inc kernel.flat
	$(AS) -f bin -I bios/ -o $@ bios/stage2.asm \
	    -D ENTRY_OFF=$(shell printf '%d' $$(( $$(nm kernel.bin | awk '/ T _start$$/ {print "0x"$$1}') - 0x100000 ))) \
	    -D KERNEL_SECTORS=$(shell echo $$(( ($$(stat -c%s kernel.flat) + 511) / 512 ))) \
	    -D BSS_END_OFF=$(shell printf '%d' $$(( $$(nm kernel.bin | awk '/ B __kernel_end$$/ {print "0x"$$1}') - 0x100000 )))

bios/other.bin: bios/other.asm
	$(AS) -f bin -I bios/ -o $@ bios/other.asm

# the DR1 seed: every initrd/ file pre-packed as the on-disk store, so
# OpenOS boots with its whole filesystem on DR1 (no initramfs in the boot)
store-seed.img: tools/mkstore.py $(INITRD_FILES) $(USER_BINS)
	python3 tools/mkstore.py initrd store-seed.img

# publish the current kernel to the spgk server as its own version dir
# (packages/kernel/v<version>/). Unstable until you promote it:
#   make publish-stable   (writes packages/kernel/stable from version.h)
publish-kernel: kernel.flat
	$(eval VER := $(shell sed -n 's/^#define OS_VERSION *"\(.*\)"/\1/p' kernel/version.h))
	mkdir -p packages/kernel/v$(VER)
	cp kernel.flat packages/kernel/v$(VER)/kernel.flat
	printf 'version=%s\nsize=%s\nentry=%s\nbss=%s\n' \
	    $(VER) \
	    $$(stat -c%s kernel.flat) \
	    $$(printf '%d' $$(( $$(nm kernel.bin | awk '/ T _start$$/ {print "0x"$$1}') - 0x100000 ))) \
	    $$(printf '%d' $$(( $$(nm kernel.bin | awk '/ B __kernel_end$$/ {print "0x"$$1}') - 0x100000 ))) \
	    > packages/kernel/v$(VER)/manifest.txt
	@echo "published kernel $(VER) to packages/kernel/v$(VER)/"
	@if [ ! -f packages/kernel/stable ]; then \
	    echo $(VER) > packages/kernel/stable; \
	    echo "no stable was set -- $(VER) is now the stable channel"; \
	fi

publish-stable: kernel.flat
	$(eval VER := $(shell sed -n 's/^#define OS_VERSION *"\(.*\)"/\1/p' kernel/version.h))
	@grep -qx "$(VER)" packages/kernel/stable 2>/dev/null || echo $(VER) >> packages/kernel/stable
	@echo "stable channel now serves $(VER)"

# dual-boot boot image: real partition table, fake-other-OS partition,
# OpenOS partition (type 0x7F) holding stage2 + kernel slot A + store seed
openos.img: bios/mbr.bin bios/stage2.bin bios/other.bin kernel.flat store-seed.img tools/mkdisk.py
	python3 tools/mkdisk.py boot openos.img bios/mbr.bin bios/stage2.bin \
	    bios/other.bin kernel.flat store-seed.img
	test $$(stat -c%s kernel.flat) -le $$(( 1024 * 1024 ))

# the store drive: created ONCE (seeded from the same files as the boot
# image), then left alone forever -- `make` must never wipe saved files.
# An old unpartitioned store.img gets migrated in place (saved files keep
# working; only the partition table wrapper is added).
store.img: store-seed.img tools/mkdisk.py
	@if [ -f store.img ]; then \
	    python3 tools/mkdisk.py migrate store.img && \
	      echo "store.img: migrated to the partitioned layout (if it was old-style)"; \
	else \
	    python3 tools/mkdisk.py store store.img store-seed.img && \
	      echo "store.img: created + seeded (saved files live here now)"; \
	fi

imgrun: openos.img store.img
	qemu-system-x86_64 -drive file=openos.img,format=raw,if=ide,index=0,media=disk \
	    -drive file=store.img,format=raw,if=ide,index=1,media=disk

imgheadless: openos.img store.img
	qemu-system-x86_64 -drive file=openos.img,format=raw,if=ide,index=0,media=disk \
	    -drive file=store.img,format=raw,if=ide,index=1,media=disk \
	    -display none -no-reboot -serial stdio

# the real thing: boot OUR bootloader, no GRUB anywhere
run: openos.img store.img
	qemu-system-x86_64 -drive file=openos.img,format=raw,if=ide,index=0,media=disk \
	    -drive file=store.img,format=raw,if=ide,index=1,media=disk

# GRUB fallback for comparison
isorun: openos.iso
	qemu-system-x86_64 -cdrom openos.iso

# GRUB iso with the persistent store drive attached (slave here, since the
# CD is not an IDE disk; the kernel finds the store on whichever disk has it)
runstore: openos.iso store.img
	qemu-system-x86_64 -cdrom openos.iso -hda store.img

headless: openos.iso
	qemu-system-x86_64 -cdrom openos.iso -display none -serial stdio -no-reboot

clean:
	rm -rf obj iso_root kernel.bin openos.iso openos.img kernel.flat bios/*.bin

.PHONY: all run headless clean imgrun imgheadless isorun
