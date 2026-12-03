/*
 * -DPD_STATS: counters for the pre-decoded blocks (fast_pd.h), to see what a compiler for them would gain.
 * Host builds only. Every PD_STATS_EVERY million instructions (default 100) a cumulative record is appended
 * to the file PD_STATS_OUT (default pd_stats.txt); after PD_STATS_STOP million (default: never) the program exits
 * (the three are environment variables).
 *
 * Per uop run: its handler and what becomes of the flags it sets, from a scan of the rest of its block
 * (flags in two groups, C = carry and O = the others):
 *   dead     set again before anything reads them
 *   cond     read first by Jcc, SETcc, LOOPE or LOOPNE
 *   other    read first by ADC, SBB, RCL, RCR, CMC or PUSHF
 *   exit     still live at the block's end
 *   classic  still live at an instruction the decoder doesn't know
 */
#ifdef PDS_EARLY   /* the counters, for fast.h's code before fast_pd.h */
#define PDS_CTRS(X) \
	X(blocks_run)   /* blocks entered */ \
	X(link_hit)     /* entered through the previous block's link */ \
	X(get)          /* looked up in the hash */ \
	X(build) X(redo) X(patch) X(flush) \
	X(same) X(same_fail)   /* code compared with the block's copy; found changed */ \
	X(wrote)        /* a uop stored to a line with blocks' code */ \
	X(pd_slow)      /* a uop's instruction handed to tiny386 */ \
	X(slow)         /* all instructions handed to tiny386 */ \
	X(tlb_miss) X(mmio)
#define PDS_ENUM(n) PDS_##n,
enum { PDS_CTRS(PDS_ENUM) PDS_N };
#undef PDS_ENUM
#define PDS_CNAME(n) #n,
static const char *const pds_cname[PDS_N] = { PDS_CTRS(PDS_CNAME) };
#undef PDS_CNAME

static unsigned long long pds_ctr[PDS_N];
#define PDS(n) (pds_ctr[PDS_##n]++)
/* instructions handed to tiny386, by opcode (0F xx in the second half) and by bits 3-5 of the byte after it (modrm's reg field, where there is one) */
static unsigned long long pds_slowop[512][9];
static void pds_slow(const unsigned char *p)
{
	int n = 0;
	while (n++ < 6 && (*p == 0x66 || *p == 0x67 || (*p & 0xe7) == 0x26 || (*p & 0xfe) == 0x64 || *p == 0xf0 ||
			   *p == 0xf2 || *p == 0xf3))
		p++;
	int op = *p++;
	if (op == 0x0f) op = 256 + *p++;
	pds_slowop[op][0]++;
	pds_slowop[op][1 + ((*p >> 3) & 7)]++;
}
#define PDS_SLOW(ins) pds_slow(ins)
/* guest RAM accesses of uops through a model of the ESP32-P4's L2 cache as the port configures it
 * (512 KB, 128-byte lines; 8 ways assumed, LRU): a miss is a line read from PSRAM */
#define PDS_L2_SETS 512
static unsigned long pds_l2[PDS_L2_SETS][8];
static unsigned long long pds_mem_n, pds_mem_miss;
static inline void pds_mem(const void *p)
{
	const unsigned long line = (unsigned long) (uintptr_t) p >> 7;
	unsigned long *w = pds_l2[line & (PDS_L2_SETS - 1)];
	pds_mem_n++;
	if (w[0] == line) return;
	int k = 1;
	while (k < 8 && w[k] != line) k++;
	if (k == 8) { pds_mem_miss++; k = 7; }
	for (; k > 0; k--) w[k] = w[k - 1];
	w[0] = line;
}
#define PDS_MEM(p) pds_mem(p)
#else
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define PD_NAME(n) #n,
static const char *const pds_name[PD_N] = { PD_LIST(PD_NAME) };
#undef PD_NAME

enum { PDS_F_NONE, PDS_F_DEAD, PDS_F_COND, PDS_F_OTHER, PDS_F_EXIT, PDS_F_CLASSIC, PDS_F_N };
static const char *const pds_fname[PDS_F_N] = { "none", "dead", "cond", "other", "exit", "classic" };

static unsigned long long pds_flw[PD_N][PDS_F_N];   /* uops run, by handler and flag fate */
static unsigned long long pds_mode[2];              /* uops run in 32-bit / 16-bit code */

#define PDS_UOP() (pds_flw[pu->si][pu->fl]++, pds_mode[code16]++)
#define PDS_SET(u, hi) ((u)->si = (hi), (u)->fl = PDS_F_NONE)

