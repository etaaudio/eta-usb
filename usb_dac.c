/* See usb_dac.h. From ETA's receiver and Lyte OS, which had a copy each. SPDX-License-Identifier: MIT */
#include "usb_dac.h"
#include <errno.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>

static const uint32_t rates[] = { 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000, 1411200 };
enum { N_RATES = sizeof rates / sizeof rates[0], RANGES = 64 };
_Static_assert(DAC_FORMATS == 4 * N_RATES, "room for every rate in every format");

static uint32_t get32(const uint8_t *b) { return b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }
static bool no(usb_dac *d, const char *why) { d->why = why; return false; }

static int control(int fd, uint8_t type, uint8_t req, uint16_t value, uint16_t index, void *data, uint16_t len)
{
    struct usbdevfs_ctrltransfer c = { type, req, value, index, len, 1000, data };
    return ioctl(fd, USBDEVFS_CONTROL, &c);
}
static uint16_t unit(const usb_dac *d, int id) { return (uint16_t)(id << 8 | d->ac_if); }

/* ---- descriptors (untrusted: they come from the device) ---- */
static unsigned ep_bytes(const uint8_t *e) { unsigned w = e[4] | (unsigned)e[5] << 8; return (w & 0x7ff) * (1 + (w >> 11 & 3)); }

bool dac_parse(usb_dac *d, const uint8_t *b, size_t n)
{
    dac_setting c = { 0 };
    int ac = -1, as_if = -1, raw_if = -1;
    bool as = false, pcm = false, raw = false;
    *d = (usb_dac){ .ac_if = -1, .as_if = -1 };
    for (size_t i = 0;;) {
        bool end = i + 2 > n || b[i] < 2 || i + b[i] > n;
        const uint8_t *e = b + i;
        if (end || e[1] == 4) {   /* a new interface setting: is the one before it usable? */
            int k = c.subslot - 2;
            bool ok = as && c.ch == 2 && c.ep_out && c.ep_fb && c.out_max && c.out_max <= 1024 && c.out_shift <= 3 && c.fb_shift <= 5 && c.fb_max >= 3;
            if (ok && raw && c.subslot == 4 && !d->raw.alt) { d->raw = c; raw_if = as_if; }
            if (ok && pcm && k >= 0 && k <= 2 && c.bits <= c.subslot * 8 && c.bits >= (k ? 24 : 16) && c.bits > d->set[k].bits &&
                (d->as_if < 0 || d->as_if == as_if)) {   /* of two alike, the one with more bits */
                d->set[k] = c;
                d->as_if = as_if;
                d->ac_if = ac;
            }
            as = false;
            if (end) break;
            if (e[0] >= 9 && e[5] == 1 && e[6] == 1 && e[7] == 0x20) ac = e[2];
            if (e[0] >= 9 && e[5] == 1 && e[6] == 2 && e[7] == 0x20 && e[3]) {
                c = (dac_setting){ .alt = e[3] };
                as_if = e[2];
                as = true;
                pcm = raw = false;
            }
        } else if (as && e[1] == 0x24 && e[0] >= 16 && e[2] == 1) {
            c.term = e[3]; pcm = e[5] == 1 && (e[6] & 1); c.ch = e[10];
            raw = e[5] == 1 && !(e[6] | e[7] | e[8]) && e[9] == 0x80;
        } else if (as && e[1] == 0x24 && e[0] >= 6 && e[2] == 2) {
            c.subslot = e[4]; c.bits = e[5];
        } else if (as && e[1] == 5 && e[0] >= 7 && (e[3] & 3) == 1) {
            unsigned shift = e[6] ? e[6] - 1u : 0;
            if (!(e[2] & 0x80)) { c.ep_out = e[2]; c.out_max = ep_bytes(e); c.out_shift = shift; }
            else if ((e[3] >> 4 & 3) == 1) { c.ep_fb = e[2]; c.fb_max = ep_bytes(e); c.fb_shift = shift; }
        }
        i += b[i];
    }
    if (raw_if != d->as_if) d->raw.alt = 0;
    for (size_t i = 0; i + 2 <= n && b[i] >= 2 && i + b[i] <= n; i += b[i])
        d->more |= b[i + 1] == 4 && b[i] >= 9 && b[i + 5] == 1 && b[i + 2] != d->ac_if && b[i + 2] != d->as_if;
    return (d->as_if >= 0 && d->ac_if >= 0) || no(d, "no stereo USB Audio 2 output with feedback");
}

