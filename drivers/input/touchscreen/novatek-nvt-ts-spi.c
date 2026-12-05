// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Driver for Novatek touchscreen controller.
 *
 * Copyright (c) 2025 Dinolek <git@dinolek.me>
 */

#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/slab.h>
#include <linux/spi/spi.h>

static int nvt_ts_spi_dbg_read(struct spi_device *spi, u32 reg, u8 *st, u8 *val, size_t len);

#include "novatek-nvt-ts.h"

#define INFO_PARTITIONS_OFFSET	0x30

#define NVT_TS_SPI_TRANSFER_LEN	(63 * SZ_1K)
#define NVT_TS_SPI_FORCE_PAGE	BIT(24)

struct bootloader_header {
	u32 bin_addr;
	u32 sram_addr;
	u32 size;
};

struct partition_header {
	u32 sram_addr;
	u32 size;
	u32 bin_addr;
	u32 crc;
};

struct firmware_header {
	struct {
		struct bootloader_header ilm;
		struct bootloader_header dlm;
	} partition;
	struct {
		u32 ilm;
		u32 dlm;
	} crc;
	u8 reserved[8];
	struct {
		u8 count : 4;
		bool enabled : 1;
	} overlay;
};

static int nvt_ts_spi_bootloader_reset(struct regmap *regmap,
				       const struct nvt_ts_memory_map *mem_map)
{
	int ret;

	ret = regmap_write(regmap, mem_map->software_reset_n8, 0x69);
	if (ret)
		return ret;

	msleep(20);

	return regmap_write(regmap, mem_map->spi_rd_fast, 0x00);
}

static int nvt_ts_spi_upload_partition(const struct device *dev,
				       struct regmap *regmap,
				       const struct firmware *fw,
				       const struct partition_header *part_hdr)
{
	size_t size = part_hdr->size + 1;
	size_t off = 0;

	if (part_hdr->bin_addr + size > fw->size) {
		dev_err(dev, "partition exceeds firmware size (%zu > %zu)\n",
			part_hdr->bin_addr + size, fw->size);
		return -EINVAL;
	}

	if (size == 1) {
		dev_dbg(dev, "skipping reserved partition\n");
		return 0;
	}

	dev_dbg(dev,
		"uploading partition at address 0x%08x, size %zu bytes from address 0x%08x\n",
		part_hdr->sram_addr, size, part_hdr->bin_addr);

	while (off < size) {
		size_t chunk = min(NVT_TS_SPI_TRANSFER_LEN, size - off);

		int ret = regmap_raw_write(
			regmap,
			(part_hdr->sram_addr + off) | NVT_TS_SPI_FORCE_PAGE,
			&fw->data[part_hdr->bin_addr + off], chunk);
		if (ret) {
			dev_err(dev,
				"failed to write partition at 0x%08lx: %d\n",
				part_hdr->sram_addr + off, ret);
			return ret;
		}

		off += chunk;
	}

	return 0;
}

static int nvt_ts_spi_upload_bootloader(const struct device *dev,
					struct regmap *regmap,
					const struct firmware *fw,
					const struct firmware_header *hdr)
{
	const struct bootloader_header *ilm_hdr = &hdr->partition.ilm;
	const struct bootloader_header *dlm_hdr = &hdr->partition.dlm;
	struct partition_header part_hdr;
	int ret;

	part_hdr.sram_addr = ilm_hdr->sram_addr;
	part_hdr.size = ilm_hdr->size;
	part_hdr.bin_addr = ilm_hdr->bin_addr;
	ret = nvt_ts_spi_upload_partition(dev, regmap, fw, &part_hdr);
	if (ret)
		return ret;

	part_hdr.sram_addr = dlm_hdr->sram_addr;
	part_hdr.size = dlm_hdr->size;
	part_hdr.bin_addr = dlm_hdr->bin_addr;
	return nvt_ts_spi_upload_partition(dev, regmap, fw, &part_hdr);
}

static int nvt_ts_spi_upload_partitions(const struct device *dev,
					struct regmap *regmap,
					const struct firmware *fw,
					size_t hdr_offset, size_t count)
{
	const struct partition_header *part_hdr = (void *)&fw->data[hdr_offset];

	if (hdr_offset + count * sizeof(*part_hdr) > fw->size) {
		dev_err(dev, "invalid partition header offset or count\n");
		return -EINVAL;
	}

	for (int i = 0; i < count; i++) {
		int ret = nvt_ts_spi_upload_partition(dev, regmap, fw,
						      &part_hdr[i]);
		if (ret)
			return ret;
	}

	return 0;
}

