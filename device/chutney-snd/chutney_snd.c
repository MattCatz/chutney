// SPDX-License-Identifier: GPL-2.0
/*
 * chutney_snd: the Miyoo Mini Plus line out as an ALSA card.
 *
 * The block's only interrupt is "level below threshold", so the threshold is
 * reprogrammed at every tick to the level the ring holds when the DMA
 * reaches the next period boundary. The DAC and the speaker amp stay powered
 * from probe on, so stream start and stop are DMA-only, with no pop.
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/gpio.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <sound/control.h>
#include <sound/core.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/tlv.h>

#define MIU_BASE	0x20000000	/* CPU physical address of MIU address 0 */

/* RIU banks (mhal's HalBachWriteReg): 16-bit register N at +N*2, its
 * high byte at +N*2+1 */
#define BACH0_PHYS	0x1F2A0400	/* DMA, rates, mux, DPGA */
#define BACH1_PHYS	0x1F2A0600
#define BACH2_PHYS	0x1F2A0800
#define ATOP_PHYS	0x1F206800	/* the analog block's power bits */
#define CHIPTOP_PHYS	0x1F203C00	/* pad mux */
#define BANK_SIZE	0x200

#define REG_RATE	0x02		/* [7:4] the reader's rate, 0 = 8 kHz .. 8 = 48 kHz */
#define REG_MUX		0x06
#define  MUX_DMA_TO_DAC	0x0020		/* the reader feeds the DAC ("MMC1" mux) */
#define REG_DMA_INT	0x80
#define  RD_CLK		0x0002		/* the reader runs (HalAudDmaEnable's first step) */
#define  RD_INT_CLEAR	0x0100		/* pulse */
#define  RD_INT_EMPTY	0x0400		/* "data boundary" interrupt, unused here */
#define  RD_INT_ENABLE	0x2000		/* "level below threshold" interrupt */
#define REG_RD_CTRL	0x82
#define  RD_ADDR_LO	0x0fff		/* MIU address bits [14:3] */
#define  RD_LEVEL_LATCH	0x1000		/* hold while reading REG_RD_LEVEL */
#define  RD_TRIG	0x2000		/* toggle: add REG_RD_TRIG to the level */
#define  RD_RESET	0x4000		/* pulse */
#define  RD_ENABLE	0x8000
#define REG_RD_ADDR_HI	0x84		/* MIU address bits [29:15] */
#define REG_RD_SIZE	0x86		/* ring bytes >> 3 */
#define REG_RD_TRIG	0x88		/* bytes >> 3, taken on the RD_TRIG toggle */
#define REG_RD_THRESHOLD 0x8c		/* level >> 3 */
#define REG_RD_LEVEL	0x8e		/* level >> 3, latched */
#define REG_DMA_FLAGS	0x90
#define  RD_BELOW_THRESHOLD 0x0004
#define REG_RD_MONO	0xee
#define  RD_MONO	0xa000
#define REG_DPGA_CTRL	0x40
#define  DPGA_FADING	0x0032		/* cleared for a gain change without fading */
#define REG_DPGA_GAIN	0x42		/* [7:0] left, [15:8] right: -2 * dB, 0x7f mutes */
#define  DPGA_MUTE	0x7f

#define REG_ATOP_PD	0x06		/* power-down bits, 1 = off */
#define  ATOP_PD_DAC	0x0652
#define  ATOP_PD_REF	0x1800

#define RING_ALIGN	8
#define RING_MAX	(256 * 1024)	/* 16-bit size register in 8-byte units allows 512 KiB */

struct gpio_chip;
/* the kernel's own (drivers/sstar): the amp pad, and the MIU write pipe */
int MDrv_GPIO_PadVal_Set(u8 gpio, u32 mode);
int camdriver_gpio_direction_output(struct gpio_chip *chip, unsigned offset, int value);
void CamOsMiuPipeFlush(void);

#define GAIN_MIN	-60		/* dB, MI_AO_SetVolume's range; the control's floor is mute */
#define GAIN_MAX	30

enum { BACH0, BACH1, BACH2, ATOP, CHIPTOP, NBANKS };

static const phys_addr_t bank_phys[NBANKS] = {
	[BACH0] = BACH0_PHYS, [BACH1] = BACH1_PHYS, [BACH2] = BACH2_PHYS,
	[ATOP] = ATOP_PHYS, [CHIPTOP] = CHIPTOP_PHYS,
};

