#include "bsod.h"
#include "gfx.h"
#include "term.h"
#include "portio.h"

// The blue screen: the kernel itself crashed (a CPU exception in ring 0),
// so nothing can be trusted any more. Draw "255 >:(" and what happened,
// then restart -- after 15 seconds or at any key. Interrupts stay off the
// whole time, so the clock is read from the CMOS chip and the keyboard is
// polled directly.
//
// (UR1's deliberate red panic stays separate: that one is on purpose.)

#define BSOD_BLUE   0x1650C8
#define BSOD_WHITE  0xFFFFFF
#define BSOD_PALE   0xC8D9F5
#define BSOD_WAIT_S 15

static const char *const names[32] = {
    "Divide by zero", "Debug", "Non-maskable interrupt", "Breakpoint",
    "Overflow", "Bound range exceeded", "Invalid instruction",
    "No maths unit", "Double fault", "Coprocessor overrun", "Bad TSS",
    "Segment not present", "Stack fault", "General protection fault",
    "Page fault", "Reserved", "Maths error", "Alignment check",
    "Machine check", "SIMD maths error", "Virtualisation fault",
    "Control protection fault", "Reserved", "Reserved", "Reserved",
    "Reserved", "Reserved", "Reserved", "Hypervisor injection",
    "VMM communication", "Security exception", "Reserved",
};

static void hex(char *d, uint64_t v)
{
    d[0] = '0'; d[1] = 'x';
    for (int i = 0; i < 16; i++)
        d[2 + i] = "0123456789ABCDEF"[(v >> (60 - 4 * i)) & 0xF];
    d[18] = 0;
}

static void cat(char *d, const char *s)
{
    while (*d) d++;
    while (*s) *d++ = *s++;
    *d = 0;
}

static uint8_t cmos_sec(void)
{
    outb(0x70, 0x00);
    return inb(0x71);
}

static int key_pressed(void)
{
    while (inb(0x64) & 1) {
        uint8_t sc = inb(0x60);
        if (!(sc & 0x80) && sc != 0xE0)
            return 1;                    // a key went down
    }
    return 0;
}

static void reboot(void)
{
    outb(0x64, 0xFE);                    // 8042 pulse reset line
    for (;;)
        __asm__ volatile ("hlt");
}

static void say(uint32_t x, uint32_t *y, const char *s, uint32_t col, int scale)
{
    gfx_text_scaled(x, *y, s, col, scale, 0);
    *y += (uint32_t)(16 * scale + 8);
}

static void countdown(uint32_t x, uint32_t y, int left)
{
    char line[48] = "Restarting in ";
    char n[4] = { 0 };
    if (left >= 10) { n[0] = (char)('0' + left / 10); n[1] = (char)('0' + left % 10); }
    else n[0] = (char)('0' + left);
    cat(line, n);
    cat(line, " seconds...  (or press any key)");
    gfx_fill_rect(x, y, gfx_width() - x, 40, BSOD_BLUE);
    gfx_text_scaled(x, y, line, BSOD_WHITE, 2, 0);
    gfx_present();
}

static void serial_report(const char *what, const struct regs *r)
{
    char h[20];
    serial_puts("\n*** VXOS BLUE SCREEN: 255 >:( ***\n");
    serial_puts(what);
    serial_puts("\nrip ");
    hex(h, r->rip);
    serial_puts(h);
    serial_puts("  err ");
    hex(h, r->err);
    serial_puts(h);
    serial_puts("\n");
}

void bsod(const struct regs *r)
{
    static int down;
    __asm__ volatile ("cli");
    if (down++)                          // crashed while drawing the crash
        for (;;) __asm__ volatile ("hlt");

    uint64_t cr2;
    __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
    uint64_t v = r->vector;
    char what[80] = "";
    cat(what, v < 32 ? names[v] : "Unknown fault");
    cat(what, "  (exception ");
    char num[4] = { (char)('0' + v / 10 % 10), (char)('0' + v % 10), 0 };
    cat(what, num);
    cat(what, ")");
    serial_report(what, r);

    if (!gfx_available()) {              // no pixels: the text console
        term_setcolor(0x1F);
        term_clear();
        term_puts("\n\n   255 >:(\n\n   TaskBoard crashed: ");
        term_puts(what);
        term_puts("\n\n   Press any key to restart.\n");
        for (;;)
            if (key_pressed())
                reboot();
    }

    gfx_clear_clip();
    gfx_cursor(0, 0, 0);
    uint32_t W = gfx_width(), H = gfx_height();
    gfx_fill_rect(0, 0, W, H, BSOD_BLUE);

    uint32_t x = W / 10, y = H / 8;
    int big = (int)(W * 5 / 10 / (7 * 8));   // "255 >:(" spans half the screen
    if (big > 16) big = 16;
    if (big < 4) big = 4;
    gfx_text_scaled(x, y, "255 >:(", BSOD_WHITE, big, 0);
    y += (uint32_t)(16 * big + 40);

    say(x, &y, "TaskBoard ran into a problem it couldn't fix,", BSOD_WHITE, 2);
    say(x, &y, "so VXOS had to stop.", BSOD_WHITE, 2);
    y += 24;

    char line[96];
    line[0] = 0; cat(line, "What happened:  "); cat(line, what);
    say(x, &y, line, BSOD_PALE, 1);
    char h[20];
    line[0] = 0; cat(line, "Where:          "); hex(h, r->rip); cat(line, h);
    say(x, &y, line, BSOD_PALE, 1);
    if (v == 14) {
        line[0] = 0; cat(line, "Address:        "); hex(h, cr2); cat(line, h);
        say(x, &y, line, BSOD_PALE, 1);
    }
    line[0] = 0; cat(line, "Error code:     "); hex(h, r->err); cat(line, h);
    say(x, &y, line, BSOD_PALE, 1);
    line[0] = 0; cat(line, "Stack:          "); hex(h, r->rsp); cat(line, h);
    say(x, &y, line, BSOD_PALE, 1);
    y += 24;
    say(x, &y, "Unsaved changes since your last save are lost. Sorry!", BSOD_PALE, 1);
    y += 24;

    while (inb(0x64) & 1)                // forget keys from before the crash
        (void)inb(0x60);
    int left = BSOD_WAIT_S;
    uint8_t last = cmos_sec();
    countdown(x, y, left);
    for (;;) {
        if (key_pressed())
            reboot();
        uint8_t s = cmos_sec();
        if (s != last) {
            last = s;
            if (--left <= 0)
                reboot();
            countdown(x, y, left);
        }
    }
}

void bsod_test(void)
{
    __asm__ volatile ("ud2");            // a real kernel crash, on purpose
}
