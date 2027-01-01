/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * The vector instructions of the ESP32-P4 that video.c uses (PIE, chapter 4 of the technical reference manual), one macro
 * each, with the numbers of the registers q0 to q7.  On the host they are the same operations in C, so that what the tests
 * see is what the chip does; P4VEC on the board checks it (raw_video.h).
 * Each use is one instruction: the registers keep their values from one to the next, as GCC itself never uses them, and
 * FreeRTOS saves those of each task.  Not in interrupts.  "cr": they only take x8 to x15 (and x24 to x31).  Addresses of V_LOAD and V_STORE: multiples of 16; they move on. */
#pragma once
#include <stdint.h>

#ifdef __riscv
#define PIE_(...) __asm__ volatile(__VA_ARGS__)
#define V_LOAD(d, p) PIE_("esp.vld.128.ip q" #d ", %0, 16" : "+cr"(p) : : "memory")
#define V_LOAD_BY(d, p, by) PIE_("esp.vld.128.ip q" #d ", %0, %1" : "+cr"(p) : "i"(by) : "memory")
#define V_STORE(s, p) PIE_("esp.vst.128.ip q" #s ", %0, 16" : "+cr"(p) : : "memory")
/* The 16 bytes that hold address p, and its place in them for V_ALIGN */
#define V_LOAD_AT(d, p) PIE_("esp.ld.128.usar.ip q" #d ", %0, 16" : "+cr"(p) : : "memory")
#define V_ALIGN(d, lo, hi) PIE_("esp.src.q q" #d ", q" #lo ", q" #hi)
#define V_ALIGN_BY(bytes) PIE_("esp.movx.w.sar.bytes %0" : : "cr"(bytes))
/* {hi, lo} moves down that many bytes; zeros come in */
#define V_SLIDE(hi, lo, bytes) PIE_("esp.srci.2q q" #hi ", q" #lo ", %0" : : "i"((bytes) - 1))
#define V_FILL16(d, p) PIE_("esp.vldbc.16.ip q" #d ", %0, 2" : "+cr"(p) : : "memory")
#define V_FILL8(d, p) PIE_("esp.vldbc.8.ip q" #d ", %0, 1" : "+cr"(p) : : "memory")
#define V_MOVE(d, s) PIE_("esp.orq q" #d ", q" #s ", q" #s)
#define V_XOR(d, a, b) PIE_("esp.xorq q" #d ", q" #a ", q" #b)
#define V_EXT8(d0, d1, s) PIE_("esp.vext.s8 q" #d0 ", q" #d1 ", q" #s)       /* the low eight to d0, the high ones to d1 */
#define V_ADD16(d, a, b) PIE_("esp.vadd.s16 q" #d ", q" #a ", q" #b)          /* they saturate; nothing here counts on it */
#define V_SUB16(d, a, b) PIE_("esp.vsub.s16 q" #d ", q" #a ", q" #b)
#define V_MIN16(d, a, b) PIE_("esp.vmin.s16 q" #d ", q" #a ", q" #b)
#define V_MAX16(d, a, b) PIE_("esp.vmax.s16 q" #d ", q" #a ", q" #b)
#define V_SHIFT(n) PIE_("esp.movx.w.sar %0" : : "cr"(n))
#define V_MUL16(d, a, b) PIE_("esp.vmul.s16 q" #d ", q" #a ", q" #b)          /* the product >> V_SHIFT, its low half */
#define V_MUL8(d0, d1, a, b) PIE_("esp.vmul.s16.s8xs8 q" #d0 ", q" #d1 ", q" #a ", q" #b)        /* as well, all of it */
#define V_ACC_ZERO() PIE_("esp.zero.qacc")
#define V_ACC16(a, b) PIE_("esp.vmulas.s16.qacc q" #a ", q" #b)
#define V_ACC_GET16(d, n) PIE_("esp.srcmb.s16.qacc q" #d ", %0, 1" : : "cr"(n))                     /* >> n, saturated */
#define V_ZIP8(a, b) PIE_("esp.vzip.8 q" #a ", q" #b)
#define V_UNZIP8(a, b) PIE_("esp.vunzip.8 q" #a ", q" #b)                     /* even ones to a, odd ones to b */
#define V_UNZIP16(a, b) PIE_("esp.vunzip.16 q" #a ", q" #b)
#else
#include <string.h>
typedef union { int8_t s8[16]; uint8_t u8[16]; int16_t s16[8]; uint64_t u64[2]; } pie_q_t;
static _Thread_local struct { pie_q_t q[8]; int64_t acc[8]; unsigned sar, sar_byte; } pie_;
#define PIE_EACH(n) for (int k_ = 0; k_ < (n); k_++)
static inline int16_t pie_sat16(int64_t x) { return (int16_t)(x < -32768 ? -32768 : x > 32767 ? 32767 : x); }
static inline const uint8_t *pie_load(int d, const void *p) { memcpy(&pie_.q[d], (const void *)((uintptr_t)p & ~(uintptr_t)15), 16); return (const uint8_t *)p + 16; }
static inline uint8_t *pie_store(int s, void *p) { memcpy((void *)((uintptr_t)p & ~(uintptr_t)15), &pie_.q[s], 16); return (uint8_t *)p + 16; }
static inline void pie_pair(int lo, int hi, unsigned by, pie_q_t *low, pie_q_t *high) {
    uint8_t t[48] = {0};
    memcpy(t, &pie_.q[lo], 16); memcpy(t + 16, &pie_.q[hi], 16);
    if (low) memcpy(low, t + by, 16);
    if (high) memcpy(high, t + by + 16, 16);
}
static inline void pie_zip8(int a, int b) { const pie_q_t x = pie_.q[a], y = pie_.q[b]; PIE_EACH(16) pie_.q[k_ < 8 ? a : b].u8[2 * k_ & 15] = x.u8[k_], pie_.q[k_ < 8 ? a : b].u8[(2 * k_ & 15) + 1] = y.u8[k_]; }
static inline void pie_unzip8(int a, int b) { const pie_q_t x = pie_.q[a], y = pie_.q[b]; PIE_EACH(8) { pie_.q[a].u8[k_] = x.u8[2 * k_]; pie_.q[a].u8[k_ + 8] = y.u8[2 * k_]; pie_.q[b].u8[k_] = x.u8[2 * k_ + 1]; pie_.q[b].u8[k_ + 8] = y.u8[2 * k_ + 1]; } }
static inline void pie_unzip16(int a, int b) { const pie_q_t x = pie_.q[a], y = pie_.q[b]; PIE_EACH(4) { pie_.q[a].s16[k_] = x.s16[2 * k_]; pie_.q[a].s16[k_ + 4] = y.s16[2 * k_]; pie_.q[b].s16[k_] = x.s16[2 * k_ + 1]; pie_.q[b].s16[k_ + 4] = y.s16[2 * k_ + 1]; } }
#define V_LOAD(d, p) ((p) = (void *)pie_load(d, p))
#define V_LOAD_BY(d, p, by) ((p) = (void *)(pie_load(d, p) - 16 + (by)))
#define V_STORE(s, p) ((p) = (void *)pie_store(s, p))
#define V_LOAD_AT(d, p) (pie_.sar_byte = (uintptr_t)(p) & 15, V_LOAD(d, p))
#define V_ALIGN(d, lo, hi) pie_pair(lo, hi, pie_.sar_byte, &pie_.q[d], NULL)
#define V_ALIGN_BY(bytes) (pie_.sar_byte = (bytes))
#define V_SLIDE(hi, lo, bytes) pie_pair(lo, hi, bytes, &pie_.q[lo], &pie_.q[hi])
#define V_FILL16(d, p) do { PIE_EACH(8) pie_.q[d].s16[k_] = *(p); (p)++; } while (0)
#define V_FILL8(d, p) do { PIE_EACH(16) pie_.q[d].s8[k_] = *(p); (p)++; } while (0)
#define V_MOVE(d, s) (pie_.q[d] = pie_.q[s])
#define V_XOR(d, a, b) do { PIE_EACH(2) pie_.q[d].u64[k_] = pie_.q[a].u64[k_] ^ pie_.q[b].u64[k_]; } while (0)
#define V_EXT8(d0, d1, s) do { const pie_q_t x_ = pie_.q[s]; PIE_EACH(16) pie_.q[k_ < 8 ? d0 : d1].s16[k_ & 7] = x_.s8[k_]; } while (0)
#define V_ADD16(d, a, b) do { PIE_EACH(8) pie_.q[d].s16[k_] = pie_sat16(pie_.q[a].s16[k_] + pie_.q[b].s16[k_]); } while (0)
#define V_SUB16(d, a, b) do { PIE_EACH(8) pie_.q[d].s16[k_] = pie_sat16(pie_.q[a].s16[k_] - pie_.q[b].s16[k_]); } while (0)
#define V_MIN16(d, a, b) do { PIE_EACH(8) pie_.q[d].s16[k_] = pie_.q[a].s16[k_] < pie_.q[b].s16[k_] ? pie_.q[a].s16[k_] : pie_.q[b].s16[k_]; } while (0)
#define V_MAX16(d, a, b) do { PIE_EACH(8) pie_.q[d].s16[k_] = pie_.q[a].s16[k_] > pie_.q[b].s16[k_] ? pie_.q[a].s16[k_] : pie_.q[b].s16[k_]; } while (0)
#define V_SHIFT(n) (pie_.sar = (n))
#define V_MUL16(d, a, b) do { PIE_EACH(8) pie_.q[d].s16[k_] = (int16_t)(pie_.q[a].s16[k_] * pie_.q[b].s16[k_] >> pie_.sar); } while (0)
#define V_MUL8(d0, d1, a, b) do { const pie_q_t x_ = pie_.q[a], y_ = pie_.q[b];                                                                       \
                                  PIE_EACH(16) pie_.q[k_ < 8 ? d0 : d1].s16[k_ & 7] = (int16_t)(x_.s8[k_] * y_.s8[k_] >> pie_.sar); } while (0)
#define V_ACC_ZERO() memset(pie_.acc, 0, sizeof(pie_.acc))
#define V_ACC16(a, b) do { PIE_EACH(8) pie_.acc[k_] += pie_.q[a].s16[k_] * pie_.q[b].s16[k_]; } while (0)
#define V_ACC_GET16(d, n) do { PIE_EACH(8) pie_.q[d].s16[k_] = pie_sat16(pie_.acc[k_] >>= (n)); } while (0)
#define V_ZIP8(a, b) pie_zip8(a, b)
#define V_UNZIP8(a, b) pie_unzip8(a, b)
#define V_UNZIP16(a, b) pie_unzip16(a, b)
#endif
