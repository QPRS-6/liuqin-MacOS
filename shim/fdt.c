/*
 * Just enough flattened-device-tree parsing for the shim:
 *   - /chosen initrd location (what ABL loaded our payload at)
 *   - the root model string and /memory banks, which ABL fills in for real
 *     hardware even though the DTB shipped in vendor_boot has zeros there.
 * Big-endian, 4-byte aligned tokens.
 */
#include "fdt.h"

#define FDT_MAGIC	0xd00dfeed
#define FDT_BEGIN_NODE	1
#define FDT_END_NODE	2
#define FDT_PROP	3
#define FDT_NOP		4
#define FDT_END		9

static uint32_t be32(uintptr_t a)
{
	return __builtin_bswap32(*(volatile uint32_t *)a);
}

static int streq(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	return *a == *b;
}

static uintptr_t align4(uintptr_t a)
{
	return (a + 3) & ~3UL;
}

static uintptr_t skip_str(uintptr_t p)
{
	/* byte loads are fine on Device memory as long as they are aligned to 1 */
	while (*(volatile char *)p)
		p++;
	return p + 1;
}

static uint64_t cell64(uintptr_t p)
{
	return ((uint64_t)be32(p) << 32) | be32(p + 4);
}

static int overlaps_run(uint64_t base, uint64_t bytes, uint64_t lo, uint64_t hi)
{
	return bytes && base < hi && (base >= lo || bytes > lo - base);
}

/* Only accept identity-mapped, two-cell /reserved-memory. Check the FDT
 * reservation block as well; a memory node alone is not a free list. */
static int grant_clear(uintptr_t dt, uint64_t lo, uint64_t hi)
{
	uint32_t total=be32(dt+4), off=be32(dt+8), str=be32(dt+12), res=be32(dt+16);
	uint32_t sn=be32(dt+32), len=be32(dt+36);
	if (total<40 || total>0x2000000 || off>total || len>total-off ||
	    str>total || sn>total-str || res>total-16 || ((off|res)&3) ||
	    overlaps_run(dt,total,lo,hi)) return 0;
	for (;;) {
		if (res>total-16) return 0;
		uint64_t a=cell64(dt+res), n=cell64(dt+res+8);
		if (!a && !n) break;
		if (overlaps_run(a,n,lo,hi)) return 0;
		res+=16;
	}
	int depth=0, reserved=0, seen=0, ac=0, sc=0;
	const int mpss=lo==0x8bc00000 && hi==0x9ee00000;
	int candidate=0, disabled=0, exact=0, confirmed=0;
	uintptr_t p=dt+off, end=p+len;
	while (p+4<=end) {
		uint32_t tok=be32(p);
		p+=4;
		if (tok==FDT_BEGIN_NODE) {
			uintptr_t start=p;
			while (p<end && *(volatile uint8_t *)p) ++p;
			if (p==end) return 0;
			p=align4(p+1);
			if (++depth==2 && streq((const char *)start,"reserved-memory")) {
				if (seen++) return 0;
				reserved=1;
			}
			if (reserved && depth==3) {
				candidate=mpss && streq((const char *)start,"mpss_region@8bc00000");
				disabled=exact=0;
			}
		} else if (tok==FDT_END_NODE) {
			if (reserved && depth==3 && candidate) {
				if (!disabled || !exact || confirmed) return 0;
				confirmed=1;
			}
			if (depth==2) reserved=0;
			if (--depth<0) return 0;
		} else if (tok==FDT_PROP) {
			if (p+8>end) return 0;
			uint32_t n=be32(p), key=be32(p+4);
			p+=8;
			if (n>end-p || key>=sn || *(volatile uint8_t *)(dt+str+sn-1)) return 0;
			const char *name=(const char *)(dt+str+key);
			if (reserved && depth==2) {
				if (streq(name,"#address-cells") && n==4) ac=be32(p);
				if (streq(name,"#size-cells") && n==4) sc=be32(p);
				if (streq(name,"ranges") && n) return 0;
			}
			if (reserved && depth==3 && candidate && streq(name,"status")) {
				if (n!=9 || !streq((const char *)p,"disabled")) return 0;
				disabled=1;
			}
			if (reserved && depth==3 && streq(name,"reg")) {
				if (n%16) return 0;
				if (candidate) {
					if (exact || n!=16 || cell64(p)!=lo || cell64(p+8)!=hi-lo) return 0;
					exact=1;
				} else for (unsigned i=0;i<n;i+=16)
					if (overlaps_run(cell64(p+i),cell64(p+i+8),lo,hi)) return 0;
			}
			p=align4(p+n);
		} else if (tok==FDT_END) return !depth && seen && ac==2 && sc==2 && (!mpss || confirmed);
		else if (tok!=FDT_NOP) return 0;
	}
	return 0;
}