/* A read-modify-write at a byte offset into a bank, 8 or 16 bits wide */
struct bach_write {
	u8 bank;
	u16 off;
	u8 width;
	u16 mask;
	u16 val;
};

/*
 * mhal's MHAL_AUDIO_Init with this board's "sstar,audio" node, every write
 * in order; the amp goes off between the two. A register written more than
 * once carries in its mask the bits earlier writes set, at the values they set.
 */
static const struct bach_write bach_init_before_amp[] = {
	{ ATOP, 0x000, 8, 0x00ff, 0x0014 },
	{ ATOP, 0x001, 8, 0x00ff, 0x000a },
	{ ATOP, 0x004, 8, 0x00ff, 0x0030 },
	{ ATOP, 0x005, 8, 0x00ff, 0x0000 },
	{ ATOP, 0x008, 8, 0x00ff, 0x0080 },
	{ ATOP, 0x009, 8, 0x00ff, 0x0000 },
	{ ATOP, 0x00c, 8, 0x00ff, 0x0000 },
	{ ATOP, 0x00d, 8, 0x00ff, 0x0000 },
	{ ATOP, 0x010, 8, 0x00ff, 0x0000 },
	{ ATOP, 0x011, 8, 0x00ff, 0x0000 },
	{ ATOP, 0x014, 8, 0x00ff, 0x0077 },
	{ ATOP, 0x015, 8, 0x00ff, 0x0000 },
	{ ATOP, 0x018, 8, 0x00ff, 0x0000 },
	{ ATOP, 0x019, 8, 0x00ff, 0x0000 },
	{ ATOP, 0x01c, 8, 0x00ff, 0x0000 },
	{ ATOP, 0x01d, 8, 0x00ff, 0x0000 },
	{ ATOP, 0x020, 8, 0x00ff, 0x0000 },
	{ ATOP, 0x021, 8, 0x00ff, 0x0030 },
	{ ATOP, 0x048, 8, 0x00ff, 0x0000 },
	{ ATOP, 0x049, 8, 0x00ff, 0x0000 },
	{ ATOP, 0x00c, 16, 0xffff, 0x0025 },
	{ ATOP, 0x00c, 16, 0xffff, 0x0025 },
	{ ATOP, 0x00c, 16, 0xffff, 0x01a5 },
};