static int nvt_ts_spi_write_bootloader_crc(struct regmap *regmap, u32 dest_addr,
					   u32 dest, u32 length_addr,
					   u32 length, u32 crc_addr, u32 crc)
{
	int ret;

	ret = regmap_raw_write(regmap, dest_addr, &dest, 3);
	if (ret)
		return ret;

	ret = regmap_raw_write(regmap, length_addr, &length, 2);
	if (ret)
		return ret;

	return regmap_raw_write(regmap, crc_addr, &crc, 4);
}

static int nvt_ts_spi_enable_crc(struct regmap *regmap,
				 const struct nvt_ts_memory_map *mem_map)
{
	int ret;

	/* enable hw bootloader crc */
	ret = regmap_set_bits(regmap, mem_map->bootloader_crc_enable, BIT(7));
	if (ret)
		return ret;

	/* clear fw reset status */
	ret = regmap_write(regmap,
			   mem_map->event_buffer | NVT_TS_RESET_STATUS_START,
			   0x00);
	if (ret)
		return ret;

	/* enable fw crc */
	return regmap_write(regmap,
			    mem_map->event_buffer | NVT_TS_HOST_COMMAND_START,
			    0xae);
}

static int nvt_ts_spi_upload_firmware(const struct nvt_ts_data *data,
				      const struct firmware *fw)
{
	const struct nvt_ts_memory_map *mem_map = data->memory_map;
	const struct firmware_header *hdr;
	struct device *dev = data->dev;
	size_t info_count;
	u32 status;
	int ret;

	if (!mem_map) {
		dev_err(dev, "no memory map defined\n");
		return -EINVAL;
	}

	if (!fw || fw->size < sizeof(*hdr)) {
		dev_err(dev, "invalid firmware data\n");
		return -EINVAL;
	}

	hdr = (const struct firmware_header *)fw->data;

	gpiod_set_value_cansleep(data->reset_gpio, 1);
	usleep_range(1000, 2000);
	regmap_write(data->regmap, 0x7fff80, 0x5a);
	usleep_range(1000, 2000);
	gpiod_set_value_cansleep(data->reset_gpio, 0);
	msleep(10);

	ret = nvt_ts_spi_bootloader_reset(data->regmap, mem_map);
	if (ret) {
		dev_err(dev, "failed to reset bootloader: %d\n", ret);
		return ret;
	}

	{
		static const u8 p1[] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88 };
		static const u8 p2[] = { 0xaa, 0xbb, 0xcc, 0xdd };
		static const u32 at[] = { 0x21c00, 0x21c10, 0x21c40, 0x1f64e };
		static const u8 ln[] = { 30, 8, 4, 6 };
		u8 id[32] = {};

		/* sram test: write two patterns, read them back at their own and other offsets */
		regmap_raw_write(data->regmap, 0x21c10, p1, sizeof(p1));
		regmap_raw_write(data->regmap, 0x21c40, p2, sizeof(p2));
		for (int i = 0; i < ARRAY_SIZE(at); i++) {
			memset(id, 0xee, sizeof(id));
			regmap_raw_read(data->regmap, at[i], id, ln[i]);
			dev_info(dev, "A %05x/%u: %*ph\n", at[i], ln[i], 30, id);
		}
		for (int i = 0; i < ARRAY_SIZE(at); i++) {
			u8 st = 0;

			nvt_ts_spi_dbg_read(to_spi_device(dev), at[i], &st, id, 16);
			dev_info(dev, "B %05x: st %02x %*ph\n", at[i], st, 16, id);
		}
	}

	ret = nvt_ts_spi_upload_bootloader(dev, data->regmap, fw, hdr);
	if (ret) {
		dev_err(dev, "failed to upload bootloader: %d\n", ret);
		return ret;
	}

	info_count = DIV_ROUND_UP(hdr->partition.ilm.bin_addr - INFO_PARTITIONS_OFFSET,
				  sizeof(struct partition_header));
	ret = nvt_ts_spi_upload_partitions(dev, data->regmap, fw,
					   INFO_PARTITIONS_OFFSET, info_count);
	if (ret) {
		dev_err(dev, "failed to upload info partitions: %d\n", ret);
		return ret;
	}

	if (hdr->overlay.enabled) {
		ret = nvt_ts_spi_upload_partitions(dev, data->regmap, fw,
						   hdr->partition.dlm.bin_addr,
						   hdr->overlay.count);
		if (ret) {
			dev_err(dev,
				"failed to upload overlay partitions: %d\n",
				ret);
			return ret;
		}
	}

	ret = nvt_ts_spi_write_bootloader_crc(
		data->regmap, mem_map->destination.ilm,
		hdr->partition.ilm.sram_addr, mem_map->length.ilm,
		hdr->partition.ilm.size, mem_map->golden_checksum.ilm,
		hdr->crc.ilm);
	if (ret) {
		dev_err(dev, "failed to write ILM bootloader CRC: %d\n", ret);
		return ret;
	}

	ret = nvt_ts_spi_write_bootloader_crc(
		data->regmap, mem_map->destination.dlm,
		hdr->partition.dlm.sram_addr, mem_map->length.dlm,
		hdr->partition.dlm.size, mem_map->golden_checksum.dlm,
		hdr->crc.dlm);
	if (ret) {
		dev_err(dev, "failed to write DLM bootloader CRC: %d\n", ret);
		return ret;
	}

	ret = nvt_ts_spi_enable_crc(data->regmap, mem_map);
	if (ret) {
		dev_err(dev, "failed to enable bootloader CRC: %d\n", ret);
		return ret;
	}

	ret = regmap_write(data->regmap, mem_map->boot_ready, 0x01);
	if (ret) {
		dev_err(dev, "failed to set boot ready: %d\n", ret);
		return ret;
	}

	ret = regmap_read_poll_timeout(
		data->regmap, mem_map->event_buffer | NVT_TS_RESET_STATUS_START,
		status, status >= 0xa0 && status <= 0xaf, 10000, 1000000);
	if (ret) {
		dev_err(dev, "firmware failed to boot, status: 0x%02x\n",
			status);
		{
			u8 id[128] = {};

			regmap_raw_read(data->regmap, mem_map->event_buffer, id, sizeof(id));
			for (int i = 0; i < sizeof(id); i += 32)
				dev_err(dev, "event %02x: %*ph\n", i, 32, id + i);
		}
		return ret;
	}

	return 0;
}

