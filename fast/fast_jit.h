/*
 * FAST_JIT: native code for the pre-decoded blocks (fast_pd.h), generated with SLJIT (../sljit).
 *
 * A block that has run JIT_HOT times is compiled: its uops from the first one up to the first the compiler
 * doesn't know. The rest of the block, and everything else, stays with the uop handlers.
 *
 * Native code keeps the eight general registers in host registers. jit_tramp loads them from the CPU, jumps
 * into the block's code, and the code leaves through jit_exit_addr, which stores them back and returns
 *   k                 go on with uop k of the block it was left in, jit_bk (the first not compiled, or the
 *                     block's end)
 *   k | JIT_TAKEN     the jump of uop k was taken (JIT_IND: to jit_target; JIT_REL16: with a 16-bit eip)
 * The steps left are in jit_steps, counted as the handlers count them. A block whose jump goes back to its
 * own start loops in native code while steps are left; other jumps go on into the native code of the block
 * they are linked to (jit_goto).
 *
 * Flags: a uop's lazy flags (cpu->cc) are written only if something may read them before they are set
 * again: a later uop, or whatever runs after the code is left (jit_plan). A conditional jump right
 * after CMP, SUB, TEST and the like compares the operands, which are still in registers.
 *
 * Compiled: what jit_classify knows, register and memory forms. Memory operands go through the TLB as the
 * handlers' do (jit_lin).
 *
 * -DJIT_VERIFY: after each run of native code the same instructions are redone by tiny386 from the state
 * before, and registers, segments, flags, eip and the stores compared (slow). A host build exits with
 * status 1 if anything differed; the ESP32 port (idf.py -DJIT_VERIFY=1) prints the differences on the console.
 */
#include <stdio.h>
#include <stdlib.h>
#ifdef FAST_VERIFY
#error "FAST_VERIFY does not see native code: use JIT_VERIFY with USE_FAST=jit"
#endif

#if SLJIT_NUMBER_OF_SAVED_REGISTERS < 10 || SLJIT_NUMBER_OF_SCRATCH_REGISTERS < 6
#error "FAST_JIT needs 10 saved and 6 scratch registers (arm64, riscv)"
#endif

#ifndef JIT_HOT
#define JIT_HOT 2000
#endif
#ifndef JIT_ENTER_MIN
#define JIT_ENTER_MIN 2      /* uops a block's native code must have to be entered from the handlers */
#endif
#ifndef JIT_CODE_MAX         /* native code at most; all blocks go when there is more (pd_flush) */
#ifdef ESP_PLATFORM
#define JIT_CODE_MAX (3u << 20)
#else
#define JIT_CODE_MAX (64u << 20)
#endif
#endif
#define JIT_TAKEN 0x10000
#define JIT_IND 0x20000     /* with JIT_TAKEN: to jit_target (RET) */
#define JIT_REL16 0x40000   /* with JIT_TAKEN: the jump has a 16-bit eip */
#define JIT_SP16 0x40       /* in pd_block.jsegs: made for a 16-bit / a 32-bit stack pointer */
#define JIT_SP32 0x80

/* host registers */
#define JR_CPU SLJIT_S0
#define JR_G(i) SLJIT_S(1 + (i))    /* guest EAX ECX EDX EBX ESP EBP ESI EDI */
#define JR_STEPS SLJIT_S(9)
#define JR_SRC1 SLJIT_R3            /* the last flag-setting uop's operands and result (see jit_ctx.fz) */
#define JR_SRC2 SLJIT_R4
#define JR_DST SLJIT_R5
#define JIT_SCRATCHES 6
#define JIT_SAVEDS 10
#define JIT_ARGS SLJIT_ARGS2(W, P_R, P)   /* (code, cpu): code in R0, cpu in S0 */

static sljit_s32 jit_steps;
static sljit_u32 jit_bad;            /* in: the segments that can't be used, JIT_SP16 or JIT_SP32 for the stack that isn't */
/* Native code goes on into a block's without the handlers' checks if the block's jok is jit_id: it was
 * checked (jit_h_enter) and nothing the checks depend on has changed since: code written (pd_ep), jit_bad,
 * and where eip is in RAM (the base of CS, the TLB in use and its flushes). */
static sljit_u32 jit_id = 1;
static u32 jit_id_ep, jit_id_cs;
static unsigned jit_id_flushes;
static const void *jit_id_tlb;
static struct pd_block *jit_bk;      /* out: the block the code was left in */
static u32 jit_target;     /* out: eip jumped to (JIT_IND); jit_pushm: the value read, across the stack's check */
static sljit_uw jit_exit_addr;
static sljit_sw (*jit_tramp)(void *code, CPUI386 *cpu);
static bool jit_failed;
/* blocks compiled, refused (nothing known at their start), not compiled for an error (no memory, SLJIT's),
 * native code freed; times all blocks went for JIT_CODE_MAX */
unsigned long jit_n_compiled, jit_n_refused, jit_n_failed, jit_n_dropped, jit_n_full;
unsigned long jit_code_bytes;        /* native code now (each block's rounded up to 128 bytes, as the ESP32 port allocates it) */
static bool jit_full;                /* over JIT_CODE_MAX: pd_build flushes */
#ifdef JIT_MON   /* -DJIT_MON: for the ESP32 port's sysmon.c: runs of native code, instructions in them, changes of jit_id */
unsigned long jit_m_calls, jit_m_steps, jit_m_ids, jit_m_us;   /* (jit_m_us: microseconds in jit_compile, ESP32) */
#ifdef ESP_PLATFORM
int64_t esp_timer_get_time(void);
#endif
#endif
#ifdef JIT_STATS
static unsigned long long jit_n_enter, jit_n_enter_no, jit_n_id_ep, jit_n_id_ctx;
#endif
#ifdef JIT_STATS   /* -DJIT_STATS: totals on stderr at exit */
static unsigned long long jit_n_calls, jit_n_steps, jit_n_taken, jit_n_at[PD_N], jit_n_why[16];
/* why the code was left by a jump: the check of jit_goto that failed, in order (0 steps, 1 no link,
 * 2 jit_h_enter, 3 jeip); not set when a block's jump to its own start runs out of steps */
static sljit_u32 jit_why;
#define JIT_NAME(n) #n,
static const char *const jit_names[PD_N] = { PD_LIST(JIT_NAME) };
#undef JIT_NAME
static void jit_stats(void)
{
	fprintf(stderr, "jit: %lu blocks compiled, %lu refused, %lu failed, %lu dropped, %lu times full; %llu calls, %llu instructions in native code (%.1f a call)\n",
		jit_n_compiled, jit_n_refused, jit_n_failed, jit_n_dropped, jit_n_full, jit_n_calls, jit_n_steps, jit_n_calls ? (double) jit_n_steps / jit_n_calls : 0);
	fprintf(stderr, "jit: %llu blocks checked for going on in them (%llu without native code); jit_id changed %llu times for code writes, %llu for the window or segments\n",
		jit_n_enter, jit_n_enter_no, jit_n_id_ep, jit_n_id_ctx);
	fprintf(stderr, "jit: left by a jump %.1f%%; for the handler of (%% of calls):", 100.0 * jit_n_taken / (jit_n_calls + !jit_n_calls));
	for (int n = 0; n < 16; n++) {
		int best = 0;
		for (int i = 1; i < PD_N; i++)
			if (jit_n_at[i] > jit_n_at[best]) best = i;
		if (!jit_n_at[best]) break;
		fprintf(stderr, " %s %.1f", jit_names[best], 100.0 * jit_n_at[best] / jit_n_calls);
		jit_n_at[best] = 0;
	}
	fprintf(stderr, "\njit: jumps not followed (%% of calls):");
	for (int i = 0; i < 16; i++)
		if (jit_n_why[i]) fprintf(stderr, " %d: %.1f", i, 100.0 * jit_n_why[i] / jit_n_calls);
	fprintf(stderr, "\n");
}
#endif

/* ---- what the compiler knows of a uop */
enum {
	JK_NONE, JK_NOP, JK_MOV, JK_ALU, JK_INCDEC, JK_LEA, JK_MOVX, JK_JCC, JK_PUSH, JK_POP, JK_JMP, JK_CALL, JK_RET,
	JK_ADC, JK_SHIFT, JK_NOT, JK_NEG, JK_XCHG, JK_SETCC, JK_IMUL, JK_CBW, JK_LEAVE, JK_LOOP, JK_PUSHS, JK_POPS,
	JK_MOVSR, JK_MOVRS, JK_PUSHM, JK_JMPI, JK_CALLI
};
enum { JF_ADD, JF_OR, JF_ADC, JF_SBB, JF_AND, JF_SUB, JF_XOR, JF_CMP, JF_TEST };   /* as PD_LIST orders them */
enum { JFORM_RR, JFORM_RM, JFORM_MR, JFORM_RI, JFORM_MI };
struct jit_op {
	u8 kind;
	u8 fam;      /* ALU: JF_*; INCDEC: 0 inc, 1 dec; MOVX: 1 sign-extending; JCC: the condition; PUSH: 1 immediate;
	              * RET: 1 with a count; ADC: JF_ADC or JF_SBB; SHIFT: 0 shl, 1 shr, 2 sar; IMUL: 1 with a number;
	              * CBW: 0 cbw, 1 cwde, 2 cwd, 3 cdq */
	u8 form;     /* MOV, ALU, ADC: JFORM_*; MOVX: the source's size; SHIFT: 0 _ri, 1 _rc, 2 _mi, 3 _mc */
	u8 size;     /* operand size 0 1 2 = 8 16 32 bits (MOVX, LEA: the destination's) */
	u8 mem;      /* has a memory operand */
	u8 aux;      /* SHIFT by a number: the count */
	u8 need;     /* its flags must be written (jit_plan) */
	u8 live;     /* the flag groups live before it (jit_plan) */
};

static int jit_index(const struct pd_uop *u)
{
	for (int i = 0; i < PD_N; i++)
		if (pd_h[i] == u->h) return i;
	return -1;
}