static const struct bach_write bach_init_after_amp[] = {
	{ ATOP, 0x00c, 16, 0xffff, 0x07f7 },
	{ ATOP, 0x014, 16, 0xffff, 0x0000 },
	{ BACH0, 0x000, 8, 0x00ff, 0x0000 },
	{ BACH0, 0x001, 8, 0x00ff, 0x0040 },
	{ BACH0, 0x000, 8, 0x00ff, 0x00ff },
	{ BACH0, 0x001, 8, 0x00ff, 0x0089 },
	{ BACH0, 0x004, 8, 0x00ff, 0x0088 },
	{ BACH0, 0x005, 8, 0x00ff, 0x00ff },
	{ BACH0, 0x008, 8, 0x00ff, 0x0003 },
	{ BACH0, 0x009, 8, 0x00ff, 0x0000 },
	{ BACH0, 0x00c, 8, 0x00ff, 0x00b4 },
	{ BACH0, 0x00d, 8, 0x00ff, 0x0019 },
	{ BACH0, 0x010, 8, 0x00ff, 0x0000 },
	{ BACH0, 0x011, 8, 0x00ff, 0x00f0 },
	{ BACH0, 0x014, 8, 0x00ff, 0x0000 },
	{ BACH0, 0x015, 8, 0x00ff, 0x0080 },
	{ BACH0, 0x018, 8, 0x00ff, 0x009a },
	{ BACH0, 0x019, 8, 0x00ff, 0x00c0 },
	{ BACH0, 0x01c, 8, 0x00ff, 0x005a },
	{ BACH0, 0x01d, 8, 0x00ff, 0x0055 },
	{ BACH0, 0x024, 8, 0x00ff, 0x0009 },
	{ BACH0, 0x025, 8, 0x00ff, 0x0002 },
	{ BACH0, 0x028, 8, 0x00ff, 0x0000 },
	{ BACH0, 0x029, 8, 0x00ff, 0x0000 },
	{ BACH0, 0x02c, 8, 0x00ff, 0x007d },
	{ BACH0, 0x02d, 8, 0x00ff, 0x0000 },
	{ BACH0, 0x074, 8, 0x00ff, 0x001d },
	{ BACH0, 0x075, 8, 0x00ff, 0x0002 },
	{ BACH0, 0x074, 8, 0x00ff, 0x0000 },
	{ BACH0, 0x075, 8, 0x00ff, 0x0000 },
	{ BACH1, 0x038, 8, 0x00ff, 0x0003 },
	{ BACH1, 0x039, 8, 0x00ff, 0x0000 },
	{ BACH1, 0x058, 8, 0x00ff, 0x0003 },
	{ BACH1, 0x039, 8, 0x00ff, 0x0000 },
	{ BACH0, 0x04c, 8, 0x00ff, 0x0000 },
	{ BACH0, 0x04d, 8, 0x00ff, 0x00d4 },
	{ BACH0, 0x090, 8, 0x00ff, 0x0007 },
	{ BACH0, 0x091, 8, 0x00ff, 0x0000 },
	{ BACH0, 0x0a0, 8, 0x00ff, 0x0007 },
	{ BACH0, 0x100, 8, 0x0080, 0x0080 },
	{ BACH0, 0x1dc, 8, 0x00ff, 0x0000 },
	{ BACH2, 0x018, 8, 0x00ff, 0x0000 },
	{ BACH2, 0x019, 8, 0x00ff, 0x0080 },
	{ BACH2, 0x018, 8, 0x00ff, 0x0000 },
	{ BACH2, 0x019, 8, 0x00ff, 0x0000 },
	{ BACH2, 0x004, 8, 0x00ff, 0x0021 },
	{ BACH2, 0x005, 8, 0x00ff, 0x0000 },
	{ BACH2, 0x00c, 8, 0x00ff, 0x0000 },
	{ BACH2, 0x00d, 8, 0x00ff, 0x0000 },
	{ BACH2, 0x010, 8, 0x00ff, 0x000a },
	{ BACH2, 0x011, 8, 0x00ff, 0x0000 },
	{ BACH2, 0x018, 8, 0x00ff, 0x001f },
	{ BACH2, 0x019, 8, 0x00ff, 0x0001 },
	{ BACH2, 0x040, 8, 0x00ff, 0x0000 },
	{ BACH2, 0x041, 8, 0x00ff, 0x0000 },
	{ BACH2, 0x044, 8, 0x00ff, 0x0001 },
	{ BACH2, 0x045, 8, 0x00ff, 0x0000 },
	{ BACH2, 0x048, 8, 0x00ff, 0x0000 },
	{ BACH2, 0x049, 8, 0x00ff, 0x0080 },
	{ BACH2, 0x04c, 8, 0x00ff, 0x0001 },
	{ BACH2, 0x04d, 8, 0x00ff, 0x0000 },
	{ BACH2, 0x050, 8, 0x00ff, 0x0000 },
	{ BACH2, 0x051, 8, 0x00ff, 0x0080 },
	{ BACH2, 0x080, 8, 0x00ff, 0x0001 },
	{ BACH2, 0x081, 8, 0x00ff, 0x0000 },
	{ BACH1, 0x13c, 8, 0x00ff, 0x0000 },
	{ BACH1, 0x13d, 8, 0x00ff, 0x0000 },
	{ BACH0, 0x110, 16, 0xffff, 0x0000 },
	{ BACH0, 0x130, 16, 0xffff, 0x0000 },
	{ BACH0, 0x100, 16, 0x0081, 0x0081 },
	{ BACH0, 0x100, 16, 0x0081, 0x0080 },
	{ BACH0, 0x100, 16, 0x0095, 0x0094 },
	{ BACH1, 0x12c, 16, 0x8000, 0x0000 },
	{ BACH1, 0x12c, 16, 0x8010, 0x0000 },
	{ BACH1, 0x12c, 16, 0x8011, 0x0001 },
	{ BACH0, 0x080, 16, 0x0007, 0x0007 },
	{ BACH0, 0x080, 16, 0x003f, 0x0037 },
	{ BACH0, 0x090, 16, 0xffff, 0x0007 },
	{ BACH0, 0x090, 16, 0xffff, 0x0037 },
	{ BACH0, 0x0a0, 16, 0x00ff, 0x0007 },
	{ BACH0, 0x0a0, 16, 0x00ff, 0x0037 },
	{ BACH0, 0x0c0, 16, 0x0007, 0x0007 },
	{ BACH0, 0x0c0, 16, 0x003f, 0x0037 },
	{ CHIPTOP, 0x03c, 16, 0x0200, 0x0000 },
	{ CHIPTOP, 0x03c, 16, 0x3200, 0x0000 },
	{ CHIPTOP, 0x03c, 16, 0x3200, 0x0000 },
	{ BACH1, 0x01c, 16, 0x0002, 0x0002 },
};