/* A terminal's clock source; 0: none. */
static int find_clock(const usb_dac *d, int fd, const uint8_t *b, size_t n, int term)
{
    int id = 0;
    for (int hop = 0; hop < 4; hop++) {
        int next = 0;
        for (size_t i = 0; i + 2 < n && b[i] >= 2 && i + b[i] <= n; i += b[i]) {
            const uint8_t *e = b + i;
            if (e[1] != 0x24 || e[0] < 5) continue;
            if (!hop && e[2] == 0x02 && e[0] >= 17 && e[3] == term) next = e[7];   /* input terminal */
            if (!hop && e[2] == 0x03 && e[0] >= 12 && e[3] == term) next = e[8];   /* output terminal */
            if (hop && e[3] == id) {
                if (e[2] == 0x0a && e[0] == 8) return id;                           /* clock source */
                if (e[2] == 0x0b) {                                                 /* selector: which input is it on? 1 is the first */
                    uint8_t pin = 0;
                    if (control(fd, 0xa1, 1, 0x0100, unit(d, id), &pin, 1) != 1) pin = e[4] == 1;   /* no answer, but no choice either */
                    if (pin && pin <= e[4] && pin + 4 < e[0]) next = e[4 + pin];
                }
                if (e[2] == 0x0c && e[0] == 7) next = e[4];                         /* multiplier */
                if (e[2] >= 0x0a && e[2] <= 0x0c) break;                            /* ids are used once: copies would each cost a request */
            }
        }
        if (!next) return 0;
        id = next;
    }
    return 0;
}

/* ---- formats and rates ---- */
static uint32_t nominal(uint32_t rate) { return (uint32_t)(((uint64_t)rate << 16) / 8000); }
static unsigned most(const dac_setting *a) { return a->out_max / (a->subslot * 2u); }   /* frames in a packet */

static const dac_setting *setting(const usb_dac *d, uint8_t bytes)
{
    if (bytes == DAC_DSD) return d->dsd && d->raw.alt ? &d->raw : NULL;
    return bytes >= 2 && bytes <= 4 && d->set[bytes - 2].alt ? &d->set[bytes - 2] : NULL;
}

/* With a frame to spare for a DAC that runs fast (dac_feedback never asks for more than fits). */
bool dac_fits(const usb_dac *d, uint8_t bytes, uint32_t rate)
{
    const dac_setting *a = setting(d, bytes);
    return a && rate && rate <= rates[N_RATES - 1] && ((((uint64_t)nominal(rate) << a->out_shift) + 0xffff) >> 16) + 1 <= most(a);
}

static void offer(usb_dac *d, uint32_t rate)
{
    static const uint8_t all[] = { 2, 3, 4, DAC_DSD };
    for (int i = 0; i < 4; i++) if (dac_fits(d, all[i], rate) && d->nf < DAC_FORMATS) d->f[d->nf++] = (dac_format){ all[i], rate };
}

