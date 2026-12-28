/* Rollback (rb.c). */
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef struct { uint8_t *p; size_t n, cap, at; } RbBuf;
extern int g_rb;              /* rollback is on (GT_RB=1) */
extern int g_rb_wrong;        /* test: give the game wrong buttons */
extern int g_rb_taken_back;   /* test: these frames will be taken back */
extern int g_rb_skip;         /* playing frames again: do not draw them */
extern int g_rb_fast;         /* playing frames again: no pacing */
extern uint64_t g_rb_t[6];    /* GT_RBTEST: clock ticks spent playing again: 0 push buffer, 1 sound, 2 guest threads, 3 device polling, 4 kernel calls, 5 files */
#ifdef _WIN32
#define RB_TIC uint64_t rb_tic_ = g_rb_fast ? __builtin_ia32_rdtsc() : 0
#define RB_TOC(i) do { if (rb_tic_) g_rb_t[i] += __builtin_ia32_rdtsc() - rb_tic_; } while (0)
#else
#define RB_TIC (void)0
#define RB_TOC(i) (void)0
#endif
/* A variable of one of the grouped modules that belongs to this PC (output, devices, wall clock) and must not go back with a state. */
#ifdef _WIN32
#define RB_KEEP __attribute__((section(".hostv")))
#else
#define RB_KEEP
#endif
void rb_var(void *p, size_t n);      /* a variable of another module that belongs to the state */
int rb_can(void);                    /* this build can go back */
void rb_need_confirmed(void);        /* before something that cannot be taken back (files): wait until this frame is confirmed */
void rb_init(void);
void rb_frame_over(void);
void rb_round(void);
void hle_rumble_sync(void);          /* hle.c: after frames were played again */
void rb_stack(uint32_t va, uint32_t size);   /* sched.c: a guest thread's stack */
void rb_hw_touch(uint32_t off);
void rb_put(RbBuf *b, const void *p, size_t n);
void rb_get(RbBuf *b, void *p, size_t n);
void rb_files_save(RbBuf *b);       /* fs.c: places in open files */
void rb_files_load(RbBuf *b);
extern uint32_t rb_saves;            /* states kept so far, counts up only */
void rb_close_later(void *file);     /* fs.c: close this file when no kept state can want it */
void rb_close_file(void *file);      /* fs.c */