static struct jit_op jit_classify(int hi)
{
	struct jit_op o = { JK_NONE };
	if (hi == PD_nop) {
		o.kind = JK_NOP;
	} else if (hi >= PD_mov_rrb && hi < PD_mov_rrb + 15) {
		o.kind = JK_MOV;
		o.form = (hi - PD_mov_rrb) / 3;
		o.size = (hi - PD_mov_rrb) % 3;
		o.mem = o.form != JFORM_RR && o.form != JFORM_RI;
	} else if (hi >= PD_add_rrb && hi < PD_add_rrb + 9 * 15) {
		const int off = hi - PD_add_rrb;
		o.fam = off / 15;
		o.form = off % 15 / 3;
		o.size = off % 3;
		o.mem = o.form != JFORM_RR && o.form != JFORM_RI;
		o.kind = o.fam == JF_ADC || o.fam == JF_SBB ? JK_ADC : JK_ALU;
	} else if (hi >= PD_inc_rb && hi < PD_inc_rb + 12) {   /* inc_r, inc_m, dec_r, dec_m */
		const int off = hi - PD_inc_rb;
		o.kind = JK_INCDEC;
		o.fam = off >= 6;
		o.mem = off / 3 & 1;
		o.size = off % 3;
	} else if (hi == PD_leaw || hi == PD_lead) {
		o.kind = JK_LEA;
		o.size = hi == PD_leaw ? 1 : 2;
	} else if (hi >= PD_zbw_r && hi < PD_zbw_r + 12) {   /* zbw zbd zwd sbw sbd swd, each _r _m */
		const int off = hi - PD_zbw_r, t = off / 2 % 3;
		o.kind = JK_MOVX;
		o.fam = off >= 6;
		o.mem = off & 1;
		o.form = t == 2;
		o.size = t == 0 ? 1 : 2;
	} else if (hi >= PD_push_rw && hi <= PD_push_id) {   /* push_rw push_rd pop_rw pop_rd push_iw push_id */
		const int off = hi - PD_push_rw;
		o.kind = off == 2 || off == 3 ? JK_POP : JK_PUSH;
		o.fam = off >= 4;
		o.size = 1 + (off & 1);
	} else if (hi >= PD_jmp16 && hi <= PD_reti32) {      /* jmp call ret reti, each 16 32 */
		static const u8 kind[] = { JK_JMP, JK_CALL, JK_RET, JK_RET };
		const int off = hi - PD_jmp16;
		o.kind = kind[off / 2];
		o.fam = off >= 6;
		o.size = 1 + (off & 1);
	} else if (hi >= PD_shl_rib && hi < PD_shl_rib + 3 * 12) {   /* shl shr sar, each _ri _rc _mi _mc */
		const int off = hi - PD_shl_rib;
		o.kind = JK_SHIFT;
		o.fam = off / 12;
		o.form = off % 12 / 3;
		o.mem = o.form >= 2;
		o.size = off % 3;
	} else if (hi >= PD_not_rb && hi < PD_not_rb + 12) {         /* not_r not_m neg_r neg_m */
		const int off = hi - PD_not_rb;
		o.kind = off >= 6 ? JK_NEG : JK_NOT;
		o.mem = off / 3 & 1;
		o.size = off % 3;
	} else if (hi >= PD_xchg_rrb && hi < PD_xchg_rrb + 3) {
		o.kind = JK_XCHG;
		o.size = hi - PD_xchg_rrb;
	} else if (hi == PD_setcc_r) {
		o.kind = JK_SETCC;
	} else if (hi >= PD_imul2_rw && hi <= PD_imul3_md) {         /* imul2 imul3, each _rw _rd _mw _md */
		const int off = hi - PD_imul2_rw;
		o.kind = JK_IMUL;
		o.fam = off >= 4;
		o.mem = off / 2 & 1;
		o.size = 1 + (off & 1);
	} else if (hi >= PD_cbw && hi <= PD_cdq) {
		o.kind = JK_CBW;
		o.fam = hi - PD_cbw;
	} else if (hi == PD_leavew || hi == PD_leaved) {
		o.kind = JK_LEAVE;
		o.size = hi == PD_leavew ? 1 : 2;
	} else if (hi == PD_loop16 || hi == PD_loop32) {
		o.kind = JK_LOOP;
		o.size = hi == PD_loop16 ? 1 : 2;
	} else if (hi == PD_push_sw || hi == PD_push_sd) {
		o.kind = JK_PUSHS;
		o.size = hi == PD_push_sw ? 1 : 2;
	} else if (hi == PD_pop_sw || hi == PD_pop_sd) {
		o.kind = JK_POPS;
		o.size = hi == PD_pop_sw ? 1 : 2;
	} else if (hi == PD_mov_sr || hi == PD_mov_sm) {
		o.kind = JK_MOVSR;
		o.mem = hi == PD_mov_sm;
	} else if (hi == PD_mov_rs || hi == PD_mov_ms) {
		o.kind = JK_MOVRS;
		o.mem = hi == PD_mov_ms;
	} else if (hi == PD_push_mw || hi == PD_push_md) {
		o.kind = JK_PUSHM;
		o.mem = 1;
		o.size = hi == PD_push_mw ? 1 : 2;
	} else if (hi >= PD_jmpi_rw && hi <= PD_calli_md) {          /* jmpi calli, each _rw _rd _mw _md */
		const int off = hi - PD_jmpi_rw;
		o.kind = off >= 4 ? JK_CALLI : JK_JMPI;
		o.mem = off / 2 & 1;
		o.size = 1 + (off & 1);
	} else if (hi >= PD_j16_0 && hi < PD_j16_0 + 16) {
		o.kind = JK_JCC;
		o.fam = hi - PD_j16_0;
		o.size = 1;
	} else if (hi >= PD_j32_0 && hi < PD_j32_0 + 16) {
		o.kind = JK_JCC;
		o.fam = hi - PD_j32_0;
		o.size = 2;
	}
	return o;
}

static struct jit_op jit_classify_u(const struct pd_uop *u)
{
	struct jit_op o = jit_classify(jit_index(u));
	if (o.kind == JK_SHIFT && !(o.form & 1)) o.aux = u->i & 31;
	return o;
}

/* Which uops must write their flags: backwards over the n compiled uops, with all flags live where the
 * code is left at its end or by a jump. Flags in two groups, 1 = CF, 2 = the others: INC and DEC keep CF,
 * and writing theirs reads it (as tiny386's INC does).
 * Native code also leaves before a uop whose memory operand it can't reach (jit_mem). The uop handlers
 * go on from there and set the same flags again, so nothing reads the ones left out; only an exception
 * or interrupt in between sees older arithmetic flags. */
static void jit_plan(struct jit_op *op, int n)
{
	int live = 3;
	for (int j = n - 1; j >= 0; j--) {
		int wr = 0, rd = 0;
		bool always = false;   /* reads flags also when it needn't write any */
		switch (op[j].kind) {
		case JK_JCC: case JK_JMP: case JK_CALL: case JK_RET: case JK_LOOP: case JK_JMPI: case JK_CALLI: live = 3; break;
		case JK_ALU: case JK_NEG: case JK_IMUL: wr = 3; break;
		case JK_INCDEC: wr = 2; rd = 1; break;
		case JK_ADC: wr = 3; rd = 1; always = true; break;
		case JK_SETCC: rd = 3; always = true; break;
		case JK_SHIFT:   /* by 0: no flags change */
			if (op[j].form & 1) rd = 3, always = true;
			else if (op[j].aux) wr = 3;
			break;
		}
		op[j].need = (wr & live) != 0;
		live = (live & ~wr) | (op[j].need || always ? rd : 0);
		op[j].live = live;
	}
}

/* ---- helpers called from native code */
static sljit_s32 SLJIT_FUNC jit_h_cond(CPUI386 *cpu, sljit_s32 c)
{
	return fast_cond(cpu, c);
}

/* the flags of INC and DEC (INCDEC_helper); returns dst */
static sljit_s32 SLJIT_FUNC jit_h_incdec(CPUI386 *cpu, sljit_s32 dst, sljit_s32 op)
{
	const int cf = get_CF(cpu);
	cpu->cc.dst = dst;
	cpu->cc.op = op;
	SET_BIT(cpu->flags, cf, CF);
	cpu->cc.mask = PF | AF | ZF | SF | OF;
	return dst;
}

/* A block native code wants to go on in: the block if it may (what pd_go, pd_run and pd_start check), else
 * NULL, and the handlers see to it. (Not code16: a link is to a block of the linker's code size. Not
 * JIT_ENTER_MIN.) */
struct fast_win;
static noinline bool fast_window(CPUI386 *cpu, uword eip, struct fast_win *w);
static inline bool pd_same(const struct pd_block *bk);
static void *SLJIT_FUNC jit_h_enter(CPUI386 *cpu, struct pd_block *bk)
{
#ifdef JIT_STATS
	jit_n_enter++;
#endif
#ifdef JIT_STATS
	if (!bk->native) jit_n_enter_no++;
#endif
	if (!bk->native) return NULL;
	if (bk->ep != pd_ep) {   /* its code may have been written */
		if (bk->dhi && bk->dep == pd_ep) return NULL;
		bk->dhi = 0;
		if (!pd_same(bk)) return NULL;
		bk->ep = pd_ep;
	}
	/* the eip it is made for is where it is, and it is in the code window there (which may be another page's
	 * than the window the handlers have: the pd_start hook sees to that) */
	struct fast_win w;
	if ((bk->jsegs & jit_bad) || !fast_window(cpu, bk->jeip, &w) || w.pc != bk->host || bk->span >= w.len - (uword) (w.pc - w.lo))
		return NULL;
	bk->jok = jit_id;
	return bk;
}

/* Operations by tiny386's own code (flags as it sets them): a op b */
#define JH_L(v) (v)
#define JH_S(v, r) ((v) = (r))
#define JH2(name, T, OP) \
static sljit_u32 SLJIT_FUNC jit_h_##name(CPUI386 *cpu, sljit_u32 a_, sljit_u32 b_) \
{ \
	T ta = a_, tb = b_; \
	OP(ta, tb, JH_L, JH_S, JH_L, JH_S) \
	return ta; \
}
#define JH1(name, T, OP) \
static sljit_u32 SLJIT_FUNC jit_h_##name(CPUI386 *cpu, sljit_u32 a_, sljit_u32 b_) \
{ \
	T ta = a_; \
	OP(ta, JH_L, JH_S) \
	return ta; \
}
#define JH3(name, T, OP) \
static sljit_u32 SLJIT_FUNC jit_h_##name(CPUI386 *cpu, sljit_u32 a_, sljit_u32 b_) \
{ \
	T ta = 0, tb = a_, tc = b_; \
	OP(ta, tb, tc, JH_L, JH_S, JH_L, JH_S) \
	return ta; \
}
JH2(adcb, u8, ADCb) JH2(adcw, u16, ADCw) JH2(adcd, u32, ADCd)
JH2(sbbb, u8, SBBb) JH2(sbbw, u16, SBBw) JH2(sbbd, u32, SBBd)
JH2(shlb, u8, SHLb) JH2(shlw, u16, SHLw) JH2(shld, u32, SHLd)
JH2(shrb, u8, SHRb) JH2(shrw, u16, SHRw) JH2(shrd, u32, SHRd)
JH2(sarb, u8, SARb) JH2(sarw, u16, SARw) JH2(sard, u32, SARd)
JH1(negb, u8, NEGb) JH1(negw, u16, NEGw) JH1(negd, u32, NEGd)
JH2(imul2w, u16, IMUL2w) JH2(imul2d, u32, IMUL2d)
JH3(imul3w, u16, IMUL2wIw) JH3(imul3d, u32, IMUL2dId)
typedef sljit_u32 SLJIT_FUNC jit_h2_fn(CPUI386 *cpu, sljit_u32 a, sljit_u32 b);