bool dac_clock(usb_dac *d, int fd, const uint8_t *desc, size_t n)
{
    uint8_t r[2 + 12 * RANGES];
    d->nf = 0;
    d->clock = 0;
    for (int k = 0; k < 3 && !d->clock; k++) if (d->set[k].alt) d->clock = find_clock(d, fd, desc, n, d->set[k].term);
    if (!d->clock) return no(d, "its clock can't be found");
    /* How many first, then exactly those, as Linux's own driver asks: some DACs refuse a request for more. */
    unsigned k = control(fd, 0xa1, 2, 0x0100, unit(d, d->clock), r, 2) == 2 ? r[0] | (unsigned)r[1] << 8 : 0;
    if (k > RANGES) k = RANGES;
    int got = k ? control(fd, 0xa1, 2, 0x0100, unit(d, d->clock), r, (uint16_t)(2 + 12 * k)) : 0;
    k = got >= 14 ? (unsigned)(got - 2) / 12 : 0;
    for (unsigned i = 0; i < N_RATES; i++)
        for (unsigned j = 0; j < k; j++) {
            uint32_t lo = get32(r + 2 + 12 * j), hi = get32(r + 6 + 12 * j), step = get32(r + 10 + 12 * j);
            if (rates[i] < lo || rates[i] > hi || (step && (rates[i] - lo) % step)) continue;
            offer(d, rates[i]);
            break;
        }
    return true;
}

uint32_t dac_rate(const usb_dac *d, int fd)
{
    uint8_t r[4] = { 0 };
    return control(fd, 0xa1, 1, 0x0100, unit(d, d->clock), r, 4) == 4 ? get32(r) : 0;
}

/* After a request that failed: is it no use asking on? Unplugged, or a second one timed out. One slow answer is forgiven: a clock may be
 * settling. More would keep the caller waiting a second each. */
static bool gone(int *late) { return errno == ENODEV || (errno == ETIMEDOUT && ++*late > 1); }

/* Looks up to `looks` times, 50 ms apart: clocks need a moment to settle. False with errno set: it is gone. */
static bool set_rate(usb_dac *d, int fd, uint32_t rate, int looks)
{
    uint8_t w[4] = { (uint8_t)rate, (uint8_t)(rate >> 8), (uint8_t)(rate >> 16), (uint8_t)(rate >> 24) };
    int late = 0;
    errno = 0;
    if (dac_rate(d, fd) == rate) return true;
    if (gone(&late)) return false;
    if (control(fd, 0x21, 1, 0x0100, unit(d, d->clock), w, 4) < 0 && gone(&late)) return false;
    for (int i = 0; i < looks; i++) {
        nanosleep(&(struct timespec){ 0, 50000000 }, NULL);
        errno = 0;
        if (dac_rate(d, fd) == rate) return true;
        if (gone(&late)) return false;
    }
    errno = 0;
    return false;
}

bool dac_try_rates(usb_dac *d, int fd)
{
    d->nf = 0;
    for (unsigned i = 0; i < N_RATES; i++) {
        if (!dac_fits(d, 2, rates[i]) && !dac_fits(d, 3, rates[i]) && !dac_fits(d, 4, rates[i]) && !dac_fits(d, DAC_DSD, rates[i])) continue;
        if (set_rate(d, fd, rates[i], 3)) offer(d, rates[i]);
        else if (errno) break;
    }
    return d->nf || no(d, "it takes no rate we know");
}

static bool set_alt(const usb_dac *d, int fd, unsigned alt)
{
    return !ioctl(fd, USBDEVFS_SETINTERFACE, &(struct usbdevfs_setinterface){ (unsigned)d->as_if, alt });
}

bool dac_stop(usb_dac *d, int fd)
{
    d->a = NULL;
    return (d->stopped = set_alt(d, fd, 0)) || no(d, "it doesn't stop");
}

bool dac_set(usb_dac *d, int fd, uint8_t bytes, uint32_t rate)
{
    const dac_setting *a = setting(d, bytes);
    if (!dac_fits(d, bytes, rate)) return no(d, "it can't play this");
    d->phase = d->next = 0;
    if (d->a == a && d->rate == rate) return true;
    if (!d->stopped && !dac_stop(d, fd)) return false;
    if (!set_rate(d, fd, rate, 10)) return no(d, "it refused the rate");
    d->stopped = false;
    if (!set_alt(d, fd, a->alt)) return no(d, "it refused the sample size");
    d->a = a;
    d->rate = rate;
    d->nominal = d->fb = nominal(rate);
    d->scale = 0;
    return true;
}