void liuqin_extend_memory(uintptr_t dt, uintptr_t adt, uint64_t bytes,
                          uint64_t rd_start, uint64_t rd_end)
{
	/* The normal image has a 16-byte property; only the memory variant
	 * contains two additional empty slots. ADT is only 4-byte aligned. */
	if (!dt || be32(dt)!=FDT_MAGIC || (adt&3) || bytes>0x1000000 || rd_end<=rd_start) return;
	volatile uint32_t *slots=0;
	for (uint64_t i=0;i+84<=bytes;i+=4) {
		volatile uint32_t *v=(volatile uint32_t *)(adt+i);
		if (v[8]!=48 || v[9]!=0 || v[10]!=8 || v[11]!=0x30000000 || v[12]!=0 ||
		    !streq((const char *)(adt+i),"darwinboot-memory-outside")) continue;
		if (slots) return;
		slots=v+13;
		for (int j=0;j<8;j++) if (slots[j]) return;
	}
	if (!slots) return;
	uint64_t banks[32], first=0, second=0;
	int n=fdt_memory_banks(dt,banks,16), main=0;
	/* Report the actual bank pairs to IODeviceTree even on fallback. */
	volatile uint32_t *report=slots+8;
	if ((uintptr_t)report+36+256<=adt+bytes && report[8]==256 &&
	    streq((const char *)report,"liuqin-abl-banks")) {
		for (int j=0;j<2*n;j++) {
			report[9+2*j]=(uint32_t)banks[j];
			report[10+2*j]=(uint32_t)(banks[j]>>32);
		}
	}
	if (n==16) return;
	for (int i=0;i<n;i++) {
		uint64_t a=banks[2*i], size=banks[2*i+1];
		if (a==0x800000000ULL && (size==0x39700000 || size==0x3af00000)) first=a+size;
		if ((a==0x839d00000ULL || a==0x83b500000ULL) && size==0x1e00000) second=a;
		if (a==0x840000000ULL && size==0x140000000ULL) main=1;
	}
	if (!main || !first || second!=first+0x600000) return;
	for (int i=0;i<2;i++) {
		uint64_t lo=i?second:0x830000000ULL, hi=i?second+0x1e00000:first;
		if (overlaps_run(rd_start,rd_end-rd_start,lo,hi) || !grant_clear(dt,lo,hi)) continue;
		slots[4*i]=(uint32_t)lo;
		slots[4*i+1]=(uint32_t)(lo>>32);
		slots[4*i+2]=(uint32_t)(hi-lo);
	}
	/* Low-bank trial only on the verified 6067 MiB map. Neither the
	 * ordinary payload nor the high-only variant has this property. */
	volatile uint32_t *low=report+73;
	if (first!=0x839700000ULL || !slots[2] || !slots[6] ||
	    (uintptr_t)low+68>adt+bytes || low[8]<32 || low[8]>128 || low[8]%16 ||
	    (uintptr_t)low+36+low[8]>adt+bytes ||
	    !streq((const char *)low,"liuqin-low-runs")) return;
	for (unsigned j=0;j<low[8]/4;j++) if (low[9+j]) return;
	for (int i=0;i<2;i++) {
		uint64_t lo=i?0xf1400000ULL:0xe5700000ULL;
		uint64_t hi=i?0xf8000000ULL:0xe8800000ULL;
		int covered=0;
		for (int j=0;j<n;j++) {
			uint64_t a=banks[2*j], size=banks[2*j+1];
			if (a<=lo && size>=hi-a && size<=0x100000000ULL-a) covered=1;
		}
		if (!covered || overlaps_run(rd_start,rd_end-rd_start,lo,hi) ||
		    !grant_clear(dt,lo,hi)) continue;
#if defined(__aarch64__) && !defined(__APPLE__)
		extern char _head[], _end[];
		if ((uintptr_t)_head<hi && (uintptr_t)_end>lo) continue;
#endif
		low[9+4*i]=(uint32_t)lo;
		low[11+4*i]=(uint32_t)(hi-lo);
	}
	if (low[8]<48 || !low[11] || !low[15]) return;
	/* Optional source reclamation after the loader's last read. Always
	 * preserve the running shim, FDT and explicit firmware reservations. */
	int reclaim=0;
	volatile uint32_t *source=low+9+low[8]/4;
	if ((uintptr_t)source+52<=adt+bytes && source[8]==16 &&
	    streq((const char *)source,"liuqin-boot-source")) {
		source[9]=(uint32_t)rd_start;
		source[10]=(uint32_t)(rd_start>>32);
		source[11]=(uint32_t)rd_end;
		source[12]=(uint32_t)(rd_end>>32);
		reclaim=rd_start<0xb8000000ULL && rd_end>0xa8000000ULL;
	}
	unsigned slot=2;
retry_loader:
	;
	/* Slots 2 and 3 are disjoint portions of the ABL load area. Slot 4
	 * is opt-in, restricted to the Android System RAM prefix before the
	 * d5c00000 reservation. Keep the entire initrd out of that trial. */
	const uint32_t begin=slot==4?0xc0000000:0xa8000000;
	const uint32_t limit=slot==4?0xd5c00000:0xb8000000;
	uint32_t start=0, best=0, length=0;
	for (uint32_t p=begin; p<limit; p+=0x200000) {
		uint32_t end=p+0x200000;
		int free_ram=0;
		for (int j=0;j<n;j++) {
			uint64_t a=banks[2*j], size=banks[2*j+1];
			if (a<=p && size>=end-a && size<=0x100000000ULL-a) free_ram=1;
		}
#if defined(__aarch64__) && !defined(__APPLE__)
		extern char _head[], _end[];
		if ((uintptr_t)_head<end && (uintptr_t)_end>p) free_ram=0;
#endif
		if (!free_ram || ((!reclaim || slot==4) && overlaps_run(rd_start,rd_end-rd_start,p,end)) ||
		    (slot==3 && overlaps_run(low[17],low[19],p,end)) ||
		    overlaps_run(dt,be32(dt+4),p,end)) {
			start=0;
			continue;
		}
		if (!start) start=p;
		if (end-start>length) { best=start; length=end-start; }
	}
	if (length && grant_clear(dt,best,best+length)) {
		low[9+slot*4]=best;
		low[11+slot*4]=length;
	} else if (reclaim && slot<4) {
		reclaim=0;
		goto retry_loader;
	}
	if (++slot<5 && slot<low[8]/16 && low[19]) goto retry_loader;
	/* Additional runs must be fully granted, never partially inferred
	 * from a Linux System RAM label. Keep the original ramdisk excluded. */
	for (unsigned i=5;i<low[8]/16;i++) {
		uint64_t lo=i==5?0xa4000000:i==6?0xbac00000:0x8bc00000;
		uint64_t hi=i==5?0xa6000000:i==6?0xbb000000:0x9ee00000;
		int covered=0;
		for (int j=0;j<n;j++) {
			uint64_t a=banks[2*j], size=banks[2*j+1];
			if (a<=lo && size>=hi-a && size<=0x100000000ULL-a) covered=1;
		}
		if (!covered || overlaps_run(rd_start,rd_end-rd_start,lo,hi) ||
		    !grant_clear(dt,lo,hi)) continue;
#if defined(__aarch64__) && !defined(__APPLE__)
		extern char _head[], _end[];
		if ((uintptr_t)_head<hi && (uintptr_t)_end>lo) continue;
#endif
		low[9+4*i]=(uint32_t)lo;
		low[11+4*i]=(uint32_t)(hi-lo);
	}
}

