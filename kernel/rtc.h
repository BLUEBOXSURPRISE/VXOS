#ifndef VXOS_RTC_H
#define VXOS_RTC_H

#include <stdint.h>

// The CMOS real-time clock: the wall-clock time for the taskbar clock,
// and the date stamps files carry ("modified 3 Dec 2026, 14:05").
void rtc_time(int *hour, int *min);

#define RTC_PACK(y, mo, d, h, mi, s) \
    (((uint32_t)(y) << 26) | ((uint32_t)(mo) << 22) | ((uint32_t)(d) << 17) | \
     ((uint32_t)(h) << 12) | ((uint32_t)(mi) << 6) | (uint32_t)(s))
#define RTC_YEAR(t) ((int)((t) >> 26))
#define RTC_MON(t)  ((int)(((t) >> 22) & 15))
#define RTC_DAY(t)  ((int)(((t) >> 17) & 31))
#define RTC_HOUR(t) ((int)(((t) >> 12) & 31))
#define RTC_MIN(t)  ((int)(((t) >> 6) & 63))

uint32_t rtc_stamp(void);                  // now, packed (bigger = later)
void rtc_format(uint32_t stamp, char *out); // "3 Dec 2026, 14:05" (24 bytes)

#endif