/* a segment register loaded outside protected mode (PD_LOAD_SEG); 0: not for native code */
static sljit_s32 SLJIT_FUNC jit_h_loadseg(CPUI386 *cpu, sljit_s32 sg, sljit_u32 sel)
{
	if ((cpu->cr0 & 1) && !(cpu->flags & VM)) return 0;
	sel &= 0xffff;
	cpu->seg[sg].sel = sel;
	cpu->seg[sg].base = sel << 4;
	cpu->seg[sg].limit = 0xffff;
	cpu->seg[sg].flags = 0;
	return 1;
}

static sljit_uw jit_tmp;   /* a value of native code kept over a call */

/* host address of a memory operand the TLB didn't have, or NULL (the uop handler then does the uop) */
static void *SLJIT_FUNC jit_h_miss(CPUI386 *cpu, sljit_u32 lin, sljit_s32 size_wr)
{
	return ftlb_miss(cpu, lin, size_wr & 0xff, size_wr >> 8);
}

#ifdef JIT_VERIFY
/* stores of native code, to undo them */
#ifdef ESP_PLATFORM   /* (no room for the log in internal RAM: from the PSRAM heap, jit_init) */
#define JV_LOG_N 16384
void *jit_work_alloc(size_t size);
static struct jv_store { u8 *p; u8 size; u8 old[4], new[4]; } *jv_log;
#else
#define JV_LOG_N 65536
static struct jv_store { u8 *p; u8 size; u8 old[4], new[4]; } jv_log[JV_LOG_N];
#endif
static int jv_nlog;
static void *SLJIT_FUNC jv_h_store(u8 *p, sljit_s32 size)
{
	if (jv_nlog < JV_LOG_N) {
		jv_log[jv_nlog].p = p;
		jv_log[jv_nlog].size = size;
		memcpy(jv_log[jv_nlog].old, p, size);
	}
	jv_nlog++;
	return p;
}
#endif

/* ---- code generation */
enum { FZ_NONE, FZ_RES, FZ_SUB, FZ_LOGIC };   /* what JR_SRC1, JR_SRC2, JR_DST hold of the flags in cpu->cc */
struct jit_ctx {
	struct sljit_compiler *C;
	CPUI386 *cpu;
	int fz;
	bool sp32;       /* made for a 32-bit stack pointer */
	struct pd_block *bk;
	u32 eip;         /* of the block's start: the code is made for it */
	unsigned segs;   /* the segments of the memory operands, JIT_SP16 or JIT_SP32 if the stack is used */
	int npend;
	struct { struct sljit_jump *j; int k; bool rel16; sword t; } pend[PD_MAX];   /* jumps taken: their code comes after the block's */
	int ncold;
	struct {         /* out of line: memory operands off the fast way (a uop has 3 at most: a read and a stack store's 2) */
		struct sljit_jump *j;
		struct sljit_label *back;   /* TLB miss: where to go on with the host address; NULL: leave */
		u8 k, size, wr, fz;
	} cold[3 * PD_MAX];
};

#define JE(x) do { if (x) return false; } while (0)
#define JIMM(v) SLJIT_IMM, (sljit_sw) (sljit_s32) (v)
#define JOP1(op, d, s) JE(sljit_emit_op1(C, (op), (d), 0, (s), 0))
#define JOP1I(op, d, v) JE(sljit_emit_op1(C, (op), (d), 0, JIMM(v)))
#define JOP2(op, d, a, b) JE(sljit_emit_op2(C, (op) | SLJIT_32, (d), 0, (a), 0, (b), 0))
#define JOP2I(op, d, a, v) JE(sljit_emit_op2(C, (op) | SLJIT_32, (d), 0, (a), 0, JIMM(v)))
#define JCC_FIELD(f) SLJIT_MEM1(JR_CPU), (sljit_sw) offsetof(CPUI386, cc.f)
#define JST_CC(f, r) JE(sljit_emit_op1(C, SLJIT_MOV32, JCC_FIELD(f), (r), 0))
#define JST_CCI(f, v) JE(sljit_emit_op1(C, SLJIT_MOV32, JCC_FIELD(f), JIMM(v)))

/* dst = guest register r of the size, zero- or sign-extended (8 bits: AL CL DL BL AH CH DH BH) */
static bool jit_ld(struct sljit_compiler *C, int dst, int size, int r, bool sx)
{
	if (size == 2) {
		JOP1(SLJIT_MOV32, dst, JR_G(r));
	} else if (size == 1) {
		JOP1(sx ? SLJIT_MOV32_S16 : SLJIT_MOV32_U16, dst, JR_G(r));
	} else if (r < 4) {
		JOP1(sx ? SLJIT_MOV32_S8 : SLJIT_MOV32_U8, dst, JR_G(r));
	} else {
		JOP2I(SLJIT_LSHR, dst, JR_G(r - 4), 8);
		JOP1(sx ? SLJIT_MOV32_S8 : SLJIT_MOV32_U8, dst, dst);
	}
	return true;
}

/* guest register r of the size = src (kept; R2 is used) */
static bool jit_st(struct sljit_compiler *C, int size, int r, int src)
{
	if (size == 2) {
		JOP1(SLJIT_MOV32, JR_G(r), src);
	} else if (size == 1) {
		JOP2I(SLJIT_AND, SLJIT_R2, src, 0xffff);
		JOP2I(SLJIT_AND, JR_G(r), JR_G(r), 0xffff0000);
		JOP2(SLJIT_OR, JR_G(r), JR_G(r), SLJIT_R2);
	} else if (r < 4) {
		JOP2I(SLJIT_AND, SLJIT_R2, src, 0xff);
		JOP2I(SLJIT_AND, JR_G(r), JR_G(r), 0xffffff00);
		JOP2(SLJIT_OR, JR_G(r), JR_G(r), SLJIT_R2);
	} else {
		JOP2I(SLJIT_AND, SLJIT_R2, src, 0xff);
		JOP2I(SLJIT_SHL, SLJIT_R2, SLJIT_R2, 8);
		JOP2I(SLJIT_AND, JR_G(r - 4), JR_G(r - 4), 0xffff00ff);
		JOP2(SLJIT_OR, JR_G(r - 4), JR_G(r - 4), SLJIT_R2);
	}
	return true;
}

static sljit_s32 jit_sext(int size, u32 v)
{
	return size == 0 ? (s8) v : size == 1 ? (s16) v : (s32) v;
}

/* JR_SRC1, JR_SRC2, JR_DST again after a call, from cpu->cc */
static bool jit_reload(struct sljit_compiler *C, int fz)
{
	if (fz == FZ_SUB) {
		JE(sljit_emit_op1(C, SLJIT_MOV32, JR_SRC1, 0, JCC_FIELD(src1)));
		JE(sljit_emit_op1(C, SLJIT_MOV32, JR_SRC2, 0, JCC_FIELD(src2)));
	}
	if (fz != FZ_NONE) JE(sljit_emit_op1(C, SLJIT_MOV32, JR_DST, 0, JCC_FIELD(dst)));
	return true;
}

/* the general register a uop's base or index pointer is, or -1 */
static int jit_ea_reg(const CPUI386 *cpu, const u32 *p)
{
	return p == &pd_zero ? -1 : (int) (((const u8 *) p - (const u8 *) &cpu->gprx[0]) / sizeof(cpu->gprx[0]));
}

/* R0 = the uop's effective address (PD_EA); R1 is used */
static bool jit_ea(struct jit_ctx *x, const struct pd_uop *u)
{
	struct sljit_compiler *C = x->C;
	const int b = jit_ea_reg(x->cpu, u->b), i = jit_ea_reg(x->cpu, u->x);
	if (b >= 0) JOP1(SLJIT_MOV32, SLJIT_R0, JR_G(b));
	else JOP1I(SLJIT_MOV32, SLJIT_R0, u->d);
	if (i >= 0) {
		if (u->scl) {
			JOP2I(SLJIT_SHL, SLJIT_R1, JR_G(i), u->scl);
			JOP2(SLJIT_ADD, SLJIT_R0, SLJIT_R0, SLJIT_R1);
		} else {
			JOP2(SLJIT_ADD, SLJIT_R0, SLJIT_R0, JR_G(i));
		}
	}
	if (b >= 0 && u->d) JOP2I(SLJIT_ADD, SLJIT_R0, SLJIT_R0, u->d);
	if (u->ams) JOP2I(SLJIT_AND, SLJIT_R0, SLJIT_R0, 0xffffffffu >> u->ams);
	return true;
}

static bool jit_lea(struct jit_ctx *x, const struct pd_uop *u, struct jit_op o)
{
	JE(!jit_ea(x, u));
	return jit_st(x->C, o.size, u->r, SLJIT_R0);
}

/* R0 = the host address of uop k's memory operand of 1 << size bytes, as PD_PTR; R1, R2 are used.
 * Not in the TLB: jit_h_miss. Not RAM, faulting, or a store to a line with blocks' code: native code is
 * left before the uop, for its handler. So nothing of the uop may be done before this. */
