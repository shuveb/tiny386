/* Where the emulator's time goes: see perfdbg.c */
#ifndef PERFDBG_H
#define PERFDBG_H

void perfdbg_init(void);
void perfdbg_start(void);
void perfdbg_stop(void);
void perfdbg_mode(int mode);	/* vga.c: 0 blank, 1 text, 2 graphics */
void perfdbg_hdmi(int on);
void perfdbg_cal(void);
#endif