int fdt_chosen_u64(uintptr_t fdt, const char *prop, uint64_t *out)
{
	if (!fdt || be32(fdt) != FDT_MAGIC)
		return 0;
	uintptr_t p = fdt + be32(fdt + 8);		/* off_dt_struct */
	uintptr_t strings = fdt + be32(fdt + 12);	/* off_dt_strings */
	int depth = 0, in_chosen = 0;

	for (;;) {
		uint32_t tok = be32(p);
		p += 4;
		switch (tok) {
		case FDT_BEGIN_NODE: {
			const char *name = (const char *)p;
			depth++;
			in_chosen = depth == 2 && streq(name, "chosen");
			p = align4(skip_str(p));
			break;
		}
		case FDT_END_NODE:
			if (in_chosen)
				return 0;
			depth--;
			break;
		case FDT_PROP: {
			uint32_t len = be32(p), nameoff = be32(p + 4);
			uintptr_t val = p + 8;
			if (in_chosen && streq((const char *)(strings + nameoff), prop)) {
				if (len == 4)
					*out = be32(val);
				else if (len == 8)
					*out = (uint64_t)be32(val) << 32 | be32(val + 4);
				else
					return 0;
				return 1;
			}
			p = align4(val + len);
			break;
		}
		case FDT_NOP:
			break;
		default:	/* FDT_END or garbage */
			return 0;
		}
	}
}


