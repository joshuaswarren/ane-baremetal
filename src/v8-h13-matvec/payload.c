/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * BMN-02: bare-metal fp16 matvec on the Apple ANE, no OS, no ASC firmware.
 *
 * Program: fixtures/h14-anec/matvec (y[1,256] = x[1,256] . W[256,256], fp16,
 * M=1 K=256 N=256, H14-format anec). Generation note: this object is
 * H14-format; T6001/T8103 engines are H13-generation, so this build is a
 * plumbing/queue diagnostic — the H14 microcode is not expected to execute
 * on an H13 engine (see the run report).
 *
 * Buffers (io ids from the matvec anec/operation descriptors):
 *   id 0 = cmd+td+krn (bar0/bar1), id 4 = output 16 KiB (bar4),
 *   id 5 = input 16 KiB (bar5: 256 fp16 x + zero padding to 0x4000).
 * x[k] = ((37k + 11) mod 257 - 128)/128 with residue 0 -> +1/128
 * (the ladder's deterministic input; exact in fp16, never zero).
 * The output's first 256 fp16 are y, the rest must stay zero, and the
 * whole 16 KiB surface is dumped as hex so the host can digest it.
 */

#include <stdint.h>
#include <stddef.h>
#include "regs.h"

/* Build identity: the Makefile patches this slot (the final 64 bytes of
 * the flat image) with sha256(image[:-64]); the banner prints the first
 * 16 hex chars, and any capture can be verified offline by recomputing
 * sha256 over the image without its final 64 bytes. */
extern const uint8_t build_sha_slot[64];

#define LO32(x)		((uint32_t)(uintptr_t)(x))

/* ---------- MMIO ---------- */

static inline void mmio_w(uintptr_t base, uint32_t off, uint32_t v)
{
	__asm__ volatile("str %w0, [%1]" :: "r"(v), "r"(base + off) : "memory");
}
static inline uint32_t mmio_r(uintptr_t base, uint32_t off)
{
	uint32_t v;
	__asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(base + off) : "memory");
	return v;
}

static inline void dsb(void) { __asm__ volatile("dsb sy" ::: "memory"); }
static inline void isb(void) { __asm__ volatile("isb" ::: "memory"); }

static unsigned long cache_line(void)
{
	unsigned long ctr;
	__asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
	return 16UL << ((ctr >> 16) & 0xf);	/* DminLine: log2(words) */
}

static void dc_op_range(void *p, size_t n, int clean)
{
	uintptr_t s = (uintptr_t)p & ~(cache_line() - 1);
	uintptr_t e = (uintptr_t)p + n;
	for (; s < e; s += cache_line()) {
		if (clean)
			__asm__ volatile("dc cvac, %0" :: "r"(s) : "memory");
		else
			__asm__ volatile("dc ivac, %0" :: "r"(s) : "memory");
	}
	dsb();
}

/* ---------- uart ---------- */

#ifndef UART_BASE
#define UART_BASE 0x235200000UL
#endif

static void uart_putc(char c)
{
	uint64_t n = 0;
	while (!(mmio_r(UART_BASE, UART_UTRSTAT) & UART_UTRSTAT_TXE)) {
		if (++n > (1UL << 22))
			return;			/* uart absent/hung: drop */
	}
	mmio_w(UART_BASE, UART_TXDATA, (uint8_t)c);
}

static void puts_(const char *s)
{
	while (*s) {
		if (*s == '\n')
			uart_putc('\r');
		uart_putc(*s++);
	}
}
static void put_hex(uint64_t v, int digits)
{
	const char *h = "0123456789abcdef";
	for (int i = digits - 1; i >= 0; i--)
		uart_putc(h[(v >> (i * 4)) & 0xf]);
}
static void put_u32(uint32_t v) { put_hex(v, 8); }
static void put_u16(uint16_t v) { put_hex(v, 4); }
static void put_dec(uint32_t v)
{
	char b[10];
	int i = 0;
	do { b[i++] = '0' + v % 10; v /= 10; } while (v);
	while (i) uart_putc(b[--i]);
}

/* ---------- libc bits ---------- */

