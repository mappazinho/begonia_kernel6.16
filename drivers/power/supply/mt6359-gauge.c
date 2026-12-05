// SPDX-License-Identifier: GPL-2.0
/*
 * MT6359 fuel gauge (begonia): voltage and temperature from the AUXADC, current and charge from the FG
 * coulomb counter, capacity from the stock OCV table at probe and counted charge afterwards.
 */
#include <linux/iio/consumer.h>
#include <linux/delay.h>
#include <linux/mfd/mt6397/core.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/workqueue.h>

#define FGADC_CON0		0xd08
#define  FG_ON			BIT(0)
#define FGADC_CON1		0xd0a
#define  FG_SW_READ_PRE		BIT(0)
#define  FG_SW_CLEAR		BIT(3)
#define  FG_LATCHDATA_ST	BIT(15)
#define FGADC_CAR_CON0		0xd16
#define FGADC_CAR_CON1		0xd18
#define FGADC_CUR_CON0		0xd8a

#define DESIGN_UAH		4500000
#define FG_METER_MOHM		10	/* stock FG_METER_RESISTANCE 100 (0.1 mOhm) */
#define NTC_PULL_UP_OHM		24000	/* stock RBAT_PULL_UP_R, BAT_NTC_10 */
#define POLL_MS			10000

struct mt6359_fg_row {
	int q;		/* used charge, 0.1 mAh */
	int ocv;	/* 0.1 mV */
	int r;		/* 0.1 mOhm */
};

#include "mt6359-gauge-table.h"

/* stock Fg_Temperature_Table (10k NTC): degC, ohm */
static const int ntc_table[21][2] = {
	{ -40, 195652 }, { -35, 148171 }, { -30, 113347 }, { -25, 87559 }, { -20, 68237 },
	{ -15, 53650 }, { -10, 42506 }, { -5, 33892 }, { 0, 27219 }, { 5, 22021 }, { 10, 17926 },
	{ 15, 14674 }, { 20, 12081 }, { 25, 10000 }, { 30, 8315 }, { 35, 6948 }, { 40, 5834 },
	{ 45, 4917 }, { 50, 4161 }, { 55, 3535 }, { 60, 3014 },
};

struct mt6359_fg {
	struct device *dev;
	struct regmap *map;
	struct power_supply *psy;
	struct iio_channel *batadc, *bat_temp, *vbif, *batid;
	struct delayed_work work;
	struct mutex lock;
	const struct mt6359_fg_row *prof;
	int id;
	int qmax;	/* uAh */
	int used0;	/* uAh used at probe, from OCV */
	s64 car0;	/* uAh counter at probe */
	int ocv0;	/* uV */
	int capacity;
};

/* latch, read and release as the 4.14 driver does (fgauge_read_current / fgauge_get_coulomb) */
static int mt6359_fg_latch_read(struct mt6359_fg *fg, unsigned int *cur, unsigned int *car0, unsigned int *car1)
{
	unsigned int v;
	int ret;

	mutex_lock(&fg->lock);
	regmap_update_bits(fg->map, FGADC_CON1, FG_SW_READ_PRE, FG_SW_READ_PRE);
	ret = regmap_read_poll_timeout(fg->map, FGADC_CON1, v, v & FG_LATCHDATA_ST, 100, 20000);
	if (!ret) {
		regmap_read(fg->map, FGADC_CUR_CON0, cur);
		regmap_read(fg->map, FGADC_CAR_CON0, car0);
		regmap_read(fg->map, FGADC_CAR_CON1, car1);
	}
	regmap_update_bits(fg->map, FGADC_CON1, FG_SW_CLEAR | FG_SW_READ_PRE, FG_SW_CLEAR);
	regmap_read_poll_timeout(fg->map, FGADC_CON1, v, !(v & FG_LATCHDATA_ST), 100, 20000);
	regmap_update_bits(fg->map, FGADC_CON1, FG_SW_CLEAR, 0);
	mutex_unlock(&fg->lock);
	return ret;
}