static bool jit_lin(struct jit_ctx *x, int sg, int k, int size, bool wr)   /* R0: the offset in segment sg */
{
	struct sljit_compiler *C = x->C;
	const int bytes = 1 << size;
	_Static_assert(sizeof(struct ftlb_entry) == 16, "ftlb_entry is indexed by a shift");
	x->segs |= 1u << sg;
	JE(sljit_emit_op2(C, SLJIT_ADD32, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_MEM1(JR_CPU),
			  (sljit_sw) ((const u8 *) &x->cpu->seg[sg].base - (const u8 *) x->cpu)));
	JE(sljit_emit_op1(C, SLJIT_MOV_U32, SLJIT_R0, 0, SLJIT_R0, 0));
	/* R1 = the TLB entry */
	JE(sljit_emit_op2(C, SLJIT_LSHR, SLJIT_R1, 0, SLJIT_R0, 0, SLJIT_IMM, 8));
	JE(sljit_emit_op2(C, SLJIT_AND, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, (FTLB_N - 1) << 4));
	JE(sljit_emit_op2(C, SLJIT_ADD, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_MEM0(), (sljit_sw) &ftlb));
	/* R2 = the page of the last byte */
	if (bytes == 1) {
		JE(sljit_emit_op2(C, SLJIT_LSHR, SLJIT_R2, 0, SLJIT_R0, 0, SLJIT_IMM, 12));
	} else {
		JOP2I(SLJIT_ADD, SLJIT_R2, SLJIT_R0, bytes - 1);
		JOP2I(SLJIT_LSHR, SLJIT_R2, SLJIT_R2, 12);
	}
	struct sljit_jump *miss = sljit_emit_cmp(C, SLJIT_NOT_EQUAL | SLJIT_32, SLJIT_R2, 0, SLJIT_MEM1(SLJIT_R1),
						 wr ? offsetof(struct ftlb_entry, wtag) : offsetof(struct ftlb_entry, rtag));
	JE(!miss);
	JE(sljit_emit_op2(C, SLJIT_ADD, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_R1), offsetof(struct ftlb_entry, delta)));
	struct sljit_label *back = sljit_emit_label(C);
	JE(!back);
	x->cold[x->ncold].j = miss;
	x->cold[x->ncold].back = back;
	x->cold[x->ncold].k = k;
	x->cold[x->ncold].size = bytes;
	x->cold[x->ncold].wr = wr;
	x->cold[x->ncold].fz = x->fz;
	x->ncold++;
	if (!wr) return true;
	/* PD_WROTE: R1 = the RAM address; its line's bit in pd_codeln */
	JE(sljit_emit_op2(C, SLJIT_SUB, SLJIT_R1, 0, SLJIT_R0, 0, SLJIT_MEM1(JR_CPU), (sljit_sw) offsetof(CPUI386, phys_mem)));
	JE(sljit_emit_op1(C, SLJIT_MOV_U32, SLJIT_R2, 0, SLJIT_MEM0(), (sljit_sw) &pd_ram));
	struct sljit_jump *beyond = sljit_emit_cmp(C, SLJIT_GREATER_EQUAL, SLJIT_R1, 0, SLJIT_R2, 0);
	JE(!beyond);
	JE(sljit_emit_op2(C, SLJIT_LSHR, SLJIT_R2, 0, SLJIT_R1, 0, SLJIT_IMM, 12));
	JE(sljit_emit_op2(C, SLJIT_SHL, SLJIT_R2, 0, SLJIT_R2, 0, SLJIT_IMM, 2));
	JE(sljit_emit_op2(C, SLJIT_ADD, SLJIT_R2, 0, SLJIT_R2, 0, SLJIT_MEM0(), (sljit_sw) &pd_codeln));
	JE(sljit_emit_op1(C, SLJIT_MOV32, SLJIT_R2, 0, SLJIT_MEM1(SLJIT_R2), 0));
	JOP2I(SLJIT_LSHR, SLJIT_R1, SLJIT_R1, 7);
	JOP2I(SLJIT_AND, SLJIT_R1, SLJIT_R1, 31);
	JOP2(SLJIT_LSHR, SLJIT_R2, SLJIT_R2, SLJIT_R1);
	JOP2I(SLJIT_AND, SLJIT_R2, SLJIT_R2, 1);
	struct sljit_jump *code = sljit_emit_cmp(C, SLJIT_NOT_EQUAL | SLJIT_32, SLJIT_R2, 0, SLJIT_IMM, 0);
	JE(!code);
	x->cold[x->ncold].j = code;
	x->cold[x->ncold].back = NULL;
	x->cold[x->ncold].k = k;
	x->ncold++;
	struct sljit_label *l = sljit_emit_label(C);
	JE(!l);
	sljit_set_label(beyond, l);
#ifdef JIT_VERIFY
	JOP1I(SLJIT_MOV32, SLJIT_R1, bytes);
	JE(sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARGS2(P, P, 32), SLJIT_IMM, SLJIT_FUNC_ADDR(jv_h_store)));
	JE(!jit_reload(C, x->fz));
#endif
	return true;
}

static bool jit_mem(struct jit_ctx *x, const struct pd_uop *u, int k, int size, bool wr)
{
	JE(!jit_ea(x, u));
	return jit_lin(x, u->sg, k, size, wr);
}

/* R0 = the host address of the stack slot at ESP + d (PD_STACK) */
static bool jit_stack(struct jit_ctx *x, int k, int d, int size, bool wr)
{
	struct sljit_compiler *C = x->C;
	if (d) JOP2I(SLJIT_ADD, SLJIT_R0, JR_G(4), d);
	else JOP1(SLJIT_MOV32, SLJIT_R0, JR_G(4));
	if (!x->sp32) JOP2I(SLJIT_AND, SLJIT_R0, SLJIT_R0, 0xffff);
	x->segs |= x->sp32 ? JIT_SP32 : JIT_SP16;
	return jit_lin(x, SEG_SS, k, size, wr);
}

/* ESP += d (SP_ADD); R1, R2 are used */
static bool jit_spadd(struct jit_ctx *x, int d)
{
	struct sljit_compiler *C = x->C;
	if (x->sp32) {
		JOP2I(SLJIT_ADD, JR_G(4), JR_G(4), d);
		return true;
	}
	JOP2I(SLJIT_ADD, SLJIT_R1, JR_G(4), d);
	return jit_st(C, 1, 4, SLJIT_R1);
}

/* dst = the memory operand at R0, zero- or sign-extended; the memory operand = src */
static bool jit_ldm(struct sljit_compiler *C, int dst, int size, bool sx)
{
	const int op = size == 2 ? SLJIT_MOV32 : size == 1 ? (sx ? SLJIT_MOV32_S16 : SLJIT_MOV32_U16) :
							     (sx ? SLJIT_MOV32_S8 : SLJIT_MOV32_U8);
	JE(sljit_emit_op1(C, op, dst, 0, SLJIT_MEM1(SLJIT_R0), 0));
	return true;
}

static bool jit_stm(struct sljit_compiler *C, int size, int src)
{
	JE(sljit_emit_op1(C, size == 2 ? SLJIT_MOV32 : size == 1 ? SLJIT_MOV32_U16 : SLJIT_MOV32_U8, SLJIT_MEM1(SLJIT_R0), 0,
			  src, 0));
	return true;
}

static bool jit_mov(struct jit_ctx *x, const struct pd_uop *u, int k, struct jit_op o)
{
	struct sljit_compiler *C = x->C;
	if (o.mem) JE(!jit_mem(x, u, k, o.size, o.form != JFORM_RM));
	switch (o.form) {
	case JFORM_RR:
		if (o.size == 2) {
			JOP1(SLJIT_MOV32, JR_G(u->rm), JR_G(u->r));
			return true;
		}
		JE(!jit_ld(C, SLJIT_R0, o.size, u->r, false));
		return jit_st(C, o.size, u->rm, SLJIT_R0);
	case JFORM_RI:
		if (o.size == 2) {
			JOP1I(SLJIT_MOV32, JR_G(u->rm), u->i);
			return true;
		}
		JOP1I(SLJIT_MOV32, SLJIT_R0, u->i);
		return jit_st(C, o.size, u->rm, SLJIT_R0);
	case JFORM_RM:
		if (o.size == 2) return jit_ldm(C, JR_G(u->r), 2, false);
		JE(!jit_ldm(C, SLJIT_R1, o.size, false));
		return jit_st(C, o.size, u->r, SLJIT_R1);
	case JFORM_MR:
		if (o.size || u->r < 4) return jit_stm(C, o.size, JR_G(u->r));
		JE(!jit_ld(C, SLJIT_R1, 0, u->r, false));
		return jit_stm(C, 0, SLJIT_R1);
	default:
		JOP1I(SLJIT_MOV32, SLJIT_R1, u->i);
		return jit_stm(C, o.size, SLJIT_R1);
	}
}

static bool jit_alu(struct jit_ctx *x, const struct pd_uop *u, int k, struct jit_op o)
{
	static const int sop[] = { SLJIT_ADD, SLJIT_OR, 0, 0, SLJIT_AND, SLJIT_SUB, SLJIT_XOR, SLJIT_SUB, SLJIT_AND };
	static const int ccop[] = { CC_ADD, CC_OR, 0, 0, CC_AND, CC_SUB, CC_XOR, CC_SUB, CC_AND };
	struct sljit_compiler *C = x->C;
	const bool imm = o.form == JFORM_RI || o.form == JFORM_MI, store = o.fam != JF_CMP && o.fam != JF_TEST;
	const bool dmem = o.form == JFORM_MR || o.form == JFORM_MI, smem = o.form == JFORM_RM;
	const bool arith = o.fam == JF_ADD || o.fam == JF_SUB || o.fam == JF_CMP;
	const int a = o.form == JFORM_RM ? u->r : u->rm, b = u->r, op = sop[o.fam];   /* a: the register operated on */
	if (o.mem) JE(!jit_mem(x, u, k, o.size, dmem && store));
	if (!o.need) {
		if (!store) return true;
		if (o.size == 2 && !dmem) {
			if (imm) JOP2I(op, JR_G(a), JR_G(a), u->i);
			else if (smem) JE(sljit_emit_op2(C, op | SLJIT_32, JR_G(a), 0, JR_G(a), 0, SLJIT_MEM1(SLJIT_R0), 0));
			else JOP2(op, JR_G(a), JR_G(a), JR_G(b));
			return true;
		}
		if (dmem) JE(!jit_ldm(C, SLJIT_R1, o.size, false));
		else JE(!jit_ld(C, SLJIT_R1, o.size, a, false));
		if (imm) {
			JOP2I(op, SLJIT_R1, SLJIT_R1, jit_sext(o.size, u->i));
		} else {
			if (smem) JE(!jit_ldm(C, SLJIT_R2, o.size, false));
			else JE(!jit_ld(C, SLJIT_R2, o.size, b, false));
			JOP2(op, SLJIT_R1, SLJIT_R1, SLJIT_R2);
		}
		return dmem ? jit_stm(C, o.size, SLJIT_R1) : jit_st(C, o.size, a, SLJIT_R1);
	}
	/* as AOP0_helper and LOP0_helper: operands and result sign-extended from the operand size */
	if (dmem) JE(!jit_ldm(C, JR_SRC1, o.size, true));
	else JE(!jit_ld(C, JR_SRC1, o.size, a, true));
	if (imm) JOP1I(SLJIT_MOV32, JR_SRC2, jit_sext(o.size, u->i));
	else if (smem) JE(!jit_ldm(C, JR_SRC2, o.size, true));
	else JE(!jit_ld(C, JR_SRC2, o.size, b, true));
	JOP2(op, JR_DST, JR_SRC1, JR_SRC2);
	if (arith && o.size < 2) JOP1(o.size ? SLJIT_MOV32_S16 : SLJIT_MOV32_S8, JR_DST, JR_DST);
	if (arith) {
		JST_CC(src1, JR_SRC1);
		JST_CC(src2, JR_SRC2);
	}
	JST_CC(dst, JR_DST);
	JST_CCI(op, ccop[o.fam]);
	JST_CCI(mask, arith ? CF | PF | AF | ZF | SF | OF : CF | PF | ZF | SF | OF);
	x->fz = !arith ? FZ_LOGIC : o.fam == JF_ADD ? FZ_RES : FZ_SUB;
	if (!store) return true;
	return dmem ? jit_stm(C, o.size, JR_DST) : jit_st(C, o.size, a, JR_DST);
}