struct chutney_snd {
	struct device *dev;
	struct snd_card *card;
	struct snd_pcm_substream *substream;
	void __iomem *bank[NBANKS];
	void __iomem *bach;
	void __iomem *atop;
	u32 amp[2];			/* amp-gpio: the pad, and its level for on */
	spinlock_t lock;		/* the registers and the stream state below */
	int irq;
	void *ring;
	dma_addr_t ring_phys;
	size_t ring_bytes;
	size_t woff;			/* the next write's offset in the ring */
	u64 written;			/* bytes in the ring since prepare, 8-byte aligned */
	u64 boundary;			/* the next period boundary, bytes since prepare */
	size_t period_bytes;
	bool running;
	bool xrun;			/* the ring ran dry while running */
	int gain_db;
	u8 *bounce;			/* a period plus a tail */
	size_t bounce_bytes;
	size_t tail;			/* bounce[0..tail): the unaligned remainder of the last write */
};

static inline u16 bach_read(struct chutney_snd *c, unsigned reg)
{
	return readw(c->bach + reg * 2);
}

/* caller holds c->lock: every register here is read-modify-write */
static void bach_rmw(struct chutney_snd *c, unsigned reg, u16 mask, u16 val)
{
	writew((bach_read(c, reg) & ~mask) | (val & mask), c->bach + reg * 2);
}

static void atop_rmw(struct chutney_snd *c, unsigned reg, u16 mask, u16 val)
{
	u16 v = readw(c->atop + reg * 2);

	writew((v & ~mask) | (val & mask), c->atop + reg * 2);
}

static void bach_apply(struct chutney_snd *c, const struct bach_write *w, size_t n)
{
	for (; n--; w++) {
		void __iomem *a = c->bank[w->bank] + w->off;

		if (w->width == 8)
			writeb((readb(a) & ~w->mask) | w->val, a);
		else
			writew((readw(a) & ~w->mask) | w->val, a);
	}
}

/* caller holds c->lock */
static u32 ring_level(struct chutney_snd *c)
{
	u32 units;

	bach_rmw(c, REG_RD_CTRL, RD_LEVEL_LATCH, RD_LEVEL_LATCH);
	units = bach_read(c, REG_RD_LEVEL);
	bach_rmw(c, REG_RD_CTRL, RD_LEVEL_LATCH, 0);
	return units << 3;
}

/* caller holds c->lock. The flag is "level < threshold": the next boundary
 * is reached when the ring holds written - boundary bytes, so one unit
 * above that. With the boundary not yet written, the interrupt comes when
 * the ring runs dry, which is an underrun whichever way it happens. */
static void set_threshold(struct chutney_snd *c)
{
	u64 units = 1;

	if (c->written > c->boundary)
		units = (c->written - c->boundary) / 8 + 1;
	bach_rmw(c, REG_RD_THRESHOLD, 0xffff, min_t(u64, units, 0xffff));
}

/* caller holds c->lock */
static void rd_int_enable(struct chutney_snd *c, bool on)
{
	bach_rmw(c, REG_DMA_INT, RD_INT_ENABLE | RD_INT_EMPTY, on ? RD_INT_ENABLE : 0);
}

static irqreturn_t chutney_snd_irq(int irq, void *data)
{
	struct chutney_snd *c = data;
	struct snd_pcm_substream *ss;
	unsigned long flags;
	u32 level;

	spin_lock_irqsave(&c->lock, flags);
	if (!(bach_read(c, REG_DMA_INT) & RD_INT_ENABLE) ||
	    !(bach_read(c, REG_DMA_FLAGS) & RD_BELOW_THRESHOLD)) {
		spin_unlock_irqrestore(&c->lock, flags);
		return IRQ_NONE;
	}
	if (!c->running) {
		rd_int_enable(c, false);
		spin_unlock_irqrestore(&c->lock, flags);
		return IRQ_HANDLED;
	}
	level = ring_level(c);
	if (level == 0 || level > c->written) {
		/* dry, or the accounting is off: the pointer reports it */
		c->xrun = true;
		rd_int_enable(c, false);
	} else {
		u64 played = c->written - level;

		while (played >= c->boundary)
			c->boundary += c->period_bytes;
		set_threshold(c);	/* clears the flag: the line is level-sensitive */
	}
	ss = c->substream;
	spin_unlock_irqrestore(&c->lock, flags);
	snd_pcm_period_elapsed(ss);
	return IRQ_HANDLED;
}

