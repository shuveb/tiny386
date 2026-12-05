/* i386.c with a fast path in front of its interpreter (fast.h): build this instead of i386.c, with -DUSE_FAST
 * (make USE_FAST=y) */
#ifdef USE_FAST
#ifdef FAST_JIT   /* before i386.c: its short macro names */
#include "../sljit/sljitLir.h"
#endif
#ifdef FAST_PD
/* tiny386's stores, for the pre-decoded blocks (fast_pd.h: pd_slow_stored) */
#include "../i386.h"
static bool pd_slow_wrote;
/* set by whatever writes the PC's RAM other than the CPU: DMA (i8257.c), a reset (the BIOS is loaded again).
 * fast_exec then has the blocks checked against their code. */
unsigned char cpui386_ram_dirty = 1;
static void pd_slow_stored(uword addr, int n);
#define I386_STORED(addr, n) pd_slow_stored(addr, n)
#define I386_STORED_ANY() ((void) (pd_slow_wrote = true))
#endif
#define cpui386_step tiny386_step
#define cpui386_reset tiny386_reset
#include "../i386.c"
#undef cpui386_step
#undef cpui386_reset
#include "fast.h"
#endif
