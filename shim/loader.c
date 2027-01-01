/*
 * liuqin shim: act as iBoot for XNU.
 *
 * Two payload formats are accepted from the ABL ramdisk:
 *   LIUQIN01 v2 - Darwin 24 standalone kernel for iPadOS 18 (unchanged).
 *   LIUQIN03 v3 - prelinked macOS 27 arm64e XNU fileset with its generated ADT,
 *                 packed Data seed, trust cache, GPU addon and root policies.
 *
 * Both payload builders already resolved any fixups the kernel does not do
 * itself and laid the payload out relative to the physical window. This loader
 * copies the segments, places the ADT and boot_args, and jumps to the entry
 * point with the MMU and caches off, x0 = boot_args (physical).
 */
#include <stdint.h>
#include "console.h"
#include "fdt.h"
#include "loader.h"

/* shim.c: shown on the blue panic screen, so a fault can be located */
void stage_set(const char *s);

/* Darwin boot_args.CommandLine is 1024 bytes; both payload formats carry it. */
#define BOOT_LINE_LENGTH	1024
#define PAGE_16K		0x4000UL
#define MAX_SEGS_V3		128U

struct payload_seg {
	uint64_t vmaddr, vmsize, file_off, file_size;
};

/* LIUQIN01 v2 (iPadOS 18): standalone Mach-O, ADT behind the segments. */
struct payload {
	char magic[8];
	uint32_t version, nsegs;
	uint64_t virt_base, entry_va, adt_off, adt_size, kernel_end;
	uint64_t phys_base, mem_size;
	char cmdline[BOOT_LINE_LENGTH];
	struct payload_seg segs[];
};

/* LIUQIN03 v3 (macOS 27.3): MH_FILESET root mappings plus placed components. */
struct payload_v3 {
	char magic[8];
	uint32_t version, nsegs;
	uint64_t virt_base, entry_va, adt_va, adt_size;
	uint64_t kernel_end_va, phys_base, mem_size;
	uint64_t boot_args_va, boot_args_size, used_end_pa;
	char cmdline[BOOT_LINE_LENGTH];
	struct payload_seg segs[];
};

/* pexpert/pexpert/arm64/boot.h, Revision/Version 2 */
struct boot_video {
	uint64_t v_baseAddr, v_display, v_rowBytes, v_width, v_height, v_depth;
};

struct boot_args {
	uint16_t Revision, Version;
	uint64_t virtBase, physBase, memSize, topOfKernelData;
	struct boot_video Video;
	uint32_t machineType;
	uint64_t deviceTreeP;
	uint32_t deviceTreeLength;
	char CommandLine[BOOT_LINE_LENGTH];
	uint64_t bootFlags, memSizeActual;
};

_Static_assert(__builtin_offsetof(struct payload, segs) == 0x448, "payload v2 header layout");
_Static_assert(__builtin_offsetof(struct payload_v3, cmdline) == 0x60, "payload v3 cmdline layout");
_Static_assert(__builtin_offsetof(struct payload_v3, segs) == 0x460, "payload v3 segment table layout");
_Static_assert(__builtin_offsetof(struct boot_args, Video) == 40, "boot_args layout");
_Static_assert(__builtin_offsetof(struct boot_args, deviceTreeP) == 96, "boot_args layout");
_Static_assert(__builtin_offsetof(struct boot_args, CommandLine) == 108, "boot_args layout");
_Static_assert(__builtin_offsetof(struct boot_args, memSizeActual) == 0x478, "boot_args layout");
_Static_assert(sizeof(struct boot_args) == 0x480, "boot_args layout");

/* MMU off: everything is Device memory, so copy in aligned 8-byte words. */
static void copy64(uintptr_t dst, uintptr_t src, uint64_t n)
{
	volatile uint64_t *d = (volatile uint64_t *)dst;
	volatile const uint64_t *s = (volatile const uint64_t *)src;
	for (uint64_t i = 0; i < (n + 7) / 8; i++)
		d[i] = s[i];
}

static void zero64(uintptr_t dst, uint64_t n)
{
	volatile uint64_t *d = (volatile uint64_t *)dst;
	for (uint64_t i = 0; i < n / 8; i++)
		d[i] = 0;
}

static int magic_is(const char *m, const char *want)
{
	for (int i = 0; i < 8; i++)
		if (m[i] != want[i])
			return 0;
	return 1;
}

/* Bounded substring search over a cmdline (no libc in the shim). */
static int has_word(const char *s, int n, const char *w)
{
	for (int i = 0; i < n && s[i]; i++) {
		int j = 0;
		while (w[j] && i + j < n && s[i + j] == w[j])
			j++;
		if (!w[j])
			return 1;
	}
	return 0;
}