static void *memcpy_(void *d, const void *s, size_t n)
{
	uint8_t *dd = d;
	const uint8_t *ss = s;
	for (size_t i = 0; i < n; i++) dd[i] = ss[i];
	return d;
}
static void *memset_(void *d, int c, size_t n)
{
	uint8_t *dd = d;
	for (size_t i = 0; i < n; i++) dd[i] = (uint8_t)c;
	return d;
}

/* the build-sha trailer: placed last in the flat image via .sha.data */
const uint8_t build_sha_slot[64] __attribute__((section(".sha.data"), used)) = {0};

/* the H13 matvec anec (529,024 bytes): header + task stream + the 512x512
 * packed weights (the constant section at file offset 0x1280). The payload
 * = the loader: the whole blob is DART-mapped as the content region
 * (channel 0) and the task's DMA reads its bytes in place. */
extern const uint8_t anec2_blob_start[], anec2_blob_end[];

/* ---------- buffers (bss; VA == PA under the flat map) ----------
 * T6001 uses 16K DART2 pages and 16K alignment; T8103 uses 4K Gen1 pages.
 * Sizes are the matvec maxima (cmd surface = td(s) + krn(128 KiB) + pad). */

/* the loader window (both chips): one contiguous 37-tile iova region at
 * 0x10000000. ch0 = [base, +33 tiles) = the anec blob (header+stream+
 * weights); ch4 = [base+33 tiles, +2 tiles) = the output surface;
 * ch5 = [base+35 tiles, +2 tiles) = the input surface. On T8103 each
 * 16K tile = four 4K Gen1 pages (the map loop handles the sub-pages). */
#define LOADER_BASE	0x10000000U
#define CH0_OFF		0U
#define CH4_OFF		(33U * 16384U)		/* 0x84000 */
#define CH5_OFF		(35U * 16384U)		/* 0x8c000 */

#ifdef CHIP_T6001
#define BUF_ALIGN 16384
__attribute__((aligned(16384))) static uint64_t dart_root[2048];
__attribute__((aligned(16384))) static uint64_t dart_l2[2048];
__attribute__((aligned(16384))) static uint64_t dart_root1[2048];
__attribute__((aligned(16384))) static uint64_t dart_l2ws[2048];
__attribute__((aligned(16384))) static uint8_t ws_scratch[32U * 1024U * 1024U];
#else
#define BUF_ALIGN 4096
#define IOVA_BTSP	0x00010000U
#define IOVA_CMD	0x00011000U	/* 36 4K pages */
#define IOVA_IN0	0x00036000U
#define IOVA_OUT	0x0003a000U
#define IOVA_IN1	0x0003e000U
__attribute__((aligned(4096))) static uint64_t dart_mid[512];
__attribute__((aligned(4096))) static uint64_t dart_leaf[512];
#endif

__attribute__((aligned(BUF_ALIGN))) static uint8_t buf_btsp[4096];
__attribute__((aligned(BUF_ALIGN))) static uint8_t buf_cmd[147456];
__attribute__((aligned(BUF_ALIGN))) static uint8_t buf_in0[32768];
__attribute__((aligned(BUF_ALIGN))) static uint8_t buf_out[32768];
__attribute__((aligned(BUF_ALIGN))) static uint8_t buf_in1[16384];

/* ---------- the embedded matvec program ---------- */

extern const uint8_t anec_blob_start[], anec_blob_end[];

struct anec_hdr {
	uint64_t size;
	uint32_t td_size;
	uint32_t td_count;
	uint64_t tsk_size;
	uint64_t krn_size;
	uint32_t src_count;
	uint32_t dst_count;
	uint32_t tiles[0x20];
	uint64_t nchw[0x20][6];
};

#define ANEC_HEADER_BYTES	4096	/* on-disk header page */

/* ---------- the deterministic input (the ladder's rule) ---------- */