static const struct snd_pcm_hardware chutney_snd_hw = {
	.info = SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_BLOCK_TRANSFER |
		SNDRV_PCM_INFO_PAUSE | SNDRV_PCM_INFO_RESUME,
	.formats = SNDRV_PCM_FMTBIT_S16_LE,
	.rates = SNDRV_PCM_RATE_8000 | SNDRV_PCM_RATE_11025 | SNDRV_PCM_RATE_16000 |
		 SNDRV_PCM_RATE_22050 | SNDRV_PCM_RATE_32000 | SNDRV_PCM_RATE_44100 |
		 SNDRV_PCM_RATE_48000,
	.rate_min = 8000,
	.rate_max = 48000,
	.channels_min = 1,
	.channels_max = 2,
	.buffer_bytes_max = RING_MAX,
	/* the DMA reads ahead of the level it reports: a 1 KB ring (SDL's two
	 * fragments of 512) underruns every period */
	.period_bytes_min = 2048,
	.period_bytes_max = RING_MAX / 2,
	.periods_min = 2,
	.periods_max = 1024,
};

static int chutney_snd_open(struct snd_pcm_substream *ss)
{
	struct chutney_snd *c = snd_pcm_substream_chip(ss);
	struct snd_pcm_runtime *rt = ss->runtime;
	int ret;

	rt->hw = chutney_snd_hw;
	/* 8-byte ring units: whole frames at every channel count */
	ret = snd_pcm_hw_constraint_step(rt, 0, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, 4);
	if (ret < 0)
		return ret;
	ret = snd_pcm_hw_constraint_step(rt, 0, SNDRV_PCM_HW_PARAM_BUFFER_SIZE, 4);
	if (ret < 0)
		return ret;
	c->substream = ss;
	return 0;
}

static int chutney_snd_close(struct snd_pcm_substream *ss)
{
	struct chutney_snd *c = snd_pcm_substream_chip(ss);

	c->substream = NULL;
	return 0;
}

/* REG_RATE's index; the block's 11K/22K/44K entries take the odd rates */
static int rate_index(unsigned rate)
{
	static const unsigned rates[] = { 8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000 };
	int i;

	for (i = 0; i < ARRAY_SIZE(rates); i++)
		if (rates[i] == rate)
			return i;
	return -EINVAL;
}

static void ring_free(struct chutney_snd *c)
{
	if (!c->ring)
		return;
	dma_free_coherent(c->dev, c->ring_bytes, c->ring, c->ring_phys);
	c->ring = NULL;
	kfree(c->bounce);
	c->bounce = NULL;
}

static int chutney_snd_hw_params(struct snd_pcm_substream *ss,
				 struct snd_pcm_hw_params *params)
{
	struct chutney_snd *c = snd_pcm_substream_chip(ss);
	size_t bytes = params_buffer_bytes(params);
	size_t period = params_period_bytes(params);
	int rate = rate_index(params_rate(params));
	unsigned long flags;
	u32 miu;

	if (rate < 0)
		return rate;
	ring_free(c);
	c->ring_bytes = ALIGN(bytes, RING_ALIGN);
	c->ring = dma_alloc_coherent(c->dev, c->ring_bytes, &c->ring_phys, GFP_KERNEL);
	if (!c->ring)
		return -ENOMEM;
	c->bounce_bytes = period + 8;
	c->bounce = kmalloc(c->bounce_bytes, GFP_KERNEL);
	if (!c->bounce) {
		ring_free(c);
		return -ENOMEM;
	}
	miu = c->ring_phys - MIU_BASE;
	spin_lock_irqsave(&c->lock, flags);
	bach_rmw(c, REG_RD_CTRL, RD_ADDR_LO, miu >> 3);
	bach_rmw(c, REG_RD_ADDR_HI, 0x7fff, miu >> 15);
	bach_rmw(c, REG_RD_SIZE, 0xffff, c->ring_bytes >> 3);
	bach_rmw(c, REG_RATE, 0xf0, rate << 4);
	bach_rmw(c, REG_RD_MONO, RD_MONO, params_channels(params) == 1 ? RD_MONO : 0);
	spin_unlock_irqrestore(&c->lock, flags);
	return 0;
}