/* ---- while it plays ---- */
static void fill_in(struct usbdevfs_urb *x, uint8_t ep, unsigned packs, unsigned bytes)
{
    *x = (struct usbdevfs_urb){ .type = USBDEVFS_URB_TYPE_ISO, .endpoint = ep, .flags = USBDEVFS_URB_ISO_ASAP, .buffer = x->buffer,
                                .buffer_length = (int)bytes, .number_of_packets = (int)packs, .usercontext = x->usercontext };
}

uint32_t dac_packets(usb_dac *d, struct usbdevfs_urb *x, unsigned us)   /* as many frames a packet as the DAC asks for, the rest carried over */
{
    const dac_setting *a = d->a;
    unsigned packs = us / 125 >> a->out_shift, stride = a->subslot * 2u;
    uint32_t frames = 0;
    d->next = d->phase;
    for (unsigned i = 0; i < packs; i++) {
        uint64_t p = d->next + ((uint64_t)d->fb << a->out_shift);
        uint32_t n = (uint32_t)(p >> 16);
        d->next = (uint32_t)(p & 0xffff);
        if (n > most(a)) n = most(a);
        x->iso_frame_desc[i].length = n * stride;
        frames += n;
    }
    fill_in(x, a->ep_out, packs, frames * stride);
    return frames;
}

void dac_keep(usb_dac *d) { d->phase = d->next; }

void dac_ask_feedback(const usb_dac *d, struct usbdevfs_urb *x, unsigned us)
{
    unsigned packs = us / 125 >> d->a->fb_shift, len = d->a->fb_max < 4 ? d->a->fb_max : 4;
    if (!packs) packs = 1;
    for (unsigned i = 0; i < packs; i++) x->iso_frame_desc[i].length = len;
    fill_in(x, d->a->ep_fb, packs, packs * len);
}

/* A feedback value as 16.16 frames a microframe; 0: far from the rate that plays. Some DACs count in 10.14, or a millisecond, or both: from a
 * quarter to eight times as much. Only one of these can come within 1/8 of the rate, and the DAC is held to it. */
static uint32_t scaled(usb_dac *d, uint32_t f)
{
    for (unsigned s = d->scale ? d->scale : 1; s <= (d->scale ? d->scale : 6); s++) {
        uint32_t v = f << 2 >> (s - 1);
        if (v >= d->nominal - d->nominal / 8 && v <= d->nominal + d->nominal / 8) { d->scale = s; return v; }
    }
    return 0;
}

dac_fb dac_feedback(usb_dac *d, const struct usbdevfs_urb *x)   /* the average of its valid values */
{
    const uint8_t *b = x->buffer;
    uint32_t top = (uint32_t)(((uint64_t)most(d->a) << 16) >> d->a->out_shift);   /* never more than a packet holds */
    uint64_t sum = 0;
    unsigned n = 0, off = 0;
    bool odd = false;
    for (int i = 0; i < x->number_of_packets; off += x->iso_frame_desc[i].length, i++) {
        const struct usbdevfs_iso_packet_desc *p = &x->iso_frame_desc[i];
        if (p->status || p->actual_length < 3) continue;
        uint32_t f = b[off] | (uint32_t)b[off + 1] << 8 | (uint32_t)b[off + 2] << 16 | (p->actual_length > 3 ? (b[off + 3] & 15u) << 24 : 0);   /* some leave rubbish in the top 4 bits */
        uint32_t v = scaled(d, f);
        if (!v) { odd |= f != 0; continue; }   /* 0: not running yet */
        sum += v < top ? v : top;
        n++;
    }
    if (n) d->fb = (uint32_t)((sum + n / 2) / n);
    else if (odd) d->scale = 0;   /* found from a false start, perhaps: look again */
    return n ? DAC_FB_OK : odd ? DAC_FB_ODD : DAC_FB_NONE;
}