static bool jit_incdec(struct jit_ctx *x, const struct pd_uop *u, int k, struct jit_op o)
{
	struct sljit_compiler *C = x->C;
	const int a = u->rm, d = o.fam ? -1 : 1;
	if (o.mem) JE(!jit_mem(x, u, k, o.size, true));
	if (!o.need && o.size == 2 && !o.mem) {
		JOP2I(SLJIT_ADD, JR_G(a), JR_G(a), d);
		return true;
	}
	if (o.mem) JE(!jit_ldm(C, SLJIT_R1, o.size, true));
	else JE(!jit_ld(C, SLJIT_R1, o.size, a, true));
	JOP2I(SLJIT_ADD, SLJIT_R1, SLJIT_R1, d);
	if (o.need && o.size < 2) JOP1(o.size ? SLJIT_MOV32_S16 : SLJIT_MOV32_S8, SLJIT_R1, SLJIT_R1);
	if (o.mem) JE(!jit_stm(C, o.size, SLJIT_R1));
	else JE(!jit_st(C, o.size, a, SLJIT_R1));
	if (!o.need) return true;
	JOP1(SLJIT_MOV, SLJIT_R0, JR_CPU);
	JOP1I(SLJIT_MOV32, SLJIT_R2, (o.fam ? CC_DEC8 : CC_INC8) + o.size);
	JE(sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARGS3(32, P, 32, 32), SLJIT_IMM, SLJIT_FUNC_ADDR(jit_h_incdec)));
	JOP1(SLJIT_MOV32, JR_DST, SLJIT_R0);
	x->fz = FZ_RES;
	return true;
}

/* out of native code with result r */
static bool jit_out(struct jit_ctx *x, sljit_sw r)
{
	struct sljit_compiler *C = x->C;
	JE(sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM0(), (sljit_sw) &jit_bk, SLJIT_IMM, (sljit_sw) x->bk));
	JE(sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM, r));
	struct sljit_jump *e = sljit_emit_jump(C, SLJIT_JUMP);
	JE(!e);
	sljit_set_target(e, jit_exit_addr);
	return true;
}

/* out with result r after n uops */
static bool jit_leave(struct jit_ctx *x, int n, sljit_sw r)
{
	JE(sljit_emit_op2(x->C, SLJIT_SUB, JR_STEPS, 0, JR_STEPS, 0, SLJIT_IMM, n));
	return jit_out(x, r);
}

/* where a jump goes, as an offset in the block's code (u: its uop) */
static sword jit_toff(const struct jit_ctx *x, const struct pd_uop *u, int size)
{
	if (size == 1) return (sword) ((x->eip + u[1].ip + u->i) & 0xffff) - (sword) x->eip;
	return (sword) u[1].ip + (sword) u->i;
}

/* After n uops the code at offset t of the block's is next, or with dyn the code at eip jit_target: go on
 * in the native code of the block there, else out with result r. That block is the link of uop slot (set by
 * the handlers' pd_go); it is entered if its jok is jit_id or jit_h_enter passes it, and its jeip is the
 * eip wanted. */
static bool jit_goto(struct jit_ctx *x, int n, int slot, sword t, bool dyn, sljit_sw r, struct sljit_label *head)
{
	struct sljit_compiler *C = x->C;
	struct sljit_jump *out[12];
	int no = 0;
#define JOUT(j) JE(!(out[no++] = (j)))
	struct sljit_label *l;
#define JBK(f) SLJIT_MEM1(SLJIT_R0), (sljit_sw) offsetof(struct pd_block, f)
	JE(sljit_emit_op2(C, SLJIT_SUB, JR_STEPS, 0, JR_STEPS, 0, SLJIT_IMM, n));
	if (t == 0 && !dyn) {   /* its own start */
		struct sljit_jump *j = sljit_emit_cmp(C, SLJIT_SIG_GREATER_EQUAL, JR_STEPS, 0, SLJIT_IMM, 0);
		JE(!j);
		sljit_set_label(j, head);
		return jit_out(x, r);
	}
	JOUT(sljit_emit_cmp(C, SLJIT_SIG_LESS, JR_STEPS, 0, SLJIT_IMM, 0));
	JE(sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM0(), (sljit_sw) &x->bk->u[slot].link));
	JOUT(sljit_emit_cmp(C, SLJIT_EQUAL, SLJIT_R0, 0, SLJIT_IMM, 0));
	JE(sljit_emit_op1(C, SLJIT_MOV32, SLJIT_R1, 0, JBK(jok)));
	struct sljit_jump *ok = sljit_emit_cmp(C, SLJIT_EQUAL | SLJIT_32, SLJIT_R1, 0, SLJIT_MEM0(), (sljit_sw) &jit_id);
	JE(!ok);
	JOP1(SLJIT_MOV, SLJIT_R1, SLJIT_R0);
	JOP1(SLJIT_MOV, SLJIT_R0, JR_CPU);
	JE(sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARGS2(P, P, P), SLJIT_IMM, SLJIT_FUNC_ADDR(jit_h_enter)));
	JOUT(sljit_emit_cmp(C, SLJIT_EQUAL, SLJIT_R0, 0, SLJIT_IMM, 0));
	JE(!(l = sljit_emit_label(C)));
	sljit_set_label(ok, l);
	/* the block of the link is the one for there (jok: it is where its jeip says) */
	JE(sljit_emit_op1(C, SLJIT_MOV32, SLJIT_R1, 0, JBK(jeip)));
	if (dyn) JOUT(sljit_emit_cmp(C, SLJIT_NOT_EQUAL | SLJIT_32, SLJIT_R1, 0, SLJIT_MEM0(), (sljit_sw) &jit_target));
	else JOUT(sljit_emit_cmp(C, SLJIT_NOT_EQUAL | SLJIT_32, SLJIT_R1, 0, JIMM(x->eip + (u32) t)));
	JE(sljit_emit_ijump(C, SLJIT_JUMP, JBK(native)));
#ifdef JIT_STATS
	struct sljit_jump *why[12];
	for (int i = 0; i < no; i++) {
		JE(!(l = sljit_emit_label(C)));
		sljit_set_label(out[i], l);
		JE(sljit_emit_op1(C, SLJIT_MOV32, SLJIT_MEM0(), (sljit_sw) &jit_why, SLJIT_IMM, i));
		JE(!(why[i] = sljit_emit_jump(C, SLJIT_JUMP)));
	}
	JE(!(l = sljit_emit_label(C)));
	for (int i = 0; i < no; i++) sljit_set_label(why[i], l);
#else
	JE(!(l = sljit_emit_label(C)));
	for (int i = 0; i < no; i++) sljit_set_label(out[i], l);
#endif
#undef JOUT
#undef JBK
	return jit_out(x, r);
}

/* PUSH, POP of a register; PUSH of a number */
static bool jit_pushpop(struct jit_ctx *x, const struct pd_uop *u, int k, struct jit_op o)
{
	struct sljit_compiler *C = x->C;
	const int bytes = 1 << o.size;
	if (o.kind == JK_PUSH) {
		JE(!jit_stack(x, k, -bytes, o.size, true));
		if (o.fam) {
			JOP1I(SLJIT_MOV32, SLJIT_R1, u->i);
			JE(!jit_stm(C, o.size, SLJIT_R1));
		} else {
			JE(!jit_stm(C, o.size, JR_G(u->r)));
		}
		return jit_spadd(x, -bytes);
	}
	JE(!jit_stack(x, k, 0, o.size, false));
	JE(!jit_spadd(x, bytes));
	if (o.size == 2) return jit_ldm(C, JR_G(u->r), 2, false);
	JE(!jit_ldm(C, SLJIT_R1, o.size, false));
	return jit_st(C, o.size, u->r, SLJIT_R1);
}

/* JMP, CALL, RET (near): on to where they go (jit_goto) */
static bool jit_flow(struct jit_ctx *x, const struct pd_block *bk, int k, struct jit_op o, struct sljit_label *head)
{
	struct sljit_compiler *C = x->C;
	const struct pd_uop *u = &bk->u[k];
	const int bytes = 1 << o.size;
	if (o.kind == JK_RET) {
		JE(!jit_stack(x, k, 0, o.size, false));
		JE(!jit_ldm(C, SLJIT_R1, o.size, false));
		JE(sljit_emit_op1(C, SLJIT_MOV32, SLJIT_MEM0(), (sljit_sw) &jit_target, SLJIT_R1, 0));
		JE(!jit_spadd(x, bytes + (o.fam ? (u16) u->i : 0)));
		return jit_goto(x, k + 1, k, 0, true, k | JIT_TAKEN | JIT_IND, NULL);
	}
	if (o.kind == JK_CALL) {
		JE(!jit_stack(x, k, -bytes, o.size, true));
		JOP1I(SLJIT_MOV32, SLJIT_R1, x->eip + u[1].ip);
		JE(!jit_stm(C, o.size, SLJIT_R1));
		JE(!jit_spadd(x, -bytes));
	}
	return jit_goto(x, k + 1, k, jit_toff(x, u, o.size), false, k | JIT_TAKEN | (o.size == 1 ? JIT_REL16 : 0), head);
}

/* R0 = fn(cpu, R1, R2), an operation with tiny386's flags */
static bool jit_call2(struct jit_ctx *x, jit_h2_fn *fn)
{
	struct sljit_compiler *C = x->C;
	JOP1(SLJIT_MOV, SLJIT_R0, JR_CPU);
	JE(sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARGS3(32, P, 32, 32), SLJIT_IMM, SLJIT_FUNC_ADDR(fn)));
	x->fz = FZ_NONE;
	return true;
}

/* the address in R0 kept in jit_tmp; the memory operand there = R0 */
static bool jit_keep(struct sljit_compiler *C)
{
	JE(sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM0(), (sljit_sw) &jit_tmp, SLJIT_R0, 0));
	return true;
}

static bool jit_stkept(struct sljit_compiler *C, int size)
{
	JE(sljit_emit_op1(C, SLJIT_MOV, SLJIT_R1, 0, SLJIT_MEM0(), (sljit_sw) &jit_tmp));
	JE(sljit_emit_op1(C, size == 2 ? SLJIT_MOV32 : size == 1 ? SLJIT_MOV32_U16 : SLJIT_MOV32_U8, SLJIT_MEM1(SLJIT_R1), 0,
			  SLJIT_R0, 0));
	return true;
}

/* native code is left before uop k if j jumps */
static bool jit_bail(struct jit_ctx *x, struct sljit_jump *j, int k)
{
	JE(!j);
	x->cold[x->ncold].j = j;
	x->cold[x->ncold].back = NULL;
	x->cold[x->ncold].k = k;
	x->ncold++;
	return true;
}