static int chutney_snd_hw_free(struct snd_pcm_substream *ss)
{
	struct chutney_snd *c = snd_pcm_substream_chip(ss);

	ring_free(c);
	return 0;
}

/* caller holds c->lock */
static void dma_stop(struct chutney_snd *c)
{
	rd_int_enable(c, false);
	bach_rmw(c, REG_RD_CTRL, RD_ENABLE, 0);
	bach_rmw(c, REG_DMA_INT, RD_CLK, 0);
	bach_rmw(c, REG_RD_CTRL, RD_TRIG, 0);
	bach_rmw(c, REG_RD_CTRL, RD_RESET, RD_RESET);
	bach_rmw(c, REG_RD_CTRL, RD_RESET, 0);
}

static int chutney_snd_prepare(struct snd_pcm_substream *ss)
{
	struct chutney_snd *c = snd_pcm_substream_chip(ss);
	struct snd_pcm_runtime *rt = ss->runtime;
	unsigned long flags;

	spin_lock_irqsave(&c->lock, flags);
	c->running = false;
	dma_stop(c);
	c->written = 0;
	c->woff = 0;
	c->tail = 0;
	c->xrun = false;
	c->period_bytes = frames_to_bytes(rt, rt->period_size);
	c->boundary = c->period_bytes;
	set_threshold(c);
	spin_unlock_irqrestore(&c->lock, flags);
	memset(c->ring, 0, c->ring_bytes);
	return 0;
}

static int chutney_snd_trigger(struct snd_pcm_substream *ss, int cmd)
{
	struct chutney_snd *c = snd_pcm_substream_chip(ss);
	unsigned long flags;

	spin_lock_irqsave(&c->lock, flags);
	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
		bach_rmw(c, REG_DMA_INT, RD_INT_CLEAR, RD_INT_CLEAR);
		bach_rmw(c, REG_DMA_INT, RD_INT_CLEAR, 0);
		/* fall through */
	case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
	case SNDRV_PCM_TRIGGER_RESUME:
		bach_rmw(c, REG_DMA_INT, RD_CLK, RD_CLK);
		udelay(10);
		bach_rmw(c, REG_RD_CTRL, RD_ENABLE, RD_ENABLE);
		c->running = true;
		set_threshold(c);
		rd_int_enable(c, true);
		break;
	case SNDRV_PCM_TRIGGER_STOP:
		c->running = false;
		dma_stop(c);
		break;
	case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
	case SNDRV_PCM_TRIGGER_SUSPEND:
		c->running = false;
		rd_int_enable(c, false);
		bach_rmw(c, REG_RD_CTRL, RD_ENABLE, 0);
		bach_rmw(c, REG_DMA_INT, RD_CLK, 0);
		break;
	default:
		spin_unlock_irqrestore(&c->lock, flags);
		return -EINVAL;
	}
	spin_unlock_irqrestore(&c->lock, flags);
	return 0;
}

/* The level counts down to zero and the DMA then stops: an empty ring is
 * an underrun, not a position. */
static snd_pcm_uframes_t chutney_snd_pointer(struct snd_pcm_substream *ss)
{
	struct chutney_snd *c = snd_pcm_substream_chip(ss);
	struct snd_pcm_runtime *rt = ss->runtime;
	unsigned long flags;
	u64 played;
	u32 level;
	bool bad;

	spin_lock_irqsave(&c->lock, flags);
	level = ring_level(c);
	bad = c->xrun || level == 0 || level > c->written;
	played = c->written - level;
	spin_unlock_irqrestore(&c->lock, flags);
	if (bad)
		return SNDRV_PCM_POS_XRUN;
	return bytes_to_frames(rt, do_div(played, frames_to_bytes(rt, rt->buffer_size)));
}

/* bytes is a multiple of 8. ALSA waited for the room. */
static void ring_write(struct chutney_snd *c, const void *buf, size_t bytes)
{
	size_t first = min(bytes, c->ring_bytes - c->woff);
	unsigned long flags;

	memcpy(c->ring + c->woff, buf, first);
	if (bytes > first)
		memcpy(c->ring, buf + first, bytes - first);
	c->woff = (c->woff + bytes) % c->ring_bytes;
	CamOsMiuPipeFlush();
	spin_lock_irqsave(&c->lock, flags);
	bach_rmw(c, REG_RD_TRIG, 0xffff, bytes >> 3);
	bach_rmw(c, REG_RD_CTRL, RD_TRIG, ~bach_read(c, REG_RD_CTRL));
	c->written += bytes;
	set_threshold(c);
	if (c->running && !c->xrun)
		rd_int_enable(c, true);
	spin_unlock_irqrestore(&c->lock, flags);
}

