/* What a USB Audio Class 2 DAC is and how to talk to it: for players that drive one themselves through Linux's usbfs.
 * SPDX-License-Identifier: MIT
 *
 * The player finds the DAC, takes it, queues the transfers and keeps the time. This file reads the DAC's descriptors, sets its
 * clock, sizes the packets and follows its feedback. Two channels, 16 to 32 bits, a DAC that gives feedback. High speed USB only:
 * the player checks that (USBDEVFS_GET_SPEED). Not for several threads at once: the player sees to it. */
#ifndef USB_DAC_H
#define USB_DAC_H
#include <linux/usbdevice_fs.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { DAC_FORMATS = 44, DAC_DSD = 0x84 };   /* DAC_DSD stands where `bytes` do: native DSD, 4 bytes a sample */

typedef struct {
    uint8_t alt, ep_out, ep_fb, subslot, bits, ch, term;   /* subslot: bytes a sample */
    unsigned out_max, out_shift, fb_max, fb_shift;         /* bytes a packet; one every 1 << shift microframes (0.125 ms) */
} dac_setting;

typedef struct { uint8_t bytes; uint32_t rate; } dac_format;   /* 2, 3 or 4 bytes a sample, little endian; or DAC_DSD */

typedef struct {
    int ac_if, as_if;              /* the two interfaces to claim: control, sound */
    bool more;                     /* it has other audio or MIDI interfaces too */
    dac_setting set[3];            /* for 2, 3 and 4 bytes; alt 0: not offered */
    dac_setting raw;               /* for "raw data" of 4 bytes and nothing else; alt 0: none. Its descriptors can't say that this is DSD */
    bool dsd;                      /* the player's, after dac_parse: it knows that raw is DSD, and the byte order. Else raw is never used: loud noise */
    dac_format f[DAC_FORMATS];     /* what it plays, after dac_clock or dac_try_rates */
    unsigned nf;
    const dac_setting *a;          /* the one that is set; NULL: stopped. Points into this struct: don't copy it */
    uint32_t rate;
    const char *why;               /* the last reason for a false */
    /* the module's own */
    int clock;
    bool stopped;
    uint32_t nominal, fb, phase, next;   /* 16.16 frames a microframe */
    unsigned scale;                      /* what its feedback is counted in, as scaled() found it; 0: not known yet */
} usb_dac;

/* From the descriptors alone (read from the usbfs file), before the DAC is touched. dac_parse starts afresh. */
bool dac_parse(usb_dac *d, const uint8_t *desc, size_t n);
bool dac_fits(const usb_dac *d, uint8_t bytes, uint32_t rate);   /* a setting can carry it; whether the clock can, dac_clock says */

/* With both interfaces claimed. These wait for the DAC. Times are for one that answers; one that doesn't adds up to 2 s to each. */
bool dac_clock(usb_dac *d, int fd, const uint8_t *desc, size_t n);   /* finds the clock and fills f; none if it won't list its rates */
bool dac_try_rates(usb_dac *d, int fd);                              /* then: tries each, up to 2.5 s */
uint32_t dac_rate(const usb_dac *d, int fd);                         /* what its clock runs at; 0: no answer */
bool dac_stop(usb_dac *d, int fd);                                   /* ends every transfer: take them back before dac_set */
/* Stops it first if that wasn't done. Up to 0.5 s; at once if the clock is right, and if all is as it was it isn't even stopped.
 * Every dac_set starts the fraction at 0. A changed format or rate forgets the feedback too. */
bool dac_set(usb_dac *d, int fd, uint8_t bytes, uint32_t rate);

/* While it plays, so only after a dac_set that said true: no system calls. Both requests are filled in but for buffer and usercontext, which stay as they are.
 * They have at most us / 125 packets (feedback: at least one). */
uint32_t dac_packets(usb_dac *d, struct usbdevfs_urb *x, unsigned us);   /* sound that long: its frames. 0: too short for this DAC */
void dac_keep(usb_dac *d);   /* that piece will go, in this order. Until then dac_packets says the same again */
void dac_ask_feedback(const usb_dac *d, struct usbdevfs_urb *x, unsigned us);
typedef enum { DAC_FB_NONE, DAC_FB_OK, DAC_FB_ODD } dac_fb;   /* ODD: it asks for a rate far from the one that plays; ignored */
dac_fb dac_feedback(usb_dac *d, const struct usbdevfs_urb *x);   /* a finished feedback request */
#endif