static bool jit_adc(struct jit_ctx *x, const struct pd_uop *u, int k, struct jit_op o)
{
	static jit_h2_fn *const fn[2][3] = { { jit_h_adcb, jit_h_adcw, jit_h_adcd }, { jit_h_sbbb, jit_h_sbbw, jit_h_sbbd } };
	struct sljit_compiler *C = x->C;
	const bool imm = o.form == JFORM_RI || o.form == JFORM_MI;
	const bool dmem = o.form == JFORM_MR || o.form == JFORM_MI, smem = o.form == JFORM_RM;
	const int a = o.form == JFORM_RM ? u->r : u->rm, b = u->r;
	if (o.mem) JE(!jit_mem(x, u, k, o.size, dmem));
	if (dmem) {
		JE(!jit_keep(C));
		JE(!jit_ldm(C, SLJIT_R1, o.size, false));
	} else {
		JE(!jit_ld(C, SLJIT_R1, o.size, a, false));
	}
	if (imm) JOP1I(SLJIT_MOV32, SLJIT_R2, u->i);
	else if (smem) JE(!jit_ldm(C, SLJIT_R2, o.size, false));
	else JE(!jit_ld(C, SLJIT_R2, o.size, b, false));
	JE(!jit_call2(x, fn[o.fam == JF_SBB][o.size]));
	return dmem ? jit_stkept(C, o.size) : jit_st(C, o.size, a, SLJIT_R0);
}

static bool jit_shift(struct jit_ctx *x, const struct pd_uop *u, int k, struct jit_op o)
{
	static jit_h2_fn *const fn[3][3] = { { jit_h_shlb, jit_h_shlw, jit_h_shld }, { jit_h_shrb, jit_h_shrw, jit_h_shrd },
					     { jit_h_sarb, jit_h_sarw, jit_h_sard } };
	static const int sop[] = { SLJIT_SHL, SLJIT_LSHR, SLJIT_ASHR };
	struct sljit_compiler *C = x->C;
	const bool cl = o.form & 1;
	const int a = u->rm;
	if (o.mem) JE(!jit_mem(x, u, k, o.size, true));
	if (!cl && !o.aux) return true;
	if (!cl && !o.need && !o.mem) {
		if (o.size == 2) {
			JOP2I(sop[o.fam], JR_G(a), JR_G(a), o.aux);
			return true;
		}
		JE(!jit_ld(C, SLJIT_R1, o.size, a, o.fam == 2));
		JOP2I(sop[o.fam], SLJIT_R1, SLJIT_R1, o.aux);
		return jit_st(C, o.size, a, SLJIT_R1);
	}
	if (o.mem) {
		JE(!jit_keep(C));
		JE(!jit_ldm(C, SLJIT_R1, o.size, false));
	} else {
		JE(!jit_ld(C, SLJIT_R1, o.size, a, false));
	}
	if (cl) JE(!jit_ld(C, SLJIT_R2, 0, 1, false));
	else JOP1I(SLJIT_MOV32, SLJIT_R2, o.aux);
	JE(!jit_call2(x, fn[o.fam][o.size]));
	return o.mem ? jit_stkept(C, o.size) : jit_st(C, o.size, a, SLJIT_R0);
}

static bool jit_notneg(struct jit_ctx *x, const struct pd_uop *u, int k, struct jit_op o)
{
	static jit_h2_fn *const fn[3] = { jit_h_negb, jit_h_negw, jit_h_negd };
	struct sljit_compiler *C = x->C;
	const int a = u->rm;
	if (o.mem) JE(!jit_mem(x, u, k, o.size, true));
	if (o.kind == JK_NEG && o.need) {
		if (o.mem) {
			JE(!jit_keep(C));
			JE(!jit_ldm(C, SLJIT_R1, o.size, false));
		} else {
			JE(!jit_ld(C, SLJIT_R1, o.size, a, false));
		}
		JE(!jit_call2(x, fn[o.size]));
		return o.mem ? jit_stkept(C, o.size) : jit_st(C, o.size, a, SLJIT_R0);
	}
	if (o.mem) JE(!jit_ldm(C, SLJIT_R1, o.size, false));
	else JE(!jit_ld(C, SLJIT_R1, o.size, a, false));
	if (o.kind == JK_NOT) JOP2I(SLJIT_XOR, SLJIT_R1, SLJIT_R1, -1);
	else JE(sljit_emit_op2(C, SLJIT_SUB32, SLJIT_R1, 0, SLJIT_IMM, 0, SLJIT_R1, 0));
	return o.mem ? jit_stm(C, o.size, SLJIT_R1) : jit_st(C, o.size, a, SLJIT_R1);
}

static bool jit_xchg(struct jit_ctx *x, const struct pd_uop *u, struct jit_op o)
{
	struct sljit_compiler *C = x->C;
	JE(!jit_ld(C, SLJIT_R0, o.size, u->rm, false));
	JE(!jit_ld(C, SLJIT_R1, o.size, u->r, false));
	JE(!jit_st(C, o.size, u->rm, SLJIT_R1));
	return jit_st(C, o.size, u->r, SLJIT_R0);
}

static bool jit_setcc(struct jit_ctx *x, const struct pd_uop *u)
{
	struct sljit_compiler *C = x->C;
	JOP1(SLJIT_MOV, SLJIT_R0, JR_CPU);
	JOP1I(SLJIT_MOV32, SLJIT_R1, u->i);
	JE(sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARGS2(32, P, 32), SLJIT_IMM, SLJIT_FUNC_ADDR(jit_h_cond)));
	x->fz = FZ_NONE;
	return jit_st(C, 0, u->rm, SLJIT_R0);
}

/* IMUL r, r/m and IMUL r, r/m, number */
static bool jit_imul(struct jit_ctx *x, const struct pd_uop *u, int k, struct jit_op o)
{
	static jit_h2_fn *const fn[2][2] = { { jit_h_imul2w, jit_h_imul2d }, { jit_h_imul3w, jit_h_imul3d } };
	struct sljit_compiler *C = x->C;
	const int a = u->r;
	if (o.mem) JE(!jit_mem(x, u, k, o.size, false));
	/* R1, R2: the factors */
	if (o.mem) JE(!jit_ldm(C, o.fam ? SLJIT_R1 : SLJIT_R2, o.size, false));
	else JE(!jit_ld(C, o.fam ? SLJIT_R1 : SLJIT_R2, o.size, u->rm, false));
	if (o.fam) JOP1I(SLJIT_MOV32, SLJIT_R2, u->i);
	else JE(!jit_ld(C, SLJIT_R1, o.size, a, false));
	if (o.need) JE(!jit_call2(x, fn[o.fam][o.size - 1]));
	else JOP2(SLJIT_MUL, SLJIT_R0, SLJIT_R1, SLJIT_R2);
	return jit_st(C, o.size, a, SLJIT_R0);
}

static bool jit_cbw(struct jit_ctx *x, struct jit_op o)
{
	struct sljit_compiler *C = x->C;
	switch (o.fam) {
	case 0:
		JE(!jit_ld(C, SLJIT_R1, 0, 0, true));
		return jit_st(C, 1, 0, SLJIT_R1);
	case 1:
		JOP1(SLJIT_MOV32_S16, JR_G(0), JR_G(0));
		return true;
	case 2:
		JE(!jit_ld(C, SLJIT_R1, 1, 0, true));
		JOP2I(SLJIT_ASHR, SLJIT_R1, SLJIT_R1, 31);
		return jit_st(C, 1, 2, SLJIT_R1);
	default:
		JOP2I(SLJIT_ASHR, JR_G(2), JR_G(0), 31);
		return true;
	}
}

static bool jit_leaveop(struct jit_ctx *x, int k, struct jit_op o)
{
	struct sljit_compiler *C = x->C;
	JOP1(SLJIT_MOV32, SLJIT_R0, JR_G(5));
	if (!x->sp32) JOP2I(SLJIT_AND, SLJIT_R0, SLJIT_R0, 0xffff);
	x->segs |= x->sp32 ? JIT_SP32 : JIT_SP16;
	JE(!jit_lin(x, SEG_SS, k, o.size, false));
	if (x->sp32) {
		JOP2I(SLJIT_ADD, JR_G(4), JR_G(5), 1 << o.size);
	} else {
		JOP2I(SLJIT_ADD, SLJIT_R1, JR_G(5), 1 << o.size);
		JE(!jit_st(C, 1, 4, SLJIT_R1));
	}
	if (o.size == 2) return jit_ldm(C, JR_G(5), 2, false);
	JE(!jit_ldm(C, SLJIT_R1, 1, false));
	return jit_st(C, 1, 5, SLJIT_R1);
}

/* PUSH, POP, MOV of segment registers; POP and MOV to one only outside protected mode */
static bool jit_segop(struct jit_ctx *x, const struct pd_uop *u, int k, struct jit_op o)
{
	struct sljit_compiler *C = x->C;
	const sljit_sw sel = (sljit_sw) ((const u8 *) &x->cpu->seg[u->r].sel - (const u8 *) x->cpu);
	if (o.kind == JK_PUSHS) {
		JE(!jit_stack(x, k, -(1 << o.size), 1, true));
		JE(sljit_emit_op1(C, SLJIT_MOV32, SLJIT_R1, 0, SLJIT_MEM1(JR_CPU), sel));
		JE(!jit_stm(C, 1, SLJIT_R1));
		return jit_spadd(x, -(1 << o.size));
	}
	if (o.kind == JK_MOVRS) {
		if (o.mem) JE(!jit_mem(x, u, k, 1, true));
		JE(sljit_emit_op1(C, SLJIT_MOV32, SLJIT_R1, 0, SLJIT_MEM1(JR_CPU), sel));
		if (o.mem) return jit_stm(C, 1, SLJIT_R1);
		if (u->i) return jit_st(C, 1, u->rm, SLJIT_R1);
		JOP1(SLJIT_MOV32, JR_G(u->rm), SLJIT_R1);
		return true;
	}
	if (o.kind == JK_POPS) {
		JE(!jit_stack(x, k, 0, 1, false));
		JE(!jit_ldm(C, SLJIT_R2, 1, false));
	} else if (o.mem) {
		JE(!jit_mem(x, u, k, 1, false));
		JE(!jit_ldm(C, SLJIT_R2, 1, false));
	} else {
		JE(!jit_ld(C, SLJIT_R2, 1, u->rm, false));
	}
	JOP1(SLJIT_MOV, SLJIT_R0, JR_CPU);
	JOP1I(SLJIT_MOV32, SLJIT_R1, u->r);
	JE(sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARGS3(32, P, 32, 32), SLJIT_IMM, SLJIT_FUNC_ADDR(jit_h_loadseg)));
	JE(!jit_reload(C, x->fz));
	JE(!jit_bail(x, sljit_emit_cmp(C, SLJIT_EQUAL | SLJIT_32, SLJIT_R0, 0, SLJIT_IMM, 0), k));
	return o.kind == JK_POPS ? jit_spadd(x, 1 << o.size) : true;
}

