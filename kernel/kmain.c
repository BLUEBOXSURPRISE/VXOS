#include "term.h"
#include "idt.h"
#include "timer.h"
#include "initrd.h"
#include "mm.h"
#include "heap.h"
#include "gfx.h"
#include "mouse.h"
#include "ramfs.h"
#include "desktop.h"
#include "ata.h"
#include "store.h"
#include "fsops.h"
#include "cpu.h"
#include "proc.h"
#include "part.h"
#include "kupdate.h"
#include "gpu.h"
#include "vram.h"
#include "version.h"
#include "splash.h"
#include "pcsafe.h"

#define MB2_BOOT_MAGIC 0x36D76289

void kmain(unsigned long magic, unsigned long addr)
{
    // parse the firmware handoff FIRST -- the console needs to know
    // whether a framebuffer exists before it picks its backend
    if (magic == MB2_BOOT_MAGIC) {
        initrd_init(addr);              // IR2: find the initramfs
        mm_init(addr);                  // physical memory from firmware map
        gfx_init(addr);                 // linear framebuffer, if GRUB gave us one
        kupdate_scan_mb2(addr);         // which A/B slot booted (OpenBIOS tag)
    }

    term_init();
    splash_show();                      // the TaskBoard boot screen
    heap_init();
    pit_init(TIMER_HZ);
    cpu_init();                         // ring 3: GDT + TSS + SYSCALL
    idt_init();
    proc_init();
    __asm__ volatile ("sti");           // the kernel gets a heartbeat
    mouse_init();                       // and a mouse (IRQ12)
    splash_step(20, "drives");
    ata_init();                         // DR1: the main drive, if there is one
    part_scan();                        // find our partition on each disk
    splash_step(40, "graphics");
    gpu_probe();                        // the NVIDIA detective takes the case

    term_setcolor(TERM_COLOR_WHITE_ON_BLUE);
    term_puts("\n   " OS_NAME " " OS_VERSION " on the " KERNEL_NAME " kernel\n");
    term_puts("   gpu: ");
    term_puts(gpu_ident());
    term_putc('\n');
    gpu_boot_log();
    if (vram_init()) {
        term_puts("   gpu vram: aperture OWNED -- drawing through BAR1\n");
        if (gpu_display_init())
            term_puts("   gpu: scanout OWNED, hardware cursor live\n");
    }
    term_puts("   booting to desktop...\n\n");
    term_setcolor(TERM_COLOR_WHITE_ON_BLUE);

    if (magic != MB2_BOOT_MAGIC)
        term_puts("   warning: multiboot2 magic check FAILED\n");

    splash_step(60, "files");
    ramfs_init();
    int restored = store_load();        // DR1: the filesystem, restored at boot
    if (restored > 0) {
        term_puts("   DR1: ");
        // print_u64 is in shell.c; keep it simple with a small loop-free int
        char digits[12];
        int n = 0, v = restored;
        if (!v) digits[n++] = '0';
        while (v) { digits[n++] = (char)('0' + v % 10); v /= 10; }
        while (n) term_putc(digits[--n]);
        term_puts(" files restored from disk\n");
    }
    fs_layout_init();                   // Documents, Pictures, Downloads, bin
    if (store_migrated())
        term_puts("   DR1: filesystem moved onto the store drive\n");

    kupdate_confirm();                 // candidate booted + is alive: promote it
    splash_step(80, "PCsafe scan");
    pcsafe_scan();                     // nothing unofficial survives a boot
    splash_step(100, "desktop");

    desktop_run();                     // boots into desktop (or plain shell)
}