static bool pds_pfx(const char *s, const char *p)
{
	while (*p)
		if (*s++ != *p++) return false;
	return true;
}

/* is the uop's shift count an immediate? (forms _ri and _mi) */
static bool pds_imm_form(const char *s)
{
	for (; s[0] && s[1] && s[2]; s++)
		if (s[0] == '_' && (s[1] == 'r' || s[1] == 'm') && s[2] == 'i') return true;
	return false;
}

/* flag groups (1 = C, 2 = the others) the uop writes, surely overwrites, and reads; *cond: the reader is a
 * condition */
static void pds_flags(const struct pd_uop *u, int *wr, int *kill, int *rd, bool *cond)
{
	static const u8 crd[8] = { 2, 1, 2, 3, 2, 2, 2, 2 };   /* O B Z BE S P L LE */
	const char *s = pds_name[u->si];
	*wr = *kill = *rd = 0;
	*cond = false;
	if (pds_pfx(s, "shld") || pds_pfx(s, "shrd") || pds_pfx(s, "add_") || pds_pfx(s, "or_") || pds_pfx(s, "and_") ||
	    pds_pfx(s, "sub_") || pds_pfx(s, "xor_") || pds_pfx(s, "cmp_") || pds_pfx(s, "test_") || pds_pfx(s, "neg_") ||
	    pds_pfx(s, "mul_") || pds_pfx(s, "imul")) {
		*wr = *kill = 3;
	} else if (pds_pfx(s, "adc_") || pds_pfx(s, "sbb_")) {
		*wr = *kill = 3;
		*rd = 1;
	} else if (pds_pfx(s, "inc_") || pds_pfx(s, "dec_")) {
		*wr = *kill = 2;
	} else if (pds_pfx(s, "shl_") || pds_pfx(s, "shr_") || pds_pfx(s, "sar_")) {
		*wr = 3;
		*kill = pds_imm_form(s) ? 3 : 0;   /* by CL: a count of 0 leaves them */
	} else if (pds_pfx(s, "rol_") || pds_pfx(s, "ror_") || pds_pfx(s, "rcl_") || pds_pfx(s, "rcr_")) {
		*wr = 1;
		*kill = pds_imm_form(s) ? 1 : 0;
		*rd = s[1] == 'c';
	} else if (pds_pfx(s, "clc") || pds_pfx(s, "stc")) {
		*wr = *kill = 1;
	} else if (pds_pfx(s, "cmc")) {
		*wr = *kill = *rd = 1;
	} else if (pds_pfx(s, "j16_") || pds_pfx(s, "j32_")) {
		const int c = u->si - (s[1] == '1' ? PD_j16_0 : PD_j32_0);
		*rd = crd[c >> 1];
		*cond = true;
	} else if (pds_pfx(s, "setcc")) {
		*rd = crd[(u->i & 15) >> 1];
		*cond = true;
	} else if (pds_pfx(s, "loope") || pds_pfx(s, "loopne")) {
		*rd = 2;
		*cond = true;
	} else if (pds_pfx(s, "pushf")) {
		*rd = 3;
	}
}

static void pds_analyze(struct pd_block *bk)
{
	for (int k = 0; k < bk->n; k++) {
		struct pd_uop *u = &bk->u[k];
		int wr, kill, rd;
		bool cond;
		u->fl = PDS_F_NONE;
		if (u->si == PD_end || u->si == PD_classic) continue;
		pds_flags(u, &wr, &kill, &rd, &cond);
		if (!wr) continue;
		u->fl = PDS_F_EXIT;
		for (int j = k + 1; j < bk->n; j++) {
			const struct pd_uop *v = &bk->u[j];
			int wr2, kill2, rd2;
			if (v->si == PD_end) break;
			if (v->si == PD_classic) { u->fl = PDS_F_CLASSIC; break; }
			pds_flags(v, &wr2, &kill2, &rd2, &cond);
			if (rd2 & wr) { u->fl = cond ? PDS_F_COND : PDS_F_OTHER; break; }
			wr &= ~kill2;
			if (!wr) { u->fl = PDS_F_DEAD; break; }
		}
	}
}
#define PDS_ANALYZE(bk) pds_analyze(bk)

struct pds_hot { unsigned long long w; unsigned bytes, uops; };
static int pds_hot_cmp(const void *a, const void *b)
{
	const unsigned long long x = ((const struct pds_hot *) a)->w, y = ((const struct pds_hot *) b)->w;
	return x < y ? 1 : x > y ? -1 : 0;
}

