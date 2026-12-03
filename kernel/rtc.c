#include "rtc.h"
#include "portio.h"

// CMOS RTC: register 0x0A bit 7 = update in progress, 0x0B bit 2 =
// binary (else BCD), bit 1 = 24-hour (else 12-hour with bit 7 = PM).

#define CMOS_ADDR 0x70
#define CMOS_DATA 0x71

static uint8_t cmos(uint8_t reg)
{
    outb(CMOS_ADDR, reg);
    return inb(CMOS_DATA);
}

static int from_bcd(uint8_t v, int binary)
{
    return binary ? v : (v & 0x0F) + (v >> 4) * 10;
}

void rtc_time(int *hour, int *min)
{
    int spins = 10000;
    while ((cmos(0x0A) & 0x80) && spins--)
        ;
    uint8_t m = cmos(0x02), h = cmos(0x04), b = cmos(0x0B);
    int binary = b & 0x04;
    int pm = h & 0x80;
    int hh = from_bcd(h & 0x7F, binary);
    if (!(b & 0x02)) {                     // 12-hour clock
        hh %= 12;
        if (pm) hh += 12;
    }
    *hour = hh % 24;
    *min = from_bcd(m, binary) % 60;
}