typedef void (*xnu_entry_t)(uint64_t boot_args_pa);

/* Unrolled: a pointer table in .rodata would hold link-time addresses. */
static void print_bank(int i, uint64_t base, uint64_t size)
{
	if (i == 0) {
		con_hex("MEM0BASE", base); con_hex("MEM0SIZE", size);
	} else if (i == 1) {
		con_hex("MEM1BASE", base); con_hex("MEM1SIZE", size);
	} else if (i == 2) {
		con_hex("MEM2BASE", base); con_hex("MEM2SIZE", size);
	} else if (i == 3) {
		con_hex("MEM3BASE", base); con_hex("MEM3SIZE", size);
	} else if (i == 4) {
		con_hex("MEM4BASE", base); con_hex("MEM4SIZE", size);
	} else if (i == 5) {
		con_hex("MEM5BASE", base); con_hex("MEM5SIZE", size);
	} else if (i == 6) {
		con_hex("MEM6BASE", base); con_hex("MEM6SIZE", size);
	} else {
		con_hex("MEM7BASE", base); con_hex("MEM7SIZE", size);
	}
}

/*
 * The hand-off DarwinBoot's DarwinEnter performs: clean the copied image out of the data cache, drop stale
 * instruction cache lines, then clear SCTLR_EL1.M/C/I and the TLB before branching to the kernel with its
 * MMU and caches off.  ABL normally enters this shim that way, but the shim writes the whole kernel itself;
 * doing the maintenance here removes any assumption about the state ABL left behind.
 */
static void handoff_to_xnu(uint64_t entry_pa, uint64_t ba_pa, uintptr_t start, uint64_t bytes)
{
	uint64_t ctr, line, sctlr;

	if (bytes) {
		__asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
		line = 4ULL << ((ctr >> 16) & 0xf);
		uintptr_t a = start & ~(uintptr_t)(line - 1);
		uintptr_t end = start + (uintptr_t)bytes;
		for (; a < end; a += line)
			__asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
	}
	__asm__ volatile("dsb sy; ic iallu; dsb sy; isb" ::: "memory");

	__asm__ volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
	con_hex("SCTLR", sctlr);
	sctlr &= ~((1ULL << 0) | (1ULL << 2) | (1ULL << 12));	/* M, C, I off */
	__asm__ volatile("msr sctlr_el1, %0; isb" :: "r"(sctlr) : "memory");
	__asm__ volatile("tlbi vmalle1; dsb sy; isb" ::: "memory");

	((xnu_entry_t)entry_pa)(ba_pa);
}

static void fill_boot_args(volatile struct boot_args *ba, uint64_t virt_base,
			   uint64_t phys_base, uint64_t mem_size, uint64_t top_pa,
			   uint64_t adt_va, uint64_t adt_size, const char *cmdline)
{
	ba->Revision = 2;
	ba->Version = 2;
	ba->virtBase = virt_base;
	ba->physBase = phys_base;
	ba->memSize = mem_size;
	ba->topOfKernelData = top_pa;
	ba->Video.v_baseAddr = FB_BASE;
	ba->Video.v_display = 1;
	ba->Video.v_rowBytes = FB_STRIDE;
	ba->Video.v_width = FB_W;
	ba->Video.v_height = FB_H;
	ba->Video.v_depth = 32;
	ba->machineType = 0;
	ba->deviceTreeP = adt_va;	/* xnu reads it with the MMU on: a VA */
	ba->deviceTreeLength = (uint32_t)adt_size;
	for (int i = 0; i < BOOT_LINE_LENGTH; i++)
		ba->CommandLine[i] = cmdline[i];
	ba->bootFlags = 0;
	ba->memSizeActual = mem_size;
}