static void fill_input(void)
{
	memset_(buf_in0, 0, sizeof buf_in0);
	memset_(buf_out, 0, sizeof buf_out);
	/* x[k] = ((37k + 11) mod 257 - 128)/128, residue 0 -> +1/128;
	 * 256 fp16 at the front of the 16 KiB input surface, then pad.
	 * r/128 is an exact binary fraction, so the fp16 encoding is pure
	 * integer math (no FPU: -mgeneral-regs-only). */
	for (int k = 0; k < 256; k++) {
		int r = (37 * k + 11) % 257 - 128;
		int sign = 0, e = -1, frac;
		unsigned h;
		if (r < 0) { sign = 0x8000; r = -r; }
		if (r == 0) {
			h = 0x2000;		/* 1/128 = 2^-7 */
		} else {
			while ((1 << (e + 1)) <= r) e++;
			frac = ((r - (1 << e)) << 10) >> e;
			h = sign | ((e + 8) << 10) | frac;
		}
		*(uint16_t *)(buf_in0 + 2 * (unsigned)k) = (uint16_t)h;
	}
}

/* ---------- pmgr ---------- */

static int pmgr_on(uint32_t off)
{
	uint32_t w = mmio_r(PMGR_BASE, off);
	w &= ~(PMGR_DEV_DISABLE | PMGR_PS_RESET | PMGR_AUTO_ENABLE |
	       PMGR_PS_FLAGS | PMGR_BUSY | PMGR_PS_TARGET);
	w |= PMGR_PS_ACTIVE;			/* target */
	mmio_w(PMGR_BASE, off, w);
	for (uint64_t t = 0; t < (1UL << 24); t++) {
		w = mmio_r(PMGR_BASE, off);
		if ((w & PMGR_PS_ACTUAL) == (PMGR_PS_ACTIVE << 4))
			return w & PMGR_BUSY ? -2 : 0;	/* busy latch note */
	}
	return -1;
}

static int power_chain(void)
{
	for (unsigned i = 0; i < sizeof(PMGR_CHAIN) / sizeof(PMGR_CHAIN[0]); i++) {
		int rc = pmgr_on(PMGR_CHAIN[i]);
		puts_("  pmgr 0x");
		put_hex(PMGR_CHAIN[i], 5);
		puts_(" word 0x");
		put_u32(mmio_r(PMGR_BASE, PMGR_CHAIN[i]));
		if (rc) {
			puts_(" rc=");
			put_dec((uint32_t)(-rc));
			puts_("\n");
			return -1;
		}
		puts_("\n");
	}
	return 0;
}

/* ---------- dart tables ---------- */

#ifdef CHIP_T6001
/* DART2 (apple,t6000-dart), 16K pages: TTBR[iova37:36] -> root[iova>>25]
 * -> l2[iova24:14] -> 16K leaf. PTE: pa>>14 in GENMASK(39,10) | SP_END. */
static void dart_map(uint32_t iova, uintptr_t pa)
{
	dart_l2[(iova >> 14) & 0x7ff] = ((uint64_t)pa >> 14 << 10) |
					0xfffULL << 40 | 1ULL;
}

static void dart_setup_windows(void)
{
#ifdef CHIP_T6001
	/* root0[0] -> the buffer l2; root0[0x3F] -> the ws leaf table;
	 * root1[0x3F] -> the same (kept for the idx1 ttbr slots). */
	dart_root[0] = ((uint64_t)(uintptr_t)dart_l2 >> 14 << 10) | 1ULL;
	dart_root[0x3F] = ((uint64_t)(uintptr_t)dart_l2ws >> 14 << 10) | 1ULL;
	dart_root1[0x3F] = ((uint64_t)(uintptr_t)dart_l2ws >> 14 << 10) | 1ULL;
	dc_op_range(dart_root, sizeof dart_root, 1);
	dc_op_range(dart_l2, sizeof dart_l2, 1);
	dc_op_range(dart_root1, sizeof dart_root1, 1);
	dc_op_range(dart_l2ws, sizeof dart_l2ws, 1);
#else
	dart_mid[0] = ((uintptr_t)dart_leaf & DART_PTE_ADDR_MASK) |
		      DART_PTE_SUBPAGE_END | DART_PTE_VALID;
	dc_op_range(dart_leaf, sizeof dart_leaf, 1);
	dc_op_range(dart_mid, sizeof dart_mid, 1);
#endif
}
#else
/* Gen1 (apple,t8020-style) 4K pages: leaf = pa[35:12] | SP_END | VALID,
 * index iova[20:12], mid[29:21], ttbr[31:30]; all our iovas use ttbr[0],
 * mid[0]. The workspace window is flat-mapped like any other buffer. */