/* "memory" or "memory@<addr>", but not "memory-map" / "reserved-memory" */
static int is_memory_node(const char *name)
{
	if (name[0] != 'm' || name[1] != 'e' || name[2] != 'm' ||
	    name[3] != 'o' || name[4] != 'r' || name[5] != 'y')
		return 0;
	return name[6] == '\0' || name[6] == '@';
}

/* First string of a root property (model, compatible). Returns 0 if absent. */
int fdt_root_string(uintptr_t fdt, const char *prop, char *buf, int cap)
{
	if (!fdt || be32(fdt) != FDT_MAGIC)
		return 0;
	uintptr_t p = fdt + be32(fdt + 8);
	uintptr_t strings = fdt + be32(fdt + 12);
	int depth = 0, found = 0;

	for (;;) {
		uint32_t tok = be32(p);
		p += 4;
		switch (tok) {
		case FDT_BEGIN_NODE:
			depth++;
			p = align4(skip_str(p));
			break;
		case FDT_END_NODE:
			if (--depth <= 0)
				return found;
			break;
		case FDT_PROP: {
			uint32_t len = be32(p), nameoff = be32(p + 4);
			uintptr_t val = p + 8;
			if (depth == 1 && !found &&
			    streq((const char *)(strings + nameoff), prop)) {
				int n = 0;
				while (n < cap - 1 && n < (int)len &&
				       *(volatile char *)(val + n)) {
					buf[n] = *(volatile char *)(val + n);
					n++;
				}
				buf[n] = 0;
				found = 1;
			}
			p = align4(val + len);
			break;
		}
		case FDT_NOP:
			break;
		default:
			return found;
		}
	}
}

/*
 * Collect the /memory reg banks as base,size,base,size... and return how many.
 * The DTB shipped in vendor_boot has reg = <0 0>, ABL fills in the real map
 * before it jumps to a boot image, so this is the only way to learn the RAM
 * that this specific tablet has.
 */