/* tx/rx bounce buffers: cmd + dummy + one chunk */
struct nvt_ts_spi {
	struct spi_device *spi;
	u8 *tx;
	u8 *rx;
};

#define NVT_TS_SPI_BUF_LEN	(NVT_TS_SPI_TRANSFER_LEN + 2)
#define NVT_TS_SPI_FIFO_DATA	30

/* full duplex always: TX-only transfers leave their bytes in the RX FIFO for the next read */
static int nvt_ts_spi_txrx(struct nvt_ts_spi *ts, size_t len)
{
	struct spi_transfer xfer = {
		.tx_buf = ts->tx,
		.rx_buf = ts->rx,
		.len = len,
	};

	return spi_sync_transfer(ts->spi, &xfer, 1);
}

/* bring-up knobs: delay after a page write; "peek=ADDR LEN COUNT" logs reads */
static unsigned int page_delay_us;
module_param(page_delay_us, uint, 0644);
/* event read: 0 one transfer, 1 30-byte chunks, 2 old (page write + chunks) */
static unsigned int ev_mode;
module_param(ev_mode, uint, 0644);
static struct regmap *nvt_dbg_map;

static int nvt_peek_set(const char *val, const struct kernel_param *kp)
{
	u32 addr, len, cnt;
	u8 b[64];

	if (sscanf(val, "%x %u %u", &addr, &len, &cnt) != 3 || !len || len > sizeof(b) || !nvt_dbg_map)
		return -EINVAL;
	while (cnt--) {
		int r;

		memset(b, 0xee, len);
		r = regmap_raw_read(nvt_dbg_map, addr, b, len);
		pr_info("nvt peek %05x/%u r%d: %*ph\n", addr, len, r, (int)len, b);
	}
	return 0;
}

static const struct kernel_param_ops nvt_peek_ops = { .set = nvt_peek_set };
module_param_cb(peek, &nvt_peek_ops, NULL, 0200);

/* "xfer=ff 01 ec / 4e 00 00 00": raw full-duplex transfers, "/" toggles CS, rx logged */
static struct spi_device *nvt_dbg_spi;