static bool jit_pushm(struct jit_ctx *x, const struct pd_uop *u, int k, struct jit_op o)
{
	struct sljit_compiler *C = x->C;
	JE(!jit_mem(x, u, k, o.size, false));
	JE(!jit_ldm(C, SLJIT_R1, o.size, false));
	JE(sljit_emit_op1(C, SLJIT_MOV32, SLJIT_MEM0(), (sljit_sw) &jit_target, SLJIT_R1, 0));
	JE(!jit_stack(x, k, -(1 << o.size), o.size, true));
	JE(sljit_emit_op1(C, SLJIT_MOV32, SLJIT_R1, 0, SLJIT_MEM0(), (sljit_sw) &jit_target));
	JE(!jit_stm(C, o.size, SLJIT_R1));
	return jit_spadd(x, -(1 << o.size));
}

/* JMP, CALL (near) to where a register or memory says */
static bool jit_flowi(struct jit_ctx *x, const struct pd_uop *u, int k, struct jit_op o)
{
	struct sljit_compiler *C = x->C;
	if (o.mem) {
		JE(!jit_mem(x, u, k, o.size, false));
		JE(!jit_ldm(C, SLJIT_R1, o.size, false));
	} else {
		JE(!jit_ld(C, SLJIT_R1, o.size, u->rm, false));
	}
	JE(sljit_emit_op1(C, SLJIT_MOV32, SLJIT_MEM0(), (sljit_sw) &jit_target, SLJIT_R1, 0));
	if (o.kind == JK_CALLI) {
		JE(!jit_stack(x, k, -(1 << o.size), o.size, true));
		JOP1I(SLJIT_MOV32, SLJIT_R1, x->eip + u[1].ip);
		JE(!jit_stm(C, o.size, SLJIT_R1));
		JE(!jit_spadd(x, -(1 << o.size)));
	}
	return jit_goto(x, k + 1, k, 0, true, k | JIT_TAKEN | JIT_IND, NULL);
}

/* LOOP: the jump of uop k if the count isn't 0 after it */
static bool jit_loop(struct jit_ctx *x, const struct pd_uop *u, int k, struct jit_op o)
{
	struct sljit_compiler *C = x->C;
	struct sljit_jump *j;
	if (o.size == 2) {
		JOP2I(SLJIT_SUB, JR_G(1), JR_G(1), 1);
		j = sljit_emit_cmp(C, SLJIT_NOT_EQUAL | SLJIT_32, JR_G(1), 0, SLJIT_IMM, 0);
	} else {
		JE(!jit_ld(C, SLJIT_R1, 1, 1, false));
		JOP2I(SLJIT_SUB, SLJIT_R1, SLJIT_R1, 1);
		JE(!jit_st(C, 1, 1, SLJIT_R1));
		JOP2I(SLJIT_AND, SLJIT_R1, SLJIT_R1, 0xffff);
		j = sljit_emit_cmp(C, SLJIT_NOT_EQUAL | SLJIT_32, SLJIT_R1, 0, SLJIT_IMM, 0);
	}
	JE(!j);
	x->pend[x->npend].j = j;
	x->pend[x->npend].k = k;
	x->pend[x->npend].rel16 = o.size == 1;
	x->pend[x->npend].t = jit_toff(x, u, o.size);
	x->npend++;
	return true;
}

/* the jump of uop k if its condition holds; the code it jumps to is made later (pend) */
static bool jit_jcc(struct jit_ctx *x, const struct pd_block *bk, int k, struct jit_op o)
{
	struct sljit_compiler *C = x->C;
	const struct pd_uop *u = &bk->u[k];
	const int cc = o.fam >> 1, neg = o.fam & 1;
	int type = -1, s1 = JR_DST, s2 = 0;   /* a comparison of s1 with s2 (0: with zero) that is the condition */
	if (x->fz != FZ_NONE) {
		if (cc == 2) type = SLJIT_EQUAL;
		else if (cc == 4) type = SLJIT_SIG_LESS;
	}
	if (x->fz == FZ_SUB) {   /* as fast_cond: the operands are sign-extended, so their order holds */
		s1 = JR_SRC1;
		s2 = JR_SRC2;
		switch (cc) {
		case 1: type = SLJIT_LESS; break;
		case 3: type = SLJIT_LESS_EQUAL; break;
		case 6: type = SLJIT_SIG_LESS; break;
		case 7: type = SLJIT_SIG_LESS_EQUAL; break;
		default: s1 = JR_DST; s2 = 0;
		}
	} else if (x->fz == FZ_LOGIC) {   /* CF = OF = 0 */
		switch (cc) {
		case 3: type = SLJIT_EQUAL; break;
		case 6: type = SLJIT_SIG_LESS; break;
		case 7: type = SLJIT_SIG_LESS_EQUAL; break;
		}
	}
	struct sljit_jump *j;
	if (type >= 0) {
		if (s2) j = sljit_emit_cmp(C, (type ^ neg) | SLJIT_32, s1, 0, s2, 0);
		else j = sljit_emit_cmp(C, (type ^ neg) | SLJIT_32, s1, 0, SLJIT_IMM, 0);
	} else {
		JOP1(SLJIT_MOV, SLJIT_R0, JR_CPU);
		JOP1I(SLJIT_MOV32, SLJIT_R1, o.fam);
		JE(sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARGS2(32, P, 32), SLJIT_IMM, SLJIT_FUNC_ADDR(jit_h_cond)));
		j = sljit_emit_cmp(C, SLJIT_NOT_EQUAL | SLJIT_32, SLJIT_R0, 0, SLJIT_IMM, 0);
		x->fz = FZ_NONE;   /* the call used the registers */
	}
	JE(!j);
	x->pend[x->npend].j = j;
	x->pend[x->npend].k = k;
	x->pend[x->npend].rel16 = o.size == 1;
	x->pend[x->npend].t = jit_toff(x, u, o.size);
	x->npend++;
	return true;
}

static bool jit_emit(struct jit_ctx *x, const struct jit_op *op, int n)
{
	const struct pd_block *bk = x->bk;
	struct sljit_compiler *C = x->C;
	JE(sljit_set_context(C, 0, JIT_ARGS, JIT_SCRATCHES, JIT_SAVEDS, 0));
	struct sljit_label *head = sljit_emit_label(C);
	JE(!head);
	for (int k = 0; k < n; k++) {
		const struct pd_uop *u = &bk->u[k];
		const struct jit_op o = op[k];
		switch (o.kind) {
		case JK_NOP: break;
		case JK_MOV: JE(!jit_mov(x, u, k, o)); break;
		case JK_ALU: JE(!jit_alu(x, u, k, o)); break;
		case JK_INCDEC: JE(!jit_incdec(x, u, k, o)); break;
		case JK_LEA: JE(!jit_lea(x, u, o)); break;
		case JK_MOVX:
			if (o.mem) {
				JE(!jit_mem(x, u, k, o.form, false));
				JE(!jit_ldm(C, SLJIT_R1, o.form, o.fam));
			} else {
				JE(!jit_ld(C, SLJIT_R1, o.form, u->rm, o.fam));
			}
			JE(!jit_st(C, o.size, u->r, SLJIT_R1));
			break;
		case JK_JCC: JE(!jit_jcc(x, bk, k, o)); break;
		case JK_PUSH: case JK_POP: JE(!jit_pushpop(x, u, k, o)); break;
		case JK_JMP: case JK_CALL: case JK_RET: JE(!jit_flow(x, bk, k, o, head)); break;
		case JK_ADC: JE(!jit_adc(x, u, k, o)); break;
		case JK_SHIFT: JE(!jit_shift(x, u, k, o)); break;
		case JK_NOT: case JK_NEG: JE(!jit_notneg(x, u, k, o)); break;
		case JK_XCHG: JE(!jit_xchg(x, u, o)); break;
		case JK_SETCC: JE(!jit_setcc(x, u)); break;
		case JK_IMUL: JE(!jit_imul(x, u, k, o)); break;
		case JK_CBW: JE(!jit_cbw(x, o)); break;
		case JK_LEAVE: JE(!jit_leaveop(x, k, o)); break;
		case JK_LOOP: JE(!jit_loop(x, u, k, o)); break;
		case JK_PUSHS: case JK_POPS: case JK_MOVSR: case JK_MOVRS: JE(!jit_segop(x, u, k, o)); break;
		case JK_PUSHM: JE(!jit_pushm(x, u, k, o)); break;
		case JK_JMPI: case JK_CALLI: JE(!jit_flowi(x, u, k, o)); break;
		default: return false;
		}
	}
	/* at the end: the block's whole, and the next instruction follows */
	if (n == bk->n - 1 && op[n - 1].kind != JK_JMP && op[n - 1].kind != JK_CALL && op[n - 1].kind != JK_RET &&
	    op[n - 1].kind != JK_JMPI && op[n - 1].kind != JK_CALLI)
		JE(!jit_goto(x, n, n, bk->u[n].ip, false, n, head));
	else
		JE(!jit_leave(x, n, n));
	for (int i = 0; i < x->npend; i++) {
		struct sljit_label *l = sljit_emit_label(C);
		JE(!l);
		sljit_set_label(x->pend[i].j, l);
		JE(!jit_goto(x, x->pend[i].k + 1, x->pend[i].k, x->pend[i].t, false,
			     x->pend[i].k | JIT_TAKEN | (x->pend[i].rel16 ? JIT_REL16 : 0), head));
	}
	for (int i = 0; i < x->ncold; i++) {
		struct sljit_label *l = sljit_emit_label(C);
		JE(!l);
		sljit_set_label(x->cold[i].j, l);
		if (x->cold[i].back) {   /* R0: the linear address */
			JOP1(SLJIT_MOV, SLJIT_R1, SLJIT_R0);
			JOP1(SLJIT_MOV, SLJIT_R0, JR_CPU);
			JOP1I(SLJIT_MOV32, SLJIT_R2, x->cold[i].size | x->cold[i].wr << 8);
			JE(sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARGS3(P, P, 32, 32), SLJIT_IMM, SLJIT_FUNC_ADDR(jit_h_miss)));
			JE(!jit_reload(C, x->cold[i].fz));
			struct sljit_jump *j = sljit_emit_cmp(C, SLJIT_NOT_EQUAL, SLJIT_R0, 0, SLJIT_IMM, 0);
			JE(!j);
			sljit_set_label(j, x->cold[i].back);
		}
		JE(!jit_leave(x, x->cold[i].k, x->cold[i].k));
	}
	return true;
}