static const char *loader_boot_v3(uintptr_t rd_start, uintptr_t rd_end, uintptr_t dtb)
{
	const struct payload_v3 *p = (const struct payload_v3 *)rd_start;
	uint64_t avail = rd_end - rd_start;
	uint64_t table_end;

	if (p->version != 3 || p->nsegs == 0 || p->nsegs > MAX_SEGS_V3)
		return "v3: bad header";
	table_end = __builtin_offsetof(struct payload_v3, segs) + (uint64_t)p->nsegs * sizeof(struct payload_seg);
	if (table_end > avail)
		return "v3: segment table past initrd";
	if (p->phys_base == 0 || (p->phys_base & 0xfff) || p->mem_size == 0 ||
	    (p->mem_size & 0xfff) || p->phys_base + p->mem_size < p->phys_base ||
	    p->virt_base + p->mem_size < p->virt_base)
		return "v3: bad window";
	if (p->boot_args_size != PAGE_16K || (p->boot_args_va & (PAGE_16K - 1)))
		return "v3: bad boot_args";
	{
		uint64_t pa_of_va_base = p->phys_base - p->virt_base;
		uint64_t ba_pa = p->boot_args_va + pa_of_va_base;
		uint64_t adt_pa = p->adt_va + pa_of_va_base;

		if (adt_pa < p->phys_base || adt_pa + p->adt_size > p->phys_base + p->mem_size ||
		    ba_pa < p->phys_base || ba_pa + p->boot_args_size > p->phys_base + p->mem_size)
			return "v3: ADT/boot_args outside window";
		if (ba_pa + p->boot_args_size > p->used_end_pa)
			return "v3: boot_args past topOfKernelData";

		con_hex("PHYSBASE", p->phys_base);
		con_hex("PHYSSIZE", p->mem_size);
		con_hex("VIRT", p->virt_base);
		con_hex("ENTRY", p->entry_va);
		con_hex2("KERNEL", "end=", p->kernel_end_va, "used=", p->used_end_pa);
		con_hex2("ADT", "va=", p->adt_va, "size=", p->adt_size);

		stage_set("v3-segs");
		for (uint32_t i = 0; i < p->nsegs; i++) {
			const struct payload_seg *s = &p->segs[i];
			uint64_t dst = s->vmaddr + pa_of_va_base;
			if (s->vmsize == 0 || s->vmsize > p->mem_size || s->file_size > s->vmsize ||
			    s->file_off > avail || s->file_size > avail - s->file_off)
				return "v3: bad segment";
			if (s->vmaddr < p->virt_base || s->vmaddr + s->vmsize > p->virt_base + p->mem_size)
				return "v3: segment outside window";
			/* The ABL ramdisk stays untouched until the last copy. */
			if (dst < rd_end && rd_start < dst + s->vmsize)
				return "v3: segment overlaps initrd";
			zero64(dst, s->vmsize);
			if (s->file_size)
				copy64(dst, rd_start + s->file_off, s->file_size);
		}
		con_hex2("SEGS", "n=", p->nsegs, "ba=", ba_pa);

		stage_set("v3-args");
		zero64(ba_pa, p->boot_args_size);
		volatile struct boot_args *ba = (volatile struct boot_args *)ba_pa;
		fill_boot_args(ba, p->virt_base, p->phys_base, p->mem_size, p->used_end_pa,
			       p->adt_va, p->adt_size, p->cmdline);
		con_hex2("BOOTARG", "pa=", ba_pa, "top=", p->used_end_pa);

		stage_set("xnu");
		uintptr_t entry_pa = p->entry_va + pa_of_va_base;
		con_hex("JUMP", entry_pa);
		con_str("XNU", "jumping (fbcon clears screen)");

		const uintptr_t phys = p->phys_base, used = p->used_end_pa;
		const uint64_t adt_bytes = p->adt_size, managed = p->mem_size;
		/* All segments, including the ADT and boot arguments, are now
		 * independent of the LIUQIN03 source. No more reads through p. */
		if (phys == 0x840000000ULL && managed == 0x13fe00000ULL)
			liuqin_extend_memory(dtb, adt_pa, adt_bytes, rd_start, rd_end);
		handoff_to_xnu(entry_pa, ba_pa, phys, used > phys ? used - phys : 0);
		return "xnu returned";
	}
}