static int nvt_xfer_set(const char *val, const struct kernel_param *kp)
{
	u8 *tx = kzalloc(128, GFP_KERNEL), *rx = tx + 64;
	unsigned int n = 0, v;
	int off, r = 0;

	if (!tx || !nvt_dbg_spi) {
		kfree(tx);
		return -EINVAL;
	}
	for (;;) {
		while (*val == ' ' || *val == '\n')
			val++;
		if (!*val || *val == '/') {
			if (n) {
				{
					struct spi_transfer x = { .tx_buf = tx, .rx_buf = rx, .len = n };

					r = spi_sync_transfer(nvt_dbg_spi, &x, 1);
				}
				pr_info("nvt xfer r%d tx %*ph\n", r, n, tx);
				pr_info("nvt xfer      rx %*ph\n", n, rx);
				n = 0;
			}
			if (!*val++)
				break;
			continue;
		}
		if (sscanf(val, "%x%n", &v, &off) != 1 || n >= 64)
			break;
		tx[n++] = v;
		val += off;
	}
	kfree(tx);
	return r;
}

static const struct kernel_param_ops nvt_xfer_ops = { .set = nvt_xfer_set };
module_param_cb(xfer, &nvt_xfer_ops, NULL, 0200);

static int nvt_ts_spi_set_page(struct nvt_ts_spi *ts, u32 reg)
{
	u32 page_addr = reg >> 7;
	int ret;

	if (!page_addr)
		return 0;
	ts->tx[0] = 0xff;
	ts->tx[1] = page_addr >> 8;
	ts->tx[2] = page_addr;
	ret = nvt_ts_spi_txrx(ts, 3);
	if (page_delay_us)
		udelay(page_delay_us);
	return ret;
}

/* bring-up: pmOS framing in one message (page with cs_change, cmd, status, data) */
static int nvt_ts_spi_dbg_read(struct spi_device *spi, u32 reg, u8 *st, u8 *val, size_t len)
{
	u8 *b = kzalloc(64, GFP_KERNEL);
	struct spi_transfer x[4] = {};
	struct spi_message m;
	int ret;

	if (!b)
		return -ENOMEM;
	b[0] = 0xff;
	b[1] = reg >> 15;
	b[2] = reg >> 7;
	b[3] = reg & GENMASK(6, 0);
	x[0].tx_buf = b; x[0].len = 3; x[0].cs_change = 1;
	x[1].tx_buf = b + 3; x[1].len = 1;
	x[2].rx_buf = b + 4; x[2].len = 1;
	x[3].rx_buf = b + 8; x[3].len = len;
	spi_message_init_with_transfers(&m, x, 4);
	ret = spi_sync(spi, &m);
	*st = b[4];
	memcpy(val, b + 8, len);
	kfree(b);
	return ret;
}

static int nvt_ts_spi_read(void *context, const void *reg_buf, size_t reg_size,
			   void *val_buf, size_t val_size)
{
	struct nvt_ts_spi *ts = context;
	u32 reg = *(u32 *)reg_buf;
	int ret;

	if (val_size + 2 > NVT_TS_SPI_BUF_LEN)
		return -EINVAL;
	/* event reads like Xiaomi's IRQ path: no page write (it shifts the FW stream) */
	if (reg == 0x21c00 && ev_mode < 2) {
		size_t n = ev_mode ? min_t(size_t, val_size, NVT_TS_SPI_FIFO_DATA) : val_size;

		while (val_size) {
			struct spi_transfer xfer = { .tx_buf = ts->tx, .rx_buf = ts->rx, .len = n + 2 };

			memset(ts->tx, 0, n + 2);
			ts->tx[0] = reg & GENMASK(6, 0);
			ret = spi_sync_transfer(ts->spi, &xfer, 1);
			if (ret)
				return ret;
			memcpy(val_buf, ts->rx + 2, n);
			val_buf += n;
			val_size -= n;
			n = min_t(size_t, val_size, n);
		}
		return 0;
	}
	ret = nvt_ts_spi_set_page(ts, reg);
	if (ret)
		return ret;
	/* RX DMA (> 32-byte transfers) leaves the buffer stale here: read in FIFO-sized pieces */
	while (val_size) {
		size_t n = min_t(size_t, val_size, NVT_TS_SPI_FIFO_DATA);
		struct spi_transfer xfer = {
			.tx_buf = ts->tx,
			.rx_buf = ts->rx,
			.len = n + 2,
		};

		memset(ts->tx, 0, n + 2);
		ts->tx[0] = reg & GENMASK(6, 0);
		ret = spi_sync_transfer(ts->spi, &xfer, 1);
		if (ret)
			return ret;
		memcpy(val_buf, ts->rx + 2, n);
		val_buf += n;
		val_size -= n;
		reg += n;
		if (val_size && !(reg & GENMASK(6, 0))) {
			ret = nvt_ts_spi_set_page(ts, reg);
			if (ret)
				return ret;
		}
	}
	return 0;
}

