/* SPDX-License-Identifier: GPL-2.0 */
/* Replacements for MT6785 vendor 4.14 APIs used by the connsys drivers */
#ifndef BEGONIA_CONNSYS_COMPAT_H
#define BEGONIA_CONNSYS_COMPAT_H

#include <linux/dma-mapping.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/of.h>
#include <linux/printk.h>
#include <linux/sched.h>
#include <linux/sched/clock.h>
#include <linux/sched/debug.h>
#include <linux/time.h>
#include <linux/timekeeping.h>
#include <linux/types.h>

static inline void do_gettimeofday(struct __kernel_old_timeval *tv)
{
	struct timespec64 now;

	ktime_get_real_ts64(&now);
	tv->tv_sec = now.tv_sec;
	tv->tv_usec = now.tv_nsec / NSEC_PER_USEC;
}

/* Without an enabled consys DT node nothing registers or touches hardware */
static inline bool begonia_connsys_present(void)
{
	struct device_node *np;
	bool ok;

	np = of_find_compatible_node(NULL, NULL, "mediatek,mt6785-consys");
	ok = np && of_device_is_available(np);
	of_node_put(np);
	return ok;
}

/* XO_WCN is SW_CONTROL in begonia's DT: 4.14 clk_buf_ctrl only recorded it for BBLPM, LK's DCXO setup stands */
enum clk_buf_id {
	CLK_BUF_CONN = 1,
};

static inline void begonia_clk_buf_ctrl(enum clk_buf_id id, bool onoff)
{
	pr_debug("begonia-connsys: clock buffer %d on=%d (no register write, as on 4.14)\n",
		 id, onoff);
}
#define KERNEL_clk_buf_ctrl(id, on) begonia_clk_buf_ctrl(id, on)

/* MT6359 LDO HW/low-power mode bits: not driven */
enum {
	SW, SRCLKEN0, SW_OFF, HW_LP, HW_OFF,
	PMIC_RG_LDO_VCN18_LP, PMIC_RG_LDO_VCN33_2_LP,
};

static inline int begonia_pmic_mode_stub(int what)
{
	pr_warn_once("begonia-connsys: PMIC LDO mode control not implemented (%d)\n",
		     what);
	return 0;
}
#define KERNEL_pmic_ldo_vcn18_lp(user, mode, en, cfg) \
	begonia_pmic_mode_stub((user) + 0 * ((mode) + (en) + (cfg)))
#define KERNEL_pmic_ldo_vcn33_2_lp(user, mode, en, cfg) \
	begonia_pmic_mode_stub((user) + 0 * ((mode) + (en) + (cfg)))
#define KERNEL_pmic_set_register_value(reg, val) \
	begonia_pmic_mode_stub((reg) + 0 * (val))

#define KERNEL_show_stack(tsk, sp) show_stack(tsk, sp, KERN_INFO)

#endif /* BEGONIA_CONNSYS_COMPAT_H */