/* current in uA (positive = charging) and charge counter in uAh */
static int mt6359_fg_read(struct mt6359_fg *fg, int *ua, s64 *uah)
{
	unsigned int cur, c0, c1;
	u32 lo;
	s64 v;
	int ret;

	ret = mt6359_fg_latch_read(fg, &cur, &c0, &c1);
	if (ret)
		return ret;
	cur &= 0xffff;
	if (cur > 32767)
		v = -(s64)(65535 - cur);
	else
		v = cur;
	*ua = div_s64(v * 610352, 1000);	/* UNIT_FGCURRENT 610352 per 1e5 -> 0.1 mA */
	lo = (c0 & 0xffff) | ((c1 & 0x7fff) << 16);
	if (c1 & 0x8000)
		v = -(s64)(0x7fffffff - lo);
	else
		v = lo;
	*uah = div_s64(v * 85, 1000);		/* UNIT_CHARGE 85 */
	return 0;
}

/* mt6359-auxadc's scale lacks the 1/2^bits, so convert raw here */
static int mt6359_fg_mv(struct iio_channel *ch, int bits, int *mv)
{
	int raw, num, den = 1, ret;

	if (!ch)
		return -ENODEV;
	if (!bits)
		return min(iio_read_channel_processed(ch, mv), 0);
	ret = iio_read_channel_raw(ch, &raw);
	if (ret < 0)
		return ret;
	ret = iio_read_channel_scale(ch, &num, &den);
	if (ret < 0)
		return ret;
	if (ret != IIO_VAL_FRACTIONAL)
		den = 1;
	*mv = div_s64((s64)raw * num, (s64)den << bits);
	return 0;
}

/* battery temperature in 0.1 degC from the NTC divider on VBIF */
static int mt6359_fg_temp(struct mt6359_fg *fg, int *dc)
{
	int v, vbif, r, i, ret;

	ret = mt6359_fg_mv(fg->bat_temp, 12, &v);
	if (ret < 0)
		return ret;
	if (mt6359_fg_mv(fg->vbif, 12, &vbif) < 0 || vbif < 2000)
		vbif = 2800;
	if (v <= 0 || v >= vbif)
		return -ERANGE;
	r = NTC_PULL_UP_OHM * v / (vbif - v);
	if (r >= ntc_table[0][1]) {
		*dc = ntc_table[0][0] * 10;
		return 0;
	}
	for (i = 1; i < ARRAY_SIZE(ntc_table); i++)
		if (r >= ntc_table[i][1])
			break;
	if (i == ARRAY_SIZE(ntc_table)) {
		*dc = ntc_table[i - 1][0] * 10;
		return 0;
	}
	*dc = ntc_table[i - 1][0] * 10 + (ntc_table[i - 1][1] - r) * 50 / (ntc_table[i - 1][1] - ntc_table[i][1]);
	return 0;
}

/* used charge (uAh) for an OCV (uV) and the IR at that point (mOhm) */
static int mt6359_fg_ocv_to_used(struct mt6359_fg *fg, int ocv_uv)
{
	const struct mt6359_fg_row *p = fg->prof;
	int u = ocv_uv / 100, i;

	if (u >= p[0].ocv)
		return 0;
	for (i = 1; i < 100; i++)
		if (u >= p[i].ocv)
			break;
	if (i == 100)
		return p[99].q * 100;
	return (p[i - 1].q + (p[i].q - p[i - 1].q) * (p[i - 1].ocv - u) / (p[i - 1].ocv - p[i].ocv)) * 100;
}

static int mt6359_fg_r_mohm(struct mt6359_fg *fg, int used_uah)
{
	int i = clamp(used_uah / 100 * 99 / max(fg->prof[99].q, 1), 0, 99);

	return fg->prof[i].r / 10 + FG_METER_MOHM;
}

static void mt6359_fg_update(struct mt6359_fg *fg)
{
	s64 uah;
	int ua, cap;

	if (mt6359_fg_read(fg, &ua, &uah))
		return;
	cap = DIV_ROUND_CLOSEST_ULL(100ULL * clamp_t(s64, fg->qmax - fg->used0 + (uah - fg->car0), 0, fg->qmax),
				    fg->qmax);
	if (cap != fg->capacity) {
		fg->capacity = cap;
		power_supply_changed(fg->psy);
	}
}