static void dart_map(uint32_t iova, uintptr_t pa)
{
	uint32_t leaf_idx = (iova >> 12) & 0x1ff;
	dart_leaf[leaf_idx] = (pa & DART_PTE_ADDR_MASK) |
			      DART_PTE_SUBPAGE_END | DART_PTE_VALID;
}

static void dart_setup_windows(void)
{
	dart_mid[0] = ((uintptr_t)dart_leaf & DART_PTE_ADDR_MASK) |
		      DART_PTE_SUBPAGE_END | DART_PTE_VALID;
	dc_op_range(dart_leaf, sizeof dart_leaf, 1);
	dc_op_range(dart_mid, sizeof dart_mid, 1);
}
#endif

static int dart_setup(uintptr_t base)
{
#ifdef CHIP_T6001
	/* blanket: all 16 sids x TTBR idx0/idx1 -> root0/root1 */
	{
		uint32_t sid, idx;
		const uintptr_t r0 = (uintptr_t)dart_root >> 12;
		const uintptr_t r1 = (uintptr_t)dart_root1 >> 12;
		for (sid = 0; sid < 16; sid++)
			for (idx = 0; idx < 2; idx++)
				mmio_w(base, DART_TTBR + (4 * sid + idx) * 4,
				       0x80000000u | (uint32_t)(idx ? r1 : r0));
	}
#else
	mmio_w(base, DART_TTBR + 0 * 4,
	       DART_TTBR_VALID | (LO32(dart_mid) >> DART_TTBR_SHIFT));
#endif
	mmio_w(base, DART_TCR + 0 * 4, DART_TCR_TRANSLATE);
#ifdef CHIP_T6001
	/* the TCR is per-stream; every stream gets translate-enable */
	{
		uint32_t sid;
		for (sid = 1; sid < 16; sid++)
			mmio_w(base, DART_TCR + 4 * sid, DART_TCR_TRANSLATE);
	}
	mmio_w(base, DART_STREAMS_ENABLE,
	       mmio_r(base, DART_STREAMS_ENABLE) | 0xffffu);
#else
	mmio_w(base, DART_STREAMS_ENABLE,
	       mmio_r(base, DART_STREAMS_ENABLE) | 1U);
#endif
	dsb();
	mmio_w(base, DART_STREAM_SELECT, 1U);
	mmio_w(base, DART_STREAM_COMMAND, DART_STREAM_CMD_INVAL);
	for (uint64_t t = 0; t < (1UL << 20); t++) {
		if (!(mmio_r(base, DART_STREAM_COMMAND) &
		      DART_STREAM_CMD_BUSY))
			return 0;
	}
	return -1;
}

static int dart_faulted(uintptr_t base)
{
	return mmio_r(base, DART_ERROR) & DART_ERROR_FLAG;
}

/* ---------- the workspace window (t6001; flat on t8103) ---------- */

static void map_workspace(void)
{
#ifdef CHIP_T6001
	/* the microcode workspace window: every root0 slot the region
	 * [WS_IOVA, WS_IOVA + sizeof(ws_scratch)) touches gets the l2ws
	 * leaf table; l2ws pages map the ws_scratch pages so iova
	 * (WS_IOVA + off) resolves to ws_scratch + off. L1 index is
	 * iova>>25 (aura dart.c dart_map_page). Entries outside the
	 * window stay zero (loud fault). */
	const uint64_t ws_iova = WS_IOVA;
	const uint64_t ws_end = ws_iova + sizeof(ws_scratch);
	uint32_t slot, i;
	for (slot = ws_iova >> 25; slot <= ((ws_end - 1) >> 25); slot++) {
		dart_root[slot] = ((uint64_t)(uintptr_t)dart_l2ws >> 14 << 10) | 1ULL;
		for (i = 0; i < 2048; i++) {
			uint64_t page_iova = ((uint64_t)slot << 25) + ((uint64_t)i << 14);
			if (page_iova < ws_iova || page_iova >= ws_end) {
				dart_l2ws[i] = 0;
				continue;
			}
			dart_l2ws[i] = ((((uint64_t)(uintptr_t)ws_scratch) +
					 (page_iova - ws_iova)) >> 14 << 10) | 1ULL;
		}
	}
	dc_op_range(dart_root, sizeof dart_root, 1);
	dc_op_range(dart_l2ws, sizeof dart_l2ws, 1);
#else
	/* T8103 Gen1 is a flat window; nothing beyond the buffer tables. */
#endif
}