#ifdef JIT_VERIFY
static void jv_summary(void);
#endif
/* jit_tramp and the way out of native code */
static bool jit_init(void)
{
#if defined(JIT_VERIFY) && defined(ESP_PLATFORM)
	if (!jv_log && !(jv_log = jit_work_alloc(JV_LOG_N * sizeof(*jv_log)))) return false;
#endif
	struct sljit_compiler *C = sljit_create_compiler(NULL);
	if (!C) return false;
	bool ok = false;
	do {
		if (sljit_emit_enter(C, 0, JIT_ARGS, JIT_SCRATCHES, JIT_SAVEDS, 0)) break;
		int e = 0;
		for (int i = 0; i < 8; i++)
			e |= sljit_emit_op1(C, SLJIT_MOV_U32, JR_G(i), 0, SLJIT_MEM1(JR_CPU),
					    (sljit_sw) (offsetof(CPUI386, gprx) + i * sizeof(((CPUI386 *) 0)->gprx[0])));
		e |= sljit_emit_op1(C, SLJIT_MOV_S32, JR_STEPS, 0, SLJIT_MEM0(), (sljit_sw) &jit_steps);
		e |= sljit_emit_ijump(C, SLJIT_JUMP, SLJIT_R0, 0);
		struct sljit_label *out = sljit_emit_label(C);
		for (int i = 0; i < 8; i++)
			e |= sljit_emit_op1(C, SLJIT_MOV32, SLJIT_MEM1(JR_CPU),
					    (sljit_sw) (offsetof(CPUI386, gprx) + i * sizeof(((CPUI386 *) 0)->gprx[0])), JR_G(i), 0);
		e |= sljit_emit_op1(C, SLJIT_MOV32, SLJIT_MEM0(), (sljit_sw) &jit_steps, JR_STEPS, 0);
		e |= sljit_emit_return(C, SLJIT_MOV, SLJIT_R0, 0);
		if (e || !out) break;
		void *code = sljit_generate_code(C, 0, NULL);
		if (!code) break;
		jit_tramp = (sljit_sw (*)(void *, CPUI386 *)) code;
		jit_exit_addr = sljit_get_label_addr(out);
#ifdef JIT_STATS
		atexit(jit_stats);
#endif
#ifdef JIT_VERIFY
		atexit(jv_summary);
#endif
		ok = true;
	} while (0);
	sljit_free_compiler(C);
	return ok;
}

static void jit_drop(struct pd_block *bk)
{
	if (bk->native) {
		sljit_free_code(bk->native, NULL);
		bk->native = NULL;
		jit_code_bytes -= (unsigned long) bk->jsize << 7;
		jit_n_dropped++;
	}
	bk->jruns = 0;
	bk->jok = 0;
}

/* all blocks go (pd_flush) */
static void jit_drop_all(void)
{
	for (u8 *p = pd_arena; p && p < pd_free; p += sizeof(struct pd_block) + ((struct pd_block *) p)->cap)
		jit_drop((struct pd_block *) p);
	jit_code_bytes = 0;
	jit_full = false;
}

/* jit_id is to change and has had every value: start again, with no block's jok any of them (0 is "not
 * checked") */
static noinline void jit_id_wrap(void)
{
	for (u8 *p = pd_arena; p && p < pd_free; p += sizeof(struct pd_block) + ((struct pd_block *) p)->cap)
		((struct pd_block *) p)->jok = 0;
	jit_id = 1;
}

/* jit_compile's (not a static object: internal RAM is short on ESP32; pd_init allocates it) */
static struct jit_ctx *jit_x;

/* native code for the block's first uops, for the block at eip; false if there is nothing for it */
static noinline bool jit_compile(CPUI386 *cpu, struct pd_block *bk, uword eip)
{
	struct jit_op op[PD_MAX];
	int n = 0;
	if (jit_failed) return false;
	if (!jit_tramp && !jit_init()) {
		jit_failed = true;
		fprintf(stderr, "jit: no native code (jit_init failed): the handlers run everything\n");
		return false;
	}
	if (jit_full) return false;
	while (n < bk->n - 1 && (op[n] = jit_classify_u(&bk->u[n])).kind != JK_NONE) n++;
	/* nothing known at its start (a lone uop is compiled, for other blocks to go on into: JIT_ENTER_MIN) */
	if (n < 1 || (bk->code16 && eip + bk->nbytes > 0x10000)) {   /* (across 64K: eip wraps) */
		jit_n_refused++;
		return false;
	}
	jit_plan(op, n);
#define x (*jit_x)
	memset(&x, 0, sizeof(x));
	x.cpu = cpu;
	x.bk = bk;
	x.eip = eip;
	x.sp32 = cpu->sp_mask == 0xffffffff;
	x.C = sljit_create_compiler(NULL);
	if (!x.C) {
		jit_n_failed++;
		return false;
	}
	if (jit_emit(&x, op, n)) bk->native = sljit_generate_code(x.C, 0, NULL);
	if (bk->native) {
		bk->jsize = (sljit_get_generated_code_size(x.C) + 127) >> 7;
		jit_code_bytes += (unsigned long) bk->jsize << 7;
		if (jit_code_bytes > JIT_CODE_MAX) {
			jit_full = true;
			jit_n_full++;
		}
	}
	bk->jsegs = x.segs;
	bk->jeip = eip;
	bk->jn = n;
	bk->jok = 0;
	sljit_free_compiler(x.C);
	if (bk->native) jit_n_compiled++;
	else jit_n_failed++;
	return bk->native != NULL;
#undef x
}

#if defined(JIT_MON) && defined(ESP_PLATFORM)
static noinline bool jit_compile_timed(CPUI386 *cpu, struct pd_block *bk, uword eip)
{
	const int64_t t = esp_timer_get_time();
	const bool ok = jit_compile(cpu, bk, eip);
	jit_m_us += (unsigned long) (esp_timer_get_time() - t);
	return ok;
}
#define JIT_COMPILE jit_compile_timed
#else
#define JIT_COMPILE jit_compile
#endif

/* ---- JIT_VERIFY */
#ifdef JIT_VERIFY
static unsigned long jv_count, jv_bad;

static void jv_summary(void)
{
	fprintf(stderr, "jit verify: %lu runs checked, %lu differ; %lu blocks compiled, %lu refused, %lu failed\n", jv_count,
		jv_bad, jit_n_compiled, jit_n_refused, jit_n_failed);
	if (jv_bad) _Exit(1);
}

static void jv_dump(const char *what, const CPUI386 *c, uword eip, uword fl)
{
	fprintf(stderr, "  %s: eip %08x eax %08x ecx %08x edx %08x ebx %08x esp %08x ebp %08x esi %08x edi %08x fl %08x\n",
		what, eip, c->gprx[0].r32, c->gprx[1].r32, c->gprx[2].r32, c->gprx[3].r32, c->gprx[4].r32,
		c->gprx[5].r32, c->gprx[6].r32, c->gprx[7].r32, fl);
}

/* Native code ran n instructions from *snap, from block bk0 at start_eip, and stopped in block bk at end_eip
 * with result r: redo them with tiny386 and compare. tiny386's result is kept. */
static void jit_verify(CPUI386 *cpu, const CPUI386 *snap, const struct pd_block *bk0, const struct pd_block *bk, int n,
		       uword start_eip, uword end_eip, unsigned r)
{
	const int nlog = jv_nlog;
	jv_nlog = 0;
	if (nlog > JV_LOG_N) {   /* can't be undone */
		fprintf(stderr, "jit verify: store log full (%d stores in one run of native code)\n", nlog);
		abort();
	}
	for (int i = 0; i < nlog; i++) memcpy(jv_log[i].new, jv_log[i].p, jv_log[i].size);
	for (int i = nlog - 1; i >= 0; i--) memcpy(jv_log[i].p, jv_log[i].old, jv_log[i].size);
	/* left before a uop: the flags its handlers will set again may differ (jit_plan) */
	uword fmask = ~(uword) 0;
	if (!(r & JIT_TAKEN)) {
		struct jit_op op[PD_MAX];
		int m = 0;
		while (m < bk->n - 1 && (op[m] = jit_classify_u(&bk->u[m])).kind != JK_NONE) m++;
		jit_plan(op, m);
		if ((int) r < m) {
			if (!(op[r].live & 1)) fmask &= ~(uword) CF;
			if (!(op[r].live & 2)) fmask &= ~(uword) (PF | AF | ZF | SF | OF);
		}
	}
	CPUI386 f = *cpu;
	*cpu = *snap;
	cpu->next_ip = start_eip;
	bool ok = true;
	jv_nofuse = true;   /* (tiny386 runs a taken JZ/JNZ together with the CMP or TEST before it) */
	for (int done = 0; done < n && ok; done++) {
		cpu->ifetch.paddr = 0;
		ok = cpu_exec1(cpu, 1);
	}
	jv_nofuse = false;
	cpu->ifetch.paddr = 0;
	cpu->cycle = snap->cycle;
	CPUI386 a = f, b = *cpu;
	refresh_flags(&a);
	refresh_flags(&b);
	const char *diff = NULL;
	if (!ok) diff = "tiny386 raised an exception";
	for (int i = 0; i < 8 && !diff; i++)
		if (f.gprx[i].r32 != cpu->gprx[i].r32) diff = "register";
	for (int i = 0; i < 6 && !diff; i++)
		if (f.seg[i].sel != cpu->seg[i].sel || f.seg[i].base != cpu->seg[i].base || f.seg[i].limit != cpu->seg[i].limit ||
		    f.seg[i].flags != cpu->seg[i].flags) diff = "segment";
	if (!diff && end_eip != cpu->next_ip) diff = "eip";
	if (!diff && ((a.flags ^ b.flags) & fmask)) diff = "flags";
	for (int i = 0; i < nlog && !diff; i++)
		if (memcmp(jv_log[i].p, jv_log[i].new, jv_log[i].size)) diff = "memory";
	if (diff && jv_bad++ < 20) {
		fprintf(stderr, "jit verify: %s differs after %d instructions from the block at %04x:%08x (%s):", diff, n,
			snap->seg[SEG_CS].sel, start_eip, bk0->code16 ? "16-bit" : "32-bit");
		for (int i = 0; i < bk0->nbytes && i < 32; i++) fprintf(stderr, " %02x", bk0->host[i]);
		fprintf(stderr, "\n");
		jv_dump("before ", snap, start_eip, snap->flags);
		jv_dump("native ", &f, end_eip, a.flags);
		jv_dump("tiny386", cpu, cpu->next_ip, b.flags);
	}
	if (!ok) abort();   /* (the exception isn't delivered: nothing to go on with) */
	if ((++jv_count & 0xfffff) == 0)
		fprintf(stderr, "jit verify: %lu runs checked, %lu differ; %lu blocks compiled, %lu refused, %lu failed\n", jv_count,
			jv_bad, jit_n_compiled, jit_n_refused, jit_n_failed);
}
#endif