static void mt6359_fg_work(struct work_struct *work)
{
	struct mt6359_fg *fg = container_of(work, struct mt6359_fg, work.work);

	mt6359_fg_update(fg);
	schedule_delayed_work(&fg->work, msecs_to_jiffies(POLL_MS));
}

static int mt6359_fg_get(struct power_supply *psy, enum power_supply_property psp, union power_supply_propval *val)
{
	struct mt6359_fg *fg = power_supply_get_drvdata(psy);
	int mv, ua, ret = 0;
	s64 uah;

	switch (psp) {
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		break;
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		val->intval = POWER_SUPPLY_TECHNOLOGY_LIPO;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		ret = mt6359_fg_mv(fg->batadc, 15, &mv);
		val->intval = mv * 1000;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_OCV:
		val->intval = fg->ocv0;
		break;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		ret = mt6359_fg_read(fg, &ua, &uah);
		val->intval = ua;
		break;
	case POWER_SUPPLY_PROP_CHARGE_COUNTER:
		ret = mt6359_fg_read(fg, &ua, &uah);
		val->intval = uah;
		break;
	case POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN:
		val->intval = DESIGN_UAH;
		break;
	case POWER_SUPPLY_PROP_CHARGE_FULL:
		val->intval = fg->qmax;
		break;
	case POWER_SUPPLY_PROP_CHARGE_NOW:
		val->intval = fg->qmax * fg->capacity / 100;
		break;
	case POWER_SUPPLY_PROP_CAPACITY:
		mt6359_fg_update(fg);
		val->intval = fg->capacity;
		break;
	case POWER_SUPPLY_PROP_TEMP:
		ret = mt6359_fg_temp(fg, &val->intval);
		break;
	case POWER_SUPPLY_PROP_STATUS:
		ret = mt6359_fg_read(fg, &ua, &uah);
		if (ua > 20000)
			val->intval = POWER_SUPPLY_STATUS_CHARGING;
		else if (ua < -20000)
			val->intval = POWER_SUPPLY_STATUS_DISCHARGING;
		else
			val->intval = fg->capacity >= 100 ? POWER_SUPPLY_STATUS_FULL :
							     POWER_SUPPLY_STATUS_NOT_CHARGING;
		break;
	default:
		return -EINVAL;
	}
	return ret < 0 ? ret : 0;
}

static const enum power_supply_property mt6359_fg_props[] = {
	POWER_SUPPLY_PROP_STATUS, POWER_SUPPLY_PROP_PRESENT, POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_VOLTAGE_NOW, POWER_SUPPLY_PROP_VOLTAGE_OCV, POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CHARGE_COUNTER, POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN, POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_CHARGE_NOW, POWER_SUPPLY_PROP_CAPACITY, POWER_SUPPLY_PROP_TEMP,
};

static const struct power_supply_desc mt6359_fg_desc = {
	.name = "battery",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = mt6359_fg_props,
	.num_properties = ARRAY_SIZE(mt6359_fg_props),
	.get_property = mt6359_fg_get,
};

static struct iio_channel *mt6359_fg_chan(struct device *dev, const char *name)
{
	struct iio_channel *ch = devm_iio_channel_get(dev, name);

	return IS_ERR(ch) ? NULL : ch;
}

