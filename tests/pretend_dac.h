/* A pretend DAC for tests, in pretend time. Include it, then the .c files under test between
 *   #define ioctl fake_ioctl       and #undef ioctl
 *   #define nanosleep fake_sleep   and #undef nanosleep
 * SPDX-License-Identifier: MIT */
#include <assert.h>
#include <errno.h>
#include <linux/usbdevice_fs.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>

static uint64_t now_ns = 1000000000;
static uint8_t ranges[2 + 12 * 80];   /* the clock's answer to "which rates?" */
static int answer = sizeof ranges;    /* how many bytes of it come back */
static bool exact;                    /* it refuses a request for more than it has */
static int pin = 1;                   /* the input its clock selector is on; -1: it doesn't say */
static uint32_t clock_hz = 48000, asks;   /* its rate; the feedback it gives */
static uint32_t only[4];              /* rates its clock takes; none: all */
static int settle;                    /* how many times it still tells the old rate after a change */
static bool unplugged, no_transfers, stuck_clock, mute;   /* mute: requests time out */
static int slow_at;                   /* this request from now on times out, that one only; 0: none */
static int claimed, given_back, alt_now = -1, asked;
static struct { struct usbdevfs_urb *u; uint64_t end; } q[2][16];   /* [1]: feedback */
static int qn[2];
static uint64_t qend[2];
static unsigned longest;
static uint8_t *heard;
static size_t nheard;

static void put32(uint8_t *b, uint32_t v) { for (int i = 0; i < 4; i++) b[i] = (uint8_t)(v >> 8 * i); }
static uint32_t read32(const uint8_t *b) { return b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }
static void range(int i, uint32_t lo, uint32_t hi, uint32_t step)
{
    put32(ranges + 2 + 12 * i, lo); put32(ranges + 6 + 12 * i, hi); put32(ranges + 10 + 12 * i, step);
}

static int control_(struct usbdevfs_ctrltransfer *c)
{
    static uint32_t told, wanted;
    static int left;
    asked++;
    if (mute || (slow_at && !--slow_at)) { now_ns += (uint64_t)c->timeout * 1000000; errno = ETIMEDOUT; return -1; }
    if (c->bRequest == 2) {
        if (exact && c->wLength > answer) { errno = EPIPE; return -1; }
        int n = answer < c->wLength ? answer : c->wLength;
        if (n > 0) memcpy(c->data, ranges, (size_t)n);
        return n;
    }
    if (c->wLength == 1) {
        if (pin < 0) { errno = EPIPE; return -1; }
        *(uint8_t *)c->data = (uint8_t)pin;
        return 1;
    }
    if (c->bRequestType & 0x80) { put32(c->data, left ? told : clock_hz); if (left) left--; return 4; }
    wanted = read32(c->data);
    bool ok = !stuck_clock && (!only[0] || wanted == only[0] || wanted == only[1] || wanted == only[2] || wanted == only[3]);
    if (ok) { told = clock_hz; clock_hz = wanted; left = settle; }
    return 4;
}

static int submit_(struct usbdevfs_urb *x)
{
    int k = x->endpoint >> 7;
    unsigned all = 0;
    if (no_transfers) { errno = ENOSPC; return -1; }
    for (int i = 0; i < x->number_of_packets; i++) {
        unsigned l = x->iso_frame_desc[i].length;
        all += l;
        if (!k && l > longest) longest = l;
    }
    assert(all == (unsigned)x->buffer_length && qn[k] < 16);
    qend[k] = (qend[k] > now_ns ? qend[k] : now_ns) + (uint64_t)x->number_of_packets * 125000 * (k ? 8 : 1);
    q[k][qn[k]].u = x;
    q[k][qn[k]++].end = qend[k];
    return 0;
}