/* The ring is append-only, so pos is the sequence ALSA writes in. The
 * remainder below 8 bytes waits in the bounce buffer for the next write. */
static int chutney_snd_copy(struct snd_pcm_substream *ss, int channel,
			    snd_pcm_uframes_t pos, void __user *buf,
			    snd_pcm_uframes_t count)
{
	struct chutney_snd *c = snd_pcm_substream_chip(ss);
	size_t bytes = frames_to_bytes(ss->runtime, count);

	while (bytes) {
		size_t n = min(bytes, c->bounce_bytes - c->tail);
		size_t total = c->tail + n, aligned = total & ~(size_t)7;

		if (copy_from_user(c->bounce + c->tail, buf, n))
			return -EFAULT;
		if (aligned)
			ring_write(c, c->bounce, aligned);
		c->tail = total - aligned;
		if (c->tail)
			memmove(c->bounce, c->bounce + aligned, c->tail);
		buf += n;
		bytes -= n;
	}
	return 0;
}

/* ALSA's silence fill zeroes the ring ahead of the data, where the
 * application writes next. The ring is append-only: zeros written here
 * would play before that data instead of under it. */
static int chutney_snd_silence(struct snd_pcm_substream *ss, int channel,
			       snd_pcm_uframes_t pos, snd_pcm_uframes_t count)
{
	return 0;
}

static const struct snd_pcm_ops chutney_snd_ops = {
	.open = chutney_snd_open,
	.close = chutney_snd_close,
	.ioctl = snd_pcm_lib_ioctl,
	.hw_params = chutney_snd_hw_params,
	.hw_free = chutney_snd_hw_free,
	.prepare = chutney_snd_prepare,
	.trigger = chutney_snd_trigger,
	.pointer = chutney_snd_pointer,
	.copy = chutney_snd_copy,
	.silence = chutney_snd_silence,
};

static int set_gain(struct chutney_snd *c, int db)
{
	u16 code = db <= GAIN_MIN ? DPGA_MUTE : (u8)(-2 * db);
	unsigned long flags;

	spin_lock_irqsave(&c->lock, flags);
	bach_rmw(c, REG_DPGA_CTRL, DPGA_FADING, 0);
	bach_rmw(c, REG_DPGA_GAIN, 0xffff, code | code << 8);
	spin_unlock_irqrestore(&c->lock, flags);
	c->gain_db = db;
	return 0;
}

static int gain_info(struct snd_kcontrol *k, struct snd_ctl_elem_info *i)
{
	i->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	i->count = 1;
	i->value.integer.min = 0;
	i->value.integer.max = GAIN_MAX - GAIN_MIN;
	return 0;
}

static int gain_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *v)
{
	struct chutney_snd *c = snd_kcontrol_chip(k);

	v->value.integer.value[0] = c->gain_db - GAIN_MIN;
	return 0;
}

static int gain_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *v)
{
	struct chutney_snd *c = snd_kcontrol_chip(k);
	long db = v->value.integer.value[0] + GAIN_MIN;

	if (db < GAIN_MIN || db > GAIN_MAX)
		return -EINVAL;
	if (db == c->gain_db)
		return 0;
	return set_gain(c, db) ?: 1;
}

static const DECLARE_TLV_DB_SCALE(gain_tlv, GAIN_MIN * 100, 100, 1);

static const struct snd_kcontrol_new gain_control = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "Master Playback Volume",
	.access = SNDRV_CTL_ELEM_ACCESS_READWRITE | SNDRV_CTL_ELEM_ACCESS_TLV_READ,
	.info = gain_info,
	.get = gain_get,
	.put = gain_put,
	.tlv.p = gain_tlv,
};

static void clk_off(void *clk)
{
	clk_disable_unprepare(clk);
}

/* mhal's DrvAudInit, in its order. */
static int block_init(struct chutney_snd *c)
{
	struct clk *clk;
	int ret;

	if (of_property_read_u32_array(c->dev->of_node, "amp-gpio", c->amp, 2)) {
		dev_err(c->dev, "no amp-gpio in the sound node\n");
		return -EINVAL;
	}
	ret = devm_gpio_request(c->dev, c->amp[0], "amp-gpio");
	if (ret)
		return ret;
	clk = devm_clk_get(c->dev, NULL);
	if (IS_ERR(clk))
		return PTR_ERR(clk);
	ret = clk_prepare_enable(clk);
	if (ret)
		return ret;
	ret = devm_add_action_or_reset(c->dev, clk_off, clk);
	if (ret)
		return ret;
	MDrv_GPIO_PadVal_Set(c->amp[0], 0);
	bach_apply(c, bach_init_before_amp, ARRAY_SIZE(bach_init_before_amp));
	camdriver_gpio_direction_output(NULL, c->amp[0], !c->amp[1]);
	bach_apply(c, bach_init_after_amp, ARRAY_SIZE(bach_init_after_amp));
	return 0;
}

