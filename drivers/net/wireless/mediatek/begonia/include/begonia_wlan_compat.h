/* SPDX-License-Identifier: GPL-2.0 */
/* 4.14 -> 6.12 names used by the vendor Wi-Fi sources */
#ifndef _BEGONIA_WLAN_COMPAT_H
#define _BEGONIA_WLAN_COMPAT_H

#ifndef __ASSEMBLY__
#include <linux/version.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/timekeeping.h>
#include <linux/time_types.h>
#include <linux/rtc.h>
#include <linux/io.h>
#include <linux/sched/clock.h>
#include <linux/proc_fs.h>

#define timeval __kernel_old_timeval
#define timespec timespec64
#define get_monotonic_boottime(ts) ktime_get_boottime_ts64(ts)
#define rtc_time_to_tm(t, tm) rtc_time64_to_tm(t, tm)
#define ioremap_nocache(addr, size) ioremap(addr, size)
#endif

#endif