static int nvt_ts_spi_write(void *context, const void *data, size_t count)
{
	struct nvt_ts_spi *ts = context;
	u32 reg = *(u32 *)data;
	size_t len = count - sizeof(u32);
	int ret;

	if (len + 1 > NVT_TS_SPI_BUF_LEN)
		return -EINVAL;
	ret = nvt_ts_spi_set_page(ts, reg);
	if (ret)
		return ret;
	ts->tx[0] = (reg & GENMASK(6, 0)) | BIT(7);
	memcpy(ts->tx + 1, data + sizeof(u32), len);
	return nvt_ts_spi_txrx(ts, len + 1);
}

static const struct regmap_config nvt_ts_spi_regmap_conf = {
	.reg_bits = 32,
	.val_bits = 8,
	.read = nvt_ts_spi_read,
	.write = nvt_ts_spi_write,
};

static const struct input_id nvt_ts_spi_input_id = {
	.bustype = BUS_SPI,
};

static int nvt_ts_spi_probe(struct spi_device *spi)
{
	struct nvt_ts_spi *ts;
	struct regmap *regmap;

	ts = devm_kzalloc(&spi->dev, sizeof(*ts), GFP_KERNEL);
	if (!ts)
		return -ENOMEM;
	ts->spi = spi;
	ts->tx = devm_kzalloc(&spi->dev, NVT_TS_SPI_BUF_LEN, GFP_KERNEL);
	ts->rx = devm_kzalloc(&spi->dev, NVT_TS_SPI_BUF_LEN, GFP_KERNEL);
	if (!ts->tx || !ts->rx)
		return -ENOMEM;

	regmap = devm_regmap_init(&spi->dev, NULL, ts, &nvt_ts_spi_regmap_conf);
	if (!IS_ERR(regmap))
		nvt_dbg_map = regmap;
	nvt_dbg_spi = spi;
	if (IS_ERR(regmap))
		return PTR_ERR(regmap);

	return nvt_ts_probe(&spi->dev, spi->irq, regmap, &nvt_ts_spi_input_id,
			    nvt_ts_spi_upload_firmware);
}

static const struct nvt_ts_memory_map nvt_nt36672a_memory_map = {
	.event_buffer = 0x21c00,
	.software_reset_n8 = 0x3f0fe,
	.spi_rd_fast = 0x3f310,
	.bootloader_crc_enable = 0x3f30e,
	.boot_ready = 0x3f10d,
	.length = {
		.ilm = 0x3f118,
		.dlm = 0x3f130,
	},
	.destination = {
		.ilm = 0x3f128,
		.dlm = 0x3f12c,
	},
	.golden_checksum = {
		.ilm = 0x3f100,
		.dlm = 0x3f104,
	}
};

static const struct nvt_ts_chip_data nvt_nt36672a_ts_data = {
	.memory_map = &nvt_nt36672a_memory_map,
	.wake_type = 0x01,
	.chip_id = 0x00,
};

static const struct of_device_id nvt_ts_spi_of_match[] = {
	{ .compatible = "novatek,nt36672a-ts", .data = &nvt_nt36672a_ts_data },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, nvt_ts_spi_of_match);

static const struct spi_device_id nvt_ts_spi_id[] = {
	{ "nt36672a-ts", (kernel_ulong_t)&nvt_nt36672a_ts_data },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(spi, nvt_ts_spi_id);

static struct spi_driver nvt_ts_spi_driver = {
	.driver = {
		.name	= "novatek-nvt-ts-spi",
		.pm	= pm_sleep_ptr(&nvt_ts_pm_ops),
		.of_match_table = nvt_ts_spi_of_match,
	},
	.probe = nvt_ts_spi_probe,
	.id_table = nvt_ts_spi_id,
};
module_spi_driver(nvt_ts_spi_driver);

MODULE_DESCRIPTION("Novatek spi touchscreen driver");
MODULE_AUTHOR("Hans de Goede <hdegoede@redhat.com>");
MODULE_LICENSE("GPL");