/* The DAC's reference and output on, then the amp; left on for good. */
static void analog_on(struct chutney_snd *c)
{
	atop_rmw(c, REG_ATOP_PD, ATOP_PD_REF, 0);
	atop_rmw(c, REG_ATOP_PD, ATOP_PD_DAC, 0);
	msleep(10);
	camdriver_gpio_direction_output(NULL, c->amp[0], c->amp[1]);
}

static int chutney_snd_probe(struct platform_device *pdev)
{
	struct chutney_snd *c;
	struct snd_pcm *pcm;
	unsigned long flags;
	int i, ret;

	c = devm_kzalloc(&pdev->dev, sizeof(*c), GFP_KERNEL);
	if (!c)
		return -ENOMEM;
	c->dev = &pdev->dev;
	spin_lock_init(&c->lock);
	for (i = 0; i < NBANKS; i++) {
		c->bank[i] = devm_ioremap(&pdev->dev, bank_phys[i], BANK_SIZE);
		if (!c->bank[i])
			return -ENOMEM;
	}
	c->bach = c->bank[BACH0];
	c->atop = c->bank[ATOP];
	c->irq = platform_get_irq(pdev, 0);
	if (c->irq < 0)
		return c->irq;
	ret = block_init(c);
	if (ret)
		return ret;
	spin_lock_irqsave(&c->lock, flags);
	dma_stop(c);
	bach_rmw(c, REG_MUX, MUX_DMA_TO_DAC, MUX_DMA_TO_DAC);
	spin_unlock_irqrestore(&c->lock, flags);
	analog_on(c);
	ret = devm_request_irq(&pdev->dev, c->irq, chutney_snd_irq, 0, "chutney-snd", c);
	if (ret)
		return ret;
	ret = snd_card_new(&pdev->dev, -1, "chutney", THIS_MODULE, 0, &c->card);
	if (ret)
		return ret;
	c->card->private_data = c;
	strlcpy(c->card->driver, "chutney_snd", sizeof(c->card->driver));
	strlcpy(c->card->shortname, "Miyoo Mini Plus", sizeof(c->card->shortname));
	strlcpy(c->card->longname, "Miyoo Mini Plus line out", sizeof(c->card->longname));
	ret = snd_pcm_new(c->card, "line out", 0, 1, 0, &pcm);
	if (ret)
		goto err;
	pcm->private_data = c;
	strlcpy(pcm->name, "line out", sizeof(pcm->name));
	snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_PLAYBACK, &chutney_snd_ops);
	ret = snd_ctl_add(c->card, snd_ctl_new1(&gain_control, c));
	if (ret)
		goto err;
	ret = set_gain(c, 0);
	if (ret)
		goto err;
	ret = snd_card_register(c->card);
	if (ret)
		goto err;
	platform_set_drvdata(pdev, c);
	dev_info(&pdev->dev, "line out on irq %d\n", c->irq);
	return 0;
err:
	snd_card_free(c->card);
	return ret;
}

static int chutney_snd_remove(struct platform_device *pdev)
{
	struct chutney_snd *c = platform_get_drvdata(pdev);
	unsigned long flags;

	snd_card_free(c->card);
	spin_lock_irqsave(&c->lock, flags);
	dma_stop(c);
	spin_unlock_irqrestore(&c->lock, flags);
	ring_free(c);
	return 0;
}

static const struct of_device_id chutney_snd_of_match[] = {
	{ .compatible = "sstar,audio" },
	{ }
};
MODULE_DEVICE_TABLE(of, chutney_snd_of_match);

static struct platform_driver chutney_snd_driver = {
	.probe = chutney_snd_probe,
	.remove = chutney_snd_remove,
	.driver = {
		.name = "chutney-snd",
		.of_match_table = chutney_snd_of_match,
	},
};
module_platform_driver(chutney_snd_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Miyoo Mini Plus line out on the Bach reader DMA");