static int reap_(struct usbdevfs_urb **out)
{
    for (int k = 0; k < 2; k++) {
        if (!qn[k] || (q[k][0].end > now_ns && !unplugged)) continue;
        struct usbdevfs_urb *x = q[k][0].u;
        memmove(q[k], q[k] + 1, (size_t)--qn[k] * sizeof q[k][0]);
        x->status = 0;
        for (int i = 0; i < x->number_of_packets; i++) {
            x->iso_frame_desc[i].status = 0;
            if (k) { put32((uint8_t *)x->buffer + 4 * i, asks); x->iso_frame_desc[i].actual_length = 4; }
        }
        if (!k && heard) { memcpy(heard + nheard, x->buffer, (size_t)x->buffer_length); nheard += (size_t)x->buffer_length; }
        *out = x;
        return 0;
    }
    errno = unplugged ? ENODEV : EAGAIN;
    return -1;
}

static int fake_ioctl(int fd, unsigned long req, ...)
{
    (void)fd;
    va_list ap;
    va_start(ap, req);
    void *a = va_arg(ap, void *);
    va_end(ap);
    if (req == USBDEVFS_REAPURBNDELAY) return reap_(a);
    if (unplugged) { errno = ENODEV; return -1; }
    if (req == USBDEVFS_CONTROL) return control_(a);
    if (req == USBDEVFS_SUBMITURB) return submit_(a);
    if (req == USBDEVFS_GET_SPEED) return 3;   /* high speed */
    if (req == USBDEVFS_SETINTERFACE) alt_now = (int)((struct usbdevfs_setinterface *)a)->altsetting;
    if (req == USBDEVFS_DISCONNECT_CLAIM) claimed++;
    if (req == USBDEVFS_IOCTL) given_back++;
    if (req == USBDEVFS_DISCARDURB)
        for (int k = 0; k < 2; k++) { for (int i = 0; i < qn[k]; i++) q[k][i].end = 0; qend[k] = 0; }
    return 0;
}

__attribute__((unused)) static int fake_sleep(const struct timespec *t, struct timespec *rest)
{
    (void)rest;
    now_ns += (uint64_t)t->tv_sec * 1000000000 + (uint64_t)t->tv_nsec;
    return 0;
}

/* Its descriptors: AS is a setting with `sub` bytes a sample, `bits` of them used, and packets of `max` bytes. */
#define AS(alt, sub, bits, max) \
    9, 4, 1, alt, 2, 1, 2, 0x20, 0,   16, 0x24, 1, 1, 0, 1, 1, 0, 0, 0, 2, 3, 0, 0, 0, 0,   6, 0x24, 2, 1, sub, bits, \
    7, 5, 0x01, 5, (max) & 255, (max) >> 8, 1,   8, 0x25, 1, 0, 0, 0, 0, 0,   7, 5, 0x81, 0x11, 4, 0, 4
/* The same for raw data of 4 bytes; `also` 1: and PCM. */
#define RAW(alt, also, max) \
    9, 4, 1, alt, 2, 1, 2, 0x20, 0,   16, 0x24, 1, 1, 0, 1, also, 0, 0, 0x80, 2, 3, 0, 0, 0, 0,   6, 0x24, 2, 1, 4, 32, \
    7, 5, 0x01, 5, (max) & 255, (max) >> 8, 1,   8, 0x25, 1, 0, 0, 0, 0, 0,   7, 5, 0x81, 0x11, 4, 0, 4
#define HEAD HEAD_OF(1, 2)
#define HEAD_OF(vl, vh)   /* its maker's number */ \
    18, 1, 0, 2, 0xef, 2, 1, 64, vl, vh, 3, 4, 0, 1, 1, 2, 3, 1,                           \
    9, 2, 0, 0, 2, 1, 0, 0x80, 50,                                                       \
    9, 4, 0, 0, 0, 1, 1, 0x20, 0,                                                  /* control interface */ \
    9, 0x24, 1, 0, 2, 8, 0, 0, 0,                                                        \
    8, 0x24, 0x0a, 41, 3, 7, 0, 0,                                                 /* clock source 41 */ \
    8, 0x24, 0x0b, 40, 1, 41, 0, 0,                                                /* selector 40, its input 41 */ \
    17, 0x24, 2, 1, 1, 1, 0, 40, 2, 3, 0, 0, 0, 0, 0, 0, 0,                        /* input terminal 1, clock 40 */ \
    9, 4, 1, 0, 0, 1, 2, 0x20, 0                                                  /* streaming interface, off */
