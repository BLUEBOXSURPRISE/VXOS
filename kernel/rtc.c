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

// the whole date + time, packed so a bigger number is always later:
// year-2000 (6 bits) | month (4) | day (5) | hour (5) | min (6) | sec (6)
uint32_t rtc_stamp(void)
{
    int spins = 10000;
    while ((cmos(0x0A) & 0x80) && spins--)
        ;
    uint8_t s = cmos(0x00), mi = cmos(0x02), h = cmos(0x04);
    uint8_t d = cmos(0x07), mo = cmos(0x08), y = cmos(0x09), b = cmos(0x0B);
    int binary = b & 0x04;
    int pm = h & 0x80;
    int hh = from_bcd(h & 0x7F, binary);
    if (!(b & 0x02)) {
        hh %= 12;
        if (pm) hh += 12;
    }
    return RTC_PACK(from_bcd(y, binary) % 64, from_bcd(mo, binary) % 16,
                    from_bcd(d, binary) % 32, hh % 24,
                    from_bcd(mi, binary) % 60, from_bcd(s, binary) % 60);
}

static void two(char *o, int v)
{
    o[0] = (char)('0' + v / 10 % 10);
    o[1] = (char)('0' + v % 10);
}

void rtc_format(uint32_t st, char *out)
{
    static const char *mon[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                   "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    if (!st) {
        out[0] = '-';
        out[1] = 0;
        return;
    }
    int k = 0;
    int d = RTC_DAY(st), m = RTC_MON(st);
    if (d >= 10) out[k++] = (char)('0' + d / 10);
    out[k++] = (char)('0' + d % 10);
    out[k++] = ' ';
    const char *mn = (m >= 1 && m <= 12) ? mon[m - 1] : "???";
    for (int i = 0; i < 3; i++) out[k++] = mn[i];
    out[k++] = ' ';
    int y = 2000 + RTC_YEAR(st);
    out[k++] = (char)('0' + y / 1000 % 10);
    out[k++] = (char)('0' + y / 100 % 10);
    two(out + k, y % 100); k += 2;
    out[k++] = ',';
    out[k++] = ' ';
    two(out + k, RTC_HOUR(st)); k += 2;
    out[k++] = ':';
    two(out + k, RTC_MIN(st)); k += 2;
    out[k] = 0;
}