/* ---------- engine ---------- */

static void tm_enable(void)
{
	mmio_w(ANE_TM, TM_TQ_EN, mmio_r(ANE_TM, TM_TQ_EN) | 0x1000);
	for (int q = 0; q < ANE_TQ_COUNT; q++)
		mmio_w(ANE_TQ, TQ_PRTY(q), TQ_PRTY_TABLE[q]);
	mmio_w(ANE_TM, TM_IRQ_EN1, 0x4000000);
	mmio_w(ANE_TM, TM_IRQ_EN2, 0x6);
	dsb();
}

#define EXPECT_INFO	(0x05000000U | (ANE_FIFO_NID << 16))

/* Drain one IRQ event line; return nonzero if a line's count overflowed. */
static int drain_events(uint32_t *finished, uint32_t want_info,
			uint32_t td_count)
{
	for (int line = 0; line < 2; line++) {
		uint32_t count = mmio_r(ANE_TM, TM_IRQ_EVTC(line));
		if (count > 64)
			return -1;
		for (uint32_t n = 0; n < count; n++) {
			uint32_t info = mmio_r(ANE_TM, TM_IRQ_INFO(line));
			mmio_r(ANE_TM, TM_IRQ_UNK1(line));
			mmio_r(ANE_TM, TM_IRQ_TMST(line));
			mmio_r(ANE_TM, TM_IRQ_UNK2(line));
			if (info == (want_info | (td_count - 1)))
				*finished |= 1U << line;
		}
	}
	mmio_w(ANE_TM, TM_IRQ_ACK, mmio_r(ANE_TM, TM_IRQ_ACK) | 2);
	return 0;
}

/* ---------- framebuffer result display (t6001) ---------- */


