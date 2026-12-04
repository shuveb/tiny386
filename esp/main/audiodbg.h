/* Audio measurements: see audiodbg.c */
#ifndef AUDIODBG_H
#define AUDIODBG_H
#include <stdint.h>
#include <stddef.h>

void audiodbg_attach(void *tx_chan);
void audiodbg_begin(void);
void audiodbg_opl(int a, int v);
void audiodbg_chunk(const int16_t *buf, int samples, int64_t t0, int64_t t1, int64_t t2);
int audiodbg_rec(int seconds);
void audiodbg_print(void);
const void *audiodbg_part(int part, size_t *len);
#endif