static const char *loader_boot_v2(uintptr_t rd_start, uintptr_t rd_end)
{
	const struct payload *p = (const struct payload *)rd_start;
	uint64_t pa_of_va_base = p->phys_base - p->virt_base;	/* pa = va + this */

	if (p->version != 2 || (p->adt_off & 7) || (rd_start & 7))
		return "bad payload header";

	stage_set("ldr-phys");
	con_hex("PHYSBASE", p->phys_base);
	con_hex("PHYSSIZE", p->mem_size);
	con_hex("VIRT", p->virt_base);
	con_hex("ENTRY", p->entry_va);

	/* Diagnostic payloads stop here so the memory banks stay on screen. */
	if (has_word(p->cmdline, BOOT_LINE_LENGTH, "liuqin_diag=1")) {
		uint32_t w[16];
		char nm[24];
		int ac = 0, sc = 0, rl = 0;

		stage_set("diag-dump");
		if (fdt_memory_raw((uintptr_t)rd_start, nm, sizeof(nm), w, 16, &ac, &sc, &rl)) {
			con_str("MNAME", nm);
			con_hex2("MCELLS", "a=", ac, "s=", sc);
			con_hex("MREGLEN", rl);
			con_hex2("RAW0", "w0=", w[0], "w1=", w[1]);
			con_hex2("RAW1", "w2=", w[2], "w3=", w[3]);
			con_hex2("RAW2", "w4=", w[4], "w5=", w[5]);
			con_hex2("RAW3", "w6=", w[6], "w7=", w[7]);
			con_hex2("RAW4", "w8=", w[8], "w9=", w[9]);
			con_hex2("RAW5", "w10=", w[10], "w11=", w[11]);
			con_hex2("RAW6", "w12=", w[12], "w13=", w[13]);
			con_hex2("RAW7", "w14=", w[14], "w15=", w[15]);
		}
		stage_set("diag-halt");
		con_str("DIAG", "halt before segment copy; reset to leave");
		for (;;)
			__asm__ volatile("wfi");
	}

	/* The payload must not overlap where the kernel goes. */
	if (rd_end > p->phys_base && rd_start < p->phys_base + p->mem_size)
		return "ramdisk overlaps kernel memory";

	stage_set("ldr-copy");
	for (uint32_t i = 0; i < p->nsegs; i++) {
		const struct payload_seg *s = &p->segs[i];
		uintptr_t dst = s->vmaddr + pa_of_va_base;
		copy64(dst, rd_start + s->file_off, s->file_size);
		if (s->vmsize > s->file_size)
			zero64(dst + ((s->file_size + 7) & ~7UL), s->vmsize - ((s->file_size + 7) & ~7UL));
	}
	con_hex2("SEGS", "n=", p->nsegs, "end=", p->kernel_end + pa_of_va_base);

	/* ADT, then boot_args, behind the kernel; everything below topOfKernelData is ours. */
	stage_set("ldr-adt");
	uintptr_t adt_pa = p->kernel_end + pa_of_va_base;
	copy64(adt_pa, rd_start + p->adt_off, p->adt_size);
	uintptr_t ba_pa = (adt_pa + p->adt_size + PAGE_16K - 1) & ~(PAGE_16K - 1);
	uintptr_t top = ba_pa + PAGE_16K;

	stage_set("ldr-args");
	zero64(ba_pa, PAGE_16K);
	volatile struct boot_args *ba = (volatile struct boot_args *)ba_pa;
	fill_boot_args(ba, p->virt_base, p->phys_base, p->mem_size, top,
		       p->kernel_end, p->adt_size, p->cmdline);
	con_hex2("BOOTARG", "pa=", ba_pa, "top=", top);

	stage_set("xnu");
	uintptr_t entry_pa = p->entry_va + pa_of_va_base;
	con_hex("JUMP", entry_pa);
	con_str("XNU", "jumping (fbcon clears screen)");

	/* Everything was written with the MMU and caches off; drop any stale I-cache lines too. */
	__asm__ volatile("dsb sy; ic iallu; dsb sy; isb" ::: "memory");
	((xnu_entry_t)entry_pa)(ba_pa);
	return "xnu returned";
}

const char *loader_boot(uintptr_t dtb)
{
	uint64_t rd_start, rd_end;

	if (!fdt_chosen_u64(dtb, "linux,initrd-start", &rd_start) ||
	    !fdt_chosen_u64(dtb, "linux,initrd-end", &rd_end))
		return "no initrd in /chosen";
	con_hex2("INITRD", "lo=", rd_start, "hi=", rd_end);

	stage_set("ldr-dtb");
	/* No pointer tables here: the shim is linked at 0 but ABL loads it at an
	 * arbitrary physical address, so a table of string pointers in .rodata
	 * would carry link-time absolute addresses and fault on first use. */
	{
		char model[96];
		uint64_t banks[16];

		if (fdt_root_string(dtb, "model", model, sizeof(model)))
			con_str("MODEL", model);
		int nb = fdt_memory_banks(dtb, banks, 8);
		con_hex("MEMBANKS", nb);
		for (int i = 0; i < nb; i++)
			print_bank(i, banks[2 * i], banks[2 * i + 1]);
	}

	stage_set("ldr-payload");
	const char *magic = (const char *)rd_start;
	if (magic_is(magic, "LIUQIN03")) {
		con_str("PAYLOAD", "LIUQIN03 macOS 27.3");
		return loader_boot_v3(rd_start, rd_end, dtb);
	}
	if (!magic_is(magic, "LIUQIN01"))
		return "no LIUQIN01/LIUQIN03 payload";
	con_str("PAYLOAD", "LIUQIN01 v2");
	return loader_boot_v2(rd_start, rd_end);
}