int payload_main(void)
{
	static const char hexdigits[] = "0123456789abcdef";
	int hi;
	const struct anec_hdr *h = (const struct anec_hdr *)anec_blob_start;

	puts_("\nbmn04 ane-matvec " CHIP_NAME " payload\n");
#ifdef CHIP_T6001
	puts_("build-sha:");
	for (hi = 0; hi < 8; hi++) {
		uart_putc(hexdigits[build_sha_slot[hi] >> 4]);
		uart_putc(hexdigits[build_sha_slot[hi] & 15]);
	}
	puts_("\n");
#endif

	/* anec header print (no gate: this build is the plumbing/queue
	 * diagnostic for the H14 matvec object) */
	puts_("anec size=");
	put_dec((uint32_t)h->size);
	puts_(" td_size=");
	put_dec(h->td_size);
	puts_(" td_count=");
	put_dec(h->td_count);
	puts_(" tsk_size=");
	put_dec((uint32_t)h->tsk_size);
	puts_(" krn_size=");
	put_dec((uint32_t)h->krn_size);
	puts_("\n");

	/* 1. power chain, parents first */
	puts_("pmgr chain:\n");
	if (power_chain()) {
		puts_("power-up failed; abort\n");
		return -1;
	}

	/* 2. dart tables: the loader window maps 37 tiles: pages 0-32 =
	 * the anec blob (the content, channel 0); 33-34 = the output
	 * surface (channel 4); 35-36 = the input surface (channel 5). */
	{
		const uint64_t anec_pa = (uint64_t)(uintptr_t)anec2_blob_start;
		const uint64_t out_pa = (uint64_t)(uintptr_t)buf_out;
		const uint64_t in_pa = (uint64_t)(uintptr_t)buf_in0;
		uint32_t tile;
		for (tile = 0; tile < 37; tile++) {
			uint64_t pa;
			if (tile < 33)
				pa = anec_pa + (uint64_t)tile * 16384;
			else if (tile < 35)
				pa = out_pa + (uint64_t)(tile - 33) * 16384;
			else
				pa = in_pa + (uint64_t)(tile - 35) * 16384;
#ifdef CHIP_T6001
			dart_map(LOADER_BASE + (uint64_t)tile * 16384, pa);
#else
			{	/* Gen1: 4K pages, four per 16K tile */
				uint32_t sp;
				for (sp = 0; sp < 4; sp++)
					dart_map(LOADER_BASE +
						 (uint64_t)tile * 16384 +
						 (uint64_t)sp * 4096,
						 pa + (uint64_t)sp * 4096);
			}
#endif
		}
	}
#ifdef CHIP_T6001
	dart_setup_windows();
	map_workspace();
#else
	dart_setup_windows();
#endif
	static const uintptr_t darts[3] = { DART0, DART1, DART2 };
	for (int i = 0; i < 3; i++) {
		if (dart_setup(darts[i])) {
			puts_("dart invalidate timed out on dart");
			put_dec(i);
			puts_("; abort\n");
			return -1;
		}
#ifdef CHIP_T6001
		{
			uintptr_t b = darts[i];
			puts_("dart ");
			put_hex(b, 9);
			puts_(" ttbr=0x");
			put_u32(mmio_r(b, DART_TTBR));
			puts_(" tcr=0x");
			put_u32(mmio_r(b, DART_TCR));
			puts_(" root[0]=0x");
			put_hex(dart_root[0], 16);
			puts_(" root[0x3F]=0x");
			put_hex(dart_root[0x3F], 16);
			puts_(" l2[4]=0x");
			put_hex(dart_l2[(LOADER_BASE + 0x14000 >> 14) & 0x7ff], 16);
			puts_(" err=0x");
			put_u32(mmio_r(b, DART_ERROR));
			puts_("\n");
		}
#endif
	}
	puts_("darts: 3x sid0 ttbr+tcr+enable+invalidate\n");

	/* 3. stage buffers: btsp = td(s), cmd = td(s)+krn, in = x, out = 0 */
	memcpy_(buf_btsp, anec_blob_start + ANEC_HEADER_BYTES, h->td_size * h->td_count);
	memcpy_(buf_cmd, anec_blob_start + ANEC_HEADER_BYTES, h->size);
	fill_input();
	dc_op_range(buf_btsp, sizeof buf_btsp, 1);
	dc_op_range(buf_cmd, sizeof buf_cmd, 1);
	dc_op_range(buf_in0, sizeof buf_in0, 1);
	dc_op_range(buf_out, sizeof buf_out, 1);
	isb();

	/* 4. enable the task manager */
	tm_enable();
	puts_("tm: TQ_EN |= 0x1000; prty table; irq en\n");

	/* 5. drain stale events */
	uint32_t finished = 0;
	if (drain_events(&finished, EXPECT_INFO, h->td_count)) {
		puts_("event overflow pre-push; abort\n");
		return -1;
	}
	finished = 0;

	/* 6. enqueue q4: the bars = the channel bases in the loader window;
	 * the TD = the anec's task stream at the window + 0x1000 */
	mmio_w(ANE_TQ, TQ_STATUS(QID), 0x1);
	for (int b = 0; b < ANE_TILE_COUNT; b++)
		mmio_w(ANE_TQ, TQ_BAR1(QID, b), LOADER_BASE);
	mmio_w(ANE_TQ, TQ_BAR1(QID, CMD_BUF_BDX), LOADER_BASE);
	mmio_w(ANE_TQ, TQ_BAR1(QID, KRN_BUF_BDX), LOADER_BASE + 0x1280);
	mmio_w(ANE_TQ, TQ_BAR1(QID, OUT_BDX), LOADER_BASE + CH4_OFF);
	mmio_w(ANE_TQ, TQ_BAR1(QID, IN0_BDX), LOADER_BASE + CH5_OFF);
	{
		uint32_t size1 = ((h->td_size >> 2) - 1) << 16;
		mmio_w(ANE_TQ, TQ_SIZE1(QID), size1);
		mmio_w(ANE_TQ, TQ_ADDR1(QID), LOADER_BASE + 0x1000);
		mmio_w(ANE_TQ, TQ_NID1(QID), (ANE_FIFO_NID << 8) | h->td_count);
		puts_("enqueue q4: bar0=0x");
		put_u32(LOADER_BASE);
		puts_(" bar1=0x");
		put_u32(LOADER_BASE + 0x1280);
		puts_(" bar4=0x");
		put_u32(LOADER_BASE + CH4_OFF);
		puts_(" bar5=0x");
		put_u32(LOADER_BASE + CH5_OFF);
		puts_(" size1=0x");
		put_u32(size1);
		puts_(" td=0x");
		put_u32(LOADER_BASE + 0x1000);
		puts_(" nid1=0x");
		put_u32((ANE_FIFO_NID << 8) | h->td_count);
		puts_("\n");
	}
	dsb();

	/* 7. push q4 */
	mmio_w(ANE_TM, TM_ADDR, mmio_r(ANE_TQ, TQ_ADDR1(QID)));
	mmio_w(ANE_TM, TM_INFO,
	       mmio_r(ANE_TQ, TQ_SIZE1(QID)) | h->td_count);
	mmio_w(ANE_TM, TM_PUSH,
	       TQ_PRTY_TABLE[QID] | ((QID & 7) << 8));
	puts_("pushed\n");

	/* 8. poll both event lines + idle */
	int done = 0;
	uint64_t spins = 0;
	for (; spins < (1UL << 27); spins++) {
		for (int i = 0; i < 3; i++) {
			if (dart_faulted(darts[i])) {
				puts_("dart fault on dart");
				put_dec(i);
				puts_(" addr 0x");
				put_u32(mmio_r(darts[i], DART_ERROR_ADDR_HI));
				put_u32(mmio_r(darts[i], DART_ERROR_ADDR_LO));
				puts_(" status 0x");
				put_u32(mmio_r(darts[i], DART_ERROR));
				puts_("; abort\n");
				return -1;
			}
		}
		if (drain_events(&finished, EXPECT_INFO, h->td_count)) {
			puts_("event overflow; abort\n");
			return -1;
		}
		if (finished == 3 && (mmio_r(ANE_TM, TM_STATUS) & TM_IS_IDLE)) {
			done = 1;
			break;
		}
	}
	puts_("tm_status=0x");
	put_u32(mmio_r(ANE_TM, TM_STATUS));
	puts_(" errors 0x");
	put_u32(mmio_r(ANE_TM, TM_ERROR1));
	puts_(" 0x");
	put_u32(mmio_r(ANE_TM, TM_ERROR2));
	puts_(" 0x");
	put_u32(mmio_r(ANE_TM, TM_ERROR3));
	puts_(" finished=");
	put_dec(finished);
	puts_("\n");
	if (!done) {
		puts_("poll timed out; abort\n");
		return -1;
	}

	/* 9. read back the output surface; check the zero padding */
	dc_op_range(buf_out, sizeof buf_out, 0);
	uint32_t pad_bad = 0;
	for (uint32_t off = 512; off < sizeof buf_out; off += 2) {
		if (*(uint16_t *)(buf_out + off) != 0)
			pad_bad++;
	}
	puts_("lane0 out=0x");
	put_u16(*(uint16_t *)buf_out);
	puts_(" want (golden digest check runs on the host)  pad_bad=");
	put_dec(pad_bad);
	puts_(" of 7936\n");

	/* the output surface dump: 16384 bytes as hex, for the host digest */
	puts_("OUT_HEX=");
	for (uint32_t off = 0; off < sizeof buf_out; off++) {
		put_hex(buf_out[off] >> 4, 1);
		put_hex(buf_out[off] & 15, 1);
	}
	puts_("\n");

	puts_(pad_bad ? "ANE_MATVEC_RESULT PADDIRTY\n" : "ANE_MATVEC_RESULT SURFACE_CLEAN\n");
	return pad_bad ? 1 : 0;
}

/* payload_main never returns; the loader parks. */