static int mt6359_fg_probe(struct platform_device *pdev)
{
	struct mt6397_chip *chip = dev_get_drvdata(pdev->dev.parent);
	struct power_supply_config cfg = {};
	struct mt6359_fg *fg;
	unsigned int on;
	int mv, ua, used = 0, i, ret;
	s64 uah;

	fg = devm_kzalloc(&pdev->dev, sizeof(*fg), GFP_KERNEL);
	if (!fg)
		return -ENOMEM;
	fg->dev = &pdev->dev;
	fg->map = chip->regmap;
	mutex_init(&fg->lock);
	fg->batadc = devm_iio_channel_get(&pdev->dev, "batadc");
	if (IS_ERR(fg->batadc))
		return dev_err_probe(&pdev->dev, PTR_ERR(fg->batadc), "no batadc channel\n");
	fg->bat_temp = mt6359_fg_chan(&pdev->dev, "bat_temp");
	fg->vbif = mt6359_fg_chan(&pdev->dev, "vbif");
	fg->batid = devm_iio_channel_get(&pdev->dev, "batid");
	if (PTR_ERR(fg->batid) == -EPROBE_DEFER)
		return -EPROBE_DEFER;
	if (IS_ERR(fg->batid))
		fg->batid = NULL;

	/* stock battery id bands: < 900 mV, < 1290 mV, < 1800 mV */
	for (i = 0; i < 10; i++) {
		ret = mt6359_fg_mv(fg->batid, 0, &mv);
		if (!ret && mv >= 0)
			break;
		msleep(10);
	}
	if (!ret && mv >= 0)
		fg->id = mv < 900 ? 0 : mv < 1290 ? 1 : 2;
	else
		mv = -1;
	dev_info(&pdev->dev, "battery id voltage %d mV (ret %d, tries %d)\n", mv, ret, i + 1);
	fg->prof = mt6359_fg_profiles[fg->id];
	fg->qmax = fg->prof[99].q * 100;

	regmap_read(fg->map, FGADC_CON0, &on);
	if (!(on & FG_ON))
		dev_warn(&pdev->dev, "FG_ON is off: charge counting will not move\n");
	ret = mt6359_fg_read(fg, &ua, &uah);
	if (ret)
		return dev_err_probe(&pdev->dev, ret, "FG latch timeout\n");
	fg->car0 = uah;

	/* OCV = V - I * R, twice so R matches the depth */
	ret = mt6359_fg_mv(fg->batadc, 15, &mv);
	if (ret < 0)
		return dev_err_probe(&pdev->dev, ret, "batadc read failed\n");
	for (i = 0; i < 2; i++) {
		fg->ocv0 = mv * 1000 - ua / 1000 * mt6359_fg_r_mohm(fg, used);
		used = mt6359_fg_ocv_to_used(fg, fg->ocv0);
	}
	fg->used0 = used;
	fg->capacity = DIV_ROUND_CLOSEST(100 * (fg->qmax - used), fg->qmax);
	dev_info(&pdev->dev, "battery id %d, V %d mV, I %d mA, OCV %d mV, capacity %d%% of %d mAh, FG_ON %d\n",
		 fg->id, mv, ua / 1000, fg->ocv0 / 1000, fg->capacity, fg->qmax / 1000, !!(on & FG_ON));

	cfg.drv_data = fg;
	cfg.fwnode = dev_fwnode(&pdev->dev);
	fg->psy = devm_power_supply_register(&pdev->dev, &mt6359_fg_desc, &cfg);
	if (IS_ERR(fg->psy))
		return PTR_ERR(fg->psy);
	INIT_DELAYED_WORK(&fg->work, mt6359_fg_work);
	schedule_delayed_work(&fg->work, msecs_to_jiffies(POLL_MS));
	platform_set_drvdata(pdev, fg);
	return 0;
}

static void mt6359_fg_remove(struct platform_device *pdev)
{
	struct mt6359_fg *fg = platform_get_drvdata(pdev);

	cancel_delayed_work_sync(&fg->work);
}

static const struct of_device_id mt6359_fg_of_match[] = {
	{ .compatible = "mediatek,mt6359-gauge" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6359_fg_of_match);

static struct platform_driver mt6359_fg_driver = {
	.driver = {
		.name = "mt6359-gauge",
		.of_match_table = mt6359_fg_of_match,
	},
	.probe = mt6359_fg_probe,
	.remove = mt6359_fg_remove,
};
module_platform_driver(mt6359_fg_driver);

MODULE_DESCRIPTION("MT6359 fuel gauge (begonia)");
MODULE_LICENSE("GPL");