static void pds_dump(CPUI386 *cpu, FILE *f, int rec, double secs)
{
	fprintf(f, "== record %d cycle %ld secs %.3f\n", rec, cpu->cycle, secs);
	for (int i = 0; i < PD_N; i++) {
		unsigned long long t = 0;
		for (int k = 0; k < PDS_F_N; k++) t += pds_flw[i][k];
		if (!t) continue;
		fprintf(f, "uop %s", pds_name[i]);
		for (int k = 0; k < PDS_F_N; k++) fprintf(f, " %llu", pds_flw[i][k]);
		fprintf(f, "\n");
	}
	fprintf(f, "mode %llu %llu\n", pds_mode[0], pds_mode[1]);
	fprintf(f, "mem %llu %llu\n", pds_mem_n, pds_mem_miss);
	for (int i = 0; i < 512; i++) {
		if (!pds_slowop[i][0]) continue;
		fprintf(f, "slowop %s%02x", i >= 256 ? "0f" : "", i & 255);
		for (int k = 0; k < 9; k++) fprintf(f, " %llu", pds_slowop[i][k]);
		fprintf(f, "\n");
	}
	for (int i = 0; i < PDS_N; i++) fprintf(f, "ctr %s %llu\n", pds_cname[i], pds_ctr[i]);

	/* how concentrated: the blocks alive now, by uops run (runs x length) */
	if (pd_arena) {
		int n = 0;
		for (u8 *p = pd_arena; p < pd_free; p += sizeof(struct pd_block) + ((struct pd_block *) p)->cap) n++;
		struct pds_hot *h = malloc((n + 1) * sizeof(*h));
		if (!h) abort();
		unsigned long long tot = 0, acc = 0;
		unsigned long tb = 0, tu = 0;
		n = 0;
		for (u8 *p = pd_arena; p < pd_free; p += sizeof(struct pd_block) + ((struct pd_block *) p)->cap) {
			const struct pd_block *bk = (const struct pd_block *) p;
			if (!bk->n) continue;
			h[n].w = (unsigned long long) bk->runs * (bk->n - 1);
			h[n].bytes = bk->nbytes;
			h[n].uops = bk->n - 1;
			tot += h[n].w;
			tb += bk->nbytes;
			tu += bk->n - 1;
			n++;
		}
		qsort(h, n, sizeof(*h), pds_hot_cmp);
		fprintf(f, "live blocks %d bytes %lu uops %lu arena %ld\n", n, tb, tu, (long) (pd_free - pd_arena));
		static const int pct[] = { 50, 90, 99, 100 };
		unsigned long b = 0, u = 0;
		for (int i = 0, k = 0; i < n && k < 4; i++) {
			acc += h[i].w;
			b += h[i].bytes;
			u += h[i].uops;
			while (k < 4 && acc * 100 >= tot * pct[k] && tot) {
				fprintf(f, "cover %d%% blocks %d bytes %lu uops %lu\n", pct[k], i + 1, b, u);
				k++;
			}
		}
		free(h);
	}

	/* the text screen */
	if (cpu->cb.iomem_read8) {
		fprintf(f, "screen\n");
		for (int y = 0; y < 25; y++) {
			char ln[81];
			int e = 0;
			for (int x = 0; x < 80; x++) {
				u8 c = cpu->cb.iomem_read8(cpu->cb.iomem, 0xb8000 + 2 * (y * 80 + x));
				ln[x] = c >= 32 && c < 127 ? c : c ? '.' : ' ';
				if (ln[x] != ' ') e = x + 1;
			}
			ln[e] = 0;
			if (e) fprintf(f, "| %s\n", ln);
		}
	}
	fflush(f);
}

static void pds_tick(CPUI386 *cpu)
{
	static FILE *f;
	static long every, stop, next;
	static int rec;
	static struct timespec t0;
	if (!f) {
		const char *s;
		every = ((s = getenv("PD_STATS_EVERY")) ? atol(s) : 100) * 1000000L;
		stop = ((s = getenv("PD_STATS_STOP")) ? atol(s) : 0) * 1000000L;
		f = fopen((s = getenv("PD_STATS_OUT")) ? s : "pd_stats.txt", "w");
		if (!f) {
			perror("PD_STATS_OUT");
			abort();
		}
		next = every;
		clock_gettime(CLOCK_MONOTONIC, &t0);
	}
	if (cpu->cycle < next) return;
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	pds_dump(cpu, f, rec++, (t.tv_sec - t0.tv_sec) + (t.tv_nsec - t0.tv_nsec) * 1e-9);
	while (next <= cpu->cycle) next += every;
	if (stop && cpu->cycle >= stop) exit(0);
}
#define PDS_TICK(cpu) pds_tick(cpu)
#endif