int fdt_memory_banks(uintptr_t fdt, uint64_t *out, int max)
{
	if (!fdt || be32(fdt) != FDT_MAGIC)
		return 0;
	uintptr_t p = fdt + be32(fdt + 8);
	uintptr_t strings = fdt + be32(fdt + 12);
	int depth = 0, addr_cells = 2, size_cells = 2, n = 0;
	int mem_depth = 0;		/* depth of the memory node being read */
	uint32_t reg_len = 0;
	uintptr_t reg_val = 0;

	for (;;) {
		uint32_t tok = be32(p);
		p += 4;
		switch (tok) {
		case FDT_BEGIN_NODE: {
			const char *name = (const char *)p;
			depth++;
			p = align4(skip_str(p));
			if (depth == 2 && !mem_depth && is_memory_node(name))
				mem_depth = depth;
			break;
		}
		case FDT_END_NODE:
			if (mem_depth && depth == mem_depth) {
				uint32_t cells = addr_cells + size_cells;
				if (reg_len && reg_val && cells) {
					uint32_t banks = reg_len / (4 * cells);
					for (uint32_t b = 0; b < banks && n + 2 <= max * 2; b++) {
						uint64_t base = 0, size = 0;
						uintptr_t v = reg_val + b * 4 * cells;
						for (int i = 0; i < addr_cells; i++, v += 4)
							base = base << 32 | be32(v);
						for (int i = 0; i < size_cells; i++, v += 4)
							size = size << 32 | be32(v);
						if (base || size) {
							out[n++] = base;
							out[n++] = size;
						}
					}
				}
				reg_len = 0;
				reg_val = 0;
				mem_depth = 0;
			}
			depth--;
			break;
		case FDT_PROP: {
			uint32_t len = be32(p), nameoff = be32(p + 4);
			const char *pname = (const char *)(strings + nameoff);
			uintptr_t val = p + 8;
			if (depth == 1) {
				if (streq(pname, "#address-cells") && len == 4)
					addr_cells = (int)be32(val);
				else if (streq(pname, "#size-cells") && len == 4)
					size_cells = (int)be32(val);
			} else if (mem_depth && depth == mem_depth &&
				   streq(pname, "reg")) {
				reg_len = len;
				reg_val = val;
			}
			p = align4(val + len);
			break;
		}
		case FDT_NOP:
			break;
		default:
			return n / 2;
		}
	}
}


/*
 * Diagnostic: first /memory node's name, reg length and raw big-endian words.
 * Used to check the cell layout of the tree ABL actually passes.
 */
int fdt_memory_raw(uintptr_t fdt, char *name, int namecap, uint32_t *words,
                   int maxwords, int *addr_cells, int *size_cells, int *reglen)
{
	if (!fdt || be32(fdt) != FDT_MAGIC)
		return 0;
	uintptr_t p = fdt + be32(fdt + 8);
	uintptr_t strings = fdt + be32(fdt + 12);
	int depth = 0, ac = 2, sc = 2, mem_depth = 0, found = 0;
	uint32_t len = 0;
	uintptr_t val = 0;

	*addr_cells = 0;
	*size_cells = 0;
	*reglen = 0;
	name[0] = 0;

	for (;;) {
		uint32_t tok = be32(p);
		p += 4;
		switch (tok) {
		case FDT_BEGIN_NODE: {
			const char *n = (const char *)p;
			depth++;
			p = align4(skip_str(p));
			if (depth == 2 && !found && is_memory_node(n)) {
				int i = 0;
				while (i < namecap - 1 && n[i]) {
					name[i] = n[i];
					i++;
				}
				name[i] = 0;
				mem_depth = depth;
			}
			break;
		}
		case FDT_END_NODE:
			if (mem_depth && depth == mem_depth) {
				*addr_cells = ac;
				*size_cells = sc;
				*reglen = (int)len;
				for (int i = 0; i < maxwords && i * 4 < (int)len; i++)
					words[i] = be32(val + 4 * i);
				for (int i = (int)(len / 4); i < maxwords; i++)
					words[i] = 0;
				found = 1;
				mem_depth = 0;	/* later nodes must not overwrite this */
			}
			depth--;
			break;
		case FDT_PROP: {
			uint32_t l = be32(p), nameoff = be32(p + 4);
			const char *pn = (const char *)(strings + nameoff);
			uintptr_t v = p + 8;
			if (depth == 1) {
				if (streq(pn, "#address-cells") && l == 4)
					ac = (int)be32(v);
				else if (streq(pn, "#size-cells") && l == 4)
					sc = (int)be32(v);
			} else if (mem_depth && depth == mem_depth && streq(pn, "reg")) {
				len = l;
				val = v;
			}
			p = align4(v + l);
			break;
		}
		case FDT_NOP:
			break;
		default:
			return found;
		}
	}
}
