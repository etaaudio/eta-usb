/* usb_dac.c against a pretend DAC, which may say anything. SPDX-License-Identifier: MIT */
#include "pretend_dac.h"
#include <stdio.h>
#define ioctl fake_ioctl
#define nanosleep fake_sleep
#include "../usb_dac.c"
#undef ioctl
#undef nanosleep

static usb_dac d;
static const uint8_t dac[] = { HEAD, AS(1, 2, 16, 392), AS(2, 3, 24, 588), AS(3, 4, 32, 784) };

static bool offers(uint8_t bytes, uint32_t rate)
{
    for (unsigned i = 0; i < d.nf; i++) if (d.f[i].bytes == bytes && d.f[i].rate == rate) return true;
    return false;
}

static bool parse(const uint8_t *b, size_t n)   /* from a block of exactly n bytes: AddressSanitizer sees a read past it */
{
    uint8_t *m = malloc(n ? n : 1);
    memcpy(m, b, n);
    bool ok = dac_parse(&d, m, n);
    if (ok) dac_clock(&d, 0, m, n);
    free(m);
    for (int k = 0; k < 3; k++) {   /* whatever it said: only what can be played */
        const dac_setting *a = &d.set[k];
        assert(!a->alt || (a->subslot == k + 2 && a->ch == 2 && a->ep_out && a->ep_fb && a->out_max && a->out_max <= 1024 &&
                           a->out_shift <= 3 && a->fb_shift <= 5 && a->fb_max >= 3));
    }
    return ok;
}
#define DAC(...) do { static const uint8_t b_[] = { HEAD, __VA_ARGS__ }; assert(parse(b_, sizeof b_)); } while (0)

static struct usbdevfs_urb *urb(unsigned packs) { return calloc(1, sizeof(struct usbdevfs_urb) + packs * sizeof(struct usbdevfs_iso_packet_desc)); }

static void descriptors(void)
{
    ranges[0] = 1; range(0, 44100, 768000, 0); answer = 14;
    assert(parse(dac, sizeof dac));
    assert(d.ac_if == 0 && d.as_if == 1 && d.clock == 41 && !d.more);
    assert(d.set[0].alt == 1 && d.set[1].alt == 2 && d.set[2].alt == 3);
    assert(d.set[2].ep_out == 1 && d.set[2].ep_fb == 0x81 && d.set[2].out_max == 784 && !d.set[2].out_shift && d.set[2].fb_max == 4 && d.set[2].fb_shift == 3);

    DAC(AS(1, 4, 24, 200));                       /* 24 bits in 4 bytes */
    assert(d.set[2].alt == 1 && offers(4, 192000));
    DAC(AS(1, 4, 24, 200), AS(2, 4, 32, 200));    /* of two alike, the one with more bits, in either order */
    assert(d.set[2].alt == 2);
    DAC(AS(1, 4, 32, 200), AS(2, 4, 24, 200));
    assert(d.set[2].alt == 1);
    DAC(AS(1, 4, 32, 200), 9, 4, 2, 0, 0, 1, 3, 0x20, 0);   /* a MIDI interface: said, not refused */
    assert(d.more && d.nf);
    assert(!parse(dac, 60) && d.why);

    /* the clock selector: two clocks, the one it is on; one it won't name is no clock, unless there is only one */
    static const uint8_t two[] = { 8, 0x24, 0x0a, 41, 3, 7, 0, 0,   8, 0x24, 0x0a, 42, 3, 7, 0, 0,   9, 0x24, 0x0b, 40, 2, 41, 42, 0, 0,
                                   17, 0x24, 2, 1, 1, 1, 0, 40, 2, 3, 0, 0, 0, 0, 0, 0, 0 };
    static const int is[][2] = { { 1, 41 }, { 2, 42 }, { 3, 0 }, { 0, 0 }, { 255, 0 }, { -1, 0 } };
    for (size_t i = 0; i < sizeof is / sizeof is[0]; i++) { pin = is[i][0]; assert(find_clock(&d, 0, two, sizeof two, 1) == is[i][1]); }
    assert(parse(dac, sizeof dac) && d.clock == 41);
    pin = 2;
    assert(dac_parse(&d, dac, sizeof dac) && !dac_clock(&d, 0, dac, sizeof dac) && d.why);
    pin = 1;
}

/* Raw data plays only when the player says that it is DSD. */
static void raw_dsd(void)
{
    static const uint8_t b[] = { HEAD, AS(1, 2, 16, 388), AS(2, 4, 32, 776), RAW(3, 0, 776) };
    ranges[0] = 1; ranges[1] = 0; range(0, 44100, 768000, 0); answer = 14;
    assert(parse(b, sizeof b) && d.raw.alt == 3 && !d.dsd && offers(4, 88200) && !offers(DAC_DSD, 88200) && !dac_fits(&d, DAC_DSD, 88200) && !dac_set(&d, 0, DAC_DSD, 88200));
    assert(dac_parse(&d, b, sizeof b) && !d.nf);
    d.dsd = true;
    assert(dac_clock(&d, 0, b, sizeof b) && offers(DAC_DSD, 88200) && offers(DAC_DSD, 705600) && !offers(DAC_DSD, 1411200) && offers(4, 88200));
    assert(dac_set(&d, 0, 4, 176400) && alt_now == 2 && dac_set(&d, 0, DAC_DSD, 176400) && alt_now == 3 && d.a == &d.raw && dac_set(&d, 0, 2, 44100) && alt_now == 1);
    DAC(AS(1, 4, 32, 776), RAW(3, 1, 776));   /* PCM and raw in one: not raw */
    assert(!d.raw.alt);
    DAC(AS(1, 4, 32, 776));
    d.dsd = true;                              /* there is none, whatever the player says */
    assert(!dac_fits(&d, DAC_DSD, 88200) && !dac_set(&d, 0, DAC_DSD, 88200));
    static const uint8_t only_raw[] = { HEAD, RAW(1, 0, 776) };
    assert(!parse(only_raw, sizeof only_raw) && !d.raw.alt);
}

static void clock_rates(void)
{
    /* two single rates and a range; what a packet can't hold is left out */
    ranges[0] = 3; range(0, 44100, 44100, 0); range(1, 48000, 48000, 0); range(2, 96000, 768000, 96000); answer = 2 + 12 * 3;
    parse(dac, sizeof dac);
    assert(offers(2, 44100) && offers(4, 48000) && offers(3, 192000) && offers(4, 768000));
    assert(!offers(2, 88200) && !offers(4, 705600) && dac_fits(&d, 4, 705600));
    exact = true;                  /* a DAC that refuses a request for more than it has */
    parse(dac, sizeof dac);
    assert(d.nf == 3 * 6);
    exact = false;
    ranges[0] = ranges[1] = 255;   /* "65535 of them", but three came */
    parse(dac, sizeof dac);
    assert(offers(2, 48000));
    answer = sizeof ranges;        /* more than fits */
    parse(dac, sizeof dac);
    for (answer = -1; answer < 14; answer++) { assert(parse(dac, sizeof dac)); assert(!d.nf); }

    /* packets for the rate and one frame more are enough; no format or rate from nowhere */
    ranges[0] = 1; ranges[1] = 0; range(0, 44100, 1411200, 0); answer = 14;
    DAC(AS(1, 4, 32, 776));
    assert(offers(4, 768000) && !offers(4, 1411200));
    DAC(AS(1, 4, 32, 768));
    assert(offers(4, 705600) && !offers(4, 768000));
    DAC(AS(1, 2, 16, 712));
    assert(offers(2, 1411200) && !dac_fits(&d, 4, 48000) && !dac_fits(&d, 0, 48000) && !dac_fits(&d, 5, 48000) && !dac_fits(&d, 255, 48000) && !dac_fits(&d, 2, 0));
    assert(!dac_fits(&d, 2, 524288000) && !dac_fits(&d, 2, UINT32_MAX));

    /* it won't list them: tried, when the player wants that, and within 2 s whatever happens */
    answer = 0;
    only[0] = 44100; only[1] = 96000;
    assert(parse(dac, sizeof dac) && !d.nf);
    uint64_t t = now_ns;
    assert(dac_try_rates(&d, 0) && d.nf == 6 && offers(3, 96000) && !offers(3, 48000) && now_ns - t < 2000000000);
    stuck_clock = true; clock_hz = 1; t = now_ns;
    assert(!dac_try_rates(&d, 0) && now_ns - t < 2000000000);
    mute = true; t = now_ns;
    assert(!dac_try_rates(&d, 0) && now_ns - t <= 2000000000);
    mute = stuck_clock = false;
    only[0] = only[1] = 0;
    answer = 14;
}

/* A thousand copies of its selector, on itself or on nothing, and no answers: a few requests, not one each. */
static void many_selectors(void)
{
    static uint8_t b[sizeof dac + 1000 * 8];
    for (int input = 40; input <= 41; input++) {
        memcpy(b, dac, sizeof dac);
        for (int i = 0; i < 1000; i++) memcpy(b + sizeof dac + 8 * i, (uint8_t[]){ 8, 0x24, 0x0b, 40, 1, (uint8_t)input, 0, 0 }, 8);
        assert(dac_parse(&d, b, sizeof b));
        mute = true; asked = 0;
        dac_clock(&d, 0, b, sizeof b);
        assert(asked <= 12);
        mute = false;
    }
}

static void setting_it(void)
{
    assert(parse(dac, sizeof dac));
    clock_hz = 48000; settle = 6;                 /* a slow clock */
    assert(dac_set(&d, 0, 4, 96000) && alt_now == 3 && clock_hz == 96000 && d.a == &d.set[2]);
    settle = 0;
    d.fb += 7; d.phase = 9; asked = 0; alt_now = -1;   /* the same again: feedback kept, fraction at 0, the DAC not touched */
    assert(dac_set(&d, 0, 4, 96000) && d.fb == nominal(96000) + 7 && !d.phase && !asked && alt_now == -1);
    uint64_t t = now_ns;
    assert(dac_set(&d, 0, 2, 96000) && alt_now == 1 && now_ns == t && d.fb == nominal(96000));   /* the clock is right: no wait */
    assert(dac_stop(&d, 0) && !d.a && !alt_now && dac_set(&d, 0, 2, 96000) && alt_now == 1);
    assert(!dac_set(&d, 0, 2, 1411200 * 2u) && !dac_set(&d, 0, 5, 48000));
    stuck_clock = true; t = now_ns;
    assert(!dac_set(&d, 0, 2, 48000) && d.why && !d.a && now_ns - t <= 500000000);
    mute = true; t = now_ns;
    assert(!dac_set(&d, 0, 2, 48000) && now_ns - t <= 2000000000);   /* two requests, not one a look */
    mute = stuck_clock = false;
    for (int i = 1; i <= 3; i++) {   /* one slow answer, to any of the three requests of a change: it plays, unless the change itself got lost */
        clock_hz = 44100; slow_at = i; t = now_ns;
        assert(dac_set(&d, 0, 2, 48000) == (i != 2) && !slow_at && now_ns - t <= 1500000000);
        assert(dac_set(&d, 0, 2, 96000));
    }
    unplugged = true;
    assert(!dac_set(&d, 0, 2, 48000) && !dac_rate(&d, 0));
    unplugged = false;
}

static void packets(void)
{
    enum { S = 10 };
    struct usbdevfs_urb *x[8];
    for (int i = 0; i < 8; i++) x[i] = urb(32);
    static const uint32_t rate[] = { 44100, 48000, 192000, 705600 };
    for (int r = 0; r < 4; r++)
        for (int us = 125; us <= 4000; us *= 2)
            for (int how = 0; how < 2; how++) {   /* sized one by one, asked many times; or eight ahead */
                assert(parse(dac, sizeof dac) && dac_set(&d, 0, 4, rate[r]));
                uint64_t frames = 0;
                char mark;
                for (unsigned i = 0; i < S * 1000000u / (unsigned)us; i++) {
                    struct usbdevfs_urb *u = x[how ? i % 8 : 0];
                    u->buffer = u->usercontext = &mark;
                    uint32_t n = dac_packets(&d, u, (unsigned)us);
                    for (int k = 0; !how && k < 3; k++) assert(dac_packets(&d, u, (unsigned)us) == n);
                    dac_keep(&d);
                    assert(u->number_of_packets == us / 125 && u->buffer_length == (int)n * 8 && u->endpoint == 1 && u->buffer == &mark && u->usercontext == &mark);
                    for (int k = 0; k < u->number_of_packets; k++) assert(u->iso_frame_desc[k].length <= 784);
                    frames += n;
                }
                assert(frames + 2 >= (uint64_t)rate[r] * S && frames <= (uint64_t)rate[r] * S);
            }
    for (int i = 0; i < 1000; i++) dac_packets(&d, x[0], 125);
    uint32_t was = d.phase;
    dac_packets(&d, x[0], 125);
    assert(d.phase == was);
    DAC(AS(1, 4, 32, 784));
    d.set[2].out_shift = 2;   /* a packet every 0.5 ms */
    assert(dac_set(&d, 0, 4, 48000) && !dac_packets(&d, x[0], 125) && dac_packets(&d, x[0], 1000) == 48 && x[0]->number_of_packets == 2);
    for (int i = 0; i < 8; i++) free(x[i]);
}

static void feedback(void)
{
    uint8_t buf[16] = { 0 };
    struct usbdevfs_urb *b = urb(4);
    assert(parse(dac, sizeof dac) && dac_set(&d, 0, 2, 48000));
    uint32_t n48 = d.nominal;
    b->buffer = buf;
    dac_ask_feedback(&d, b, 4000);   /* its interval is 1 ms */
    assert(b->number_of_packets == 4 && b->buffer_length == 16 && b->endpoint == 0x81 && b->buffer == buf);
    for (int i = 0; i < 4; i++) b->iso_frame_desc[i].actual_length = 4;
    assert(dac_feedback(&d, b) == DAC_FB_NONE && d.fb == n48);   /* zeros: not running yet */
    put32(buf, 0xffffffff); put32(buf + 4, n48 + 10); put32(buf + 8, n48 + 20); put32(buf + 12, n48 + 5000);
    b->iso_frame_desc[3].status = 1;                             /* failed: not counted */
    assert(dac_feedback(&d, b) == DAC_FB_OK && d.fb == n48 + 15);
    for (int i = 0; i < 4; i++) { put32(buf + 4 * i, 2 * n48); b->iso_frame_desc[i].status = 0; }
    assert(dac_feedback(&d, b) == DAC_FB_ODD && d.fb == n48 + 15);
    for (int i = 0; i < 4; i++) b->iso_frame_desc[i].actual_length = 2;   /* too short to read */
    assert(dac_feedback(&d, b) == DAC_FB_NONE);
    d.set[0].out_max = 6 * 4;                                    /* never more than a packet holds */
    put32(buf, n48 + 100);
    b->iso_frame_desc[0].actual_length = 4;
    assert(dac_feedback(&d, b) == DAC_FB_OK && d.fb == n48);
    dac_ask_feedback(&d, b, 125);                                /* at least one */
    assert(b->number_of_packets == 1);
    free(b);
}

/* However a DAC counts, 100 ppm fast is followed, at every rate; a false start doesn't hold it to the wrong count. */
static void feedback_scales(void)
{
    static const uint32_t rate[] = { 44100, 48000, 192000, 768000, 1411200 };
    uint8_t buf[4];
    struct usbdevfs_urb *b = urb(1);
    b->buffer = buf;
    assert(parse(dac, sizeof dac));
    for (int k = 0; k < 5; k++)
        for (int s = -2; s <= 3; s++) {   /* 10.14, .., 16.16, 10.14 a ms, .., 16.16 a ms */
            d.a = &d.set[0];
            d.set[0].out_max = 1024;   /* room for all of them */
            d.scale = 0;
            d.nominal = d.fb = nominal(rate[k]);
            uint32_t want = d.nominal + d.nominal / 10000, said = s < 0 ? want >> -s : want << s;
            dac_ask_feedback(&d, b, 125);
            b->iso_frame_desc[0].actual_length = said >> 24 ? 4 : 3;
            put32(buf, said);
            assert(dac_feedback(&d, b) == DAC_FB_OK && d.fb <= want && want - d.fb < 4);
            b->iso_frame_desc[0].actual_length = 4;
            put32(buf, said | 0xa0000000);
            assert(dac_feedback(&d, b) == DAC_FB_OK && want - d.fb < 4);
            put32(buf, s < 0 ? said << 1 : said >> 1);   /* now it counts otherwise: ignored once, then followed */
            assert(dac_feedback(&d, b) == DAC_FB_ODD && want - d.fb < 4);
            assert(dac_feedback(&d, b) == DAC_FB_OK && want - d.fb < 8);
        }
    d.scale = 3;
    assert(dac_set(&d, 0, 2, 48000) && !d.scale);   /* another format: found anew */
    free(b);
}

static int damaged(int times)   /* cut short anywhere, then damaged at random (the same way every time) */
{
    for (size_t n = 0; n < sizeof dac; n++) parse(dac, n);
    struct usbdevfs_urb *x = urb(32);
    uint8_t buf[128];
    uint32_t r = 1;
    int still = 0;
    for (int i = 0; i < times; i++) {
        uint8_t m[sizeof dac];
        memcpy(m, dac, sizeof m);
        for (int k = 0; k <= i % 4; k++) {
            r = r * 1664525u + 1013904223u;
            m[(r >> 8) % sizeof m] = (uint8_t)(r >> 24);
        }
        pin = (int)(r >> 16 & 7);
        if (!parse(m, sizeof m)) continue;
        still++;
        for (unsigned f = 0; f < d.nf; f += 7) {   /* what is left of it plays within its packets */
            assert(dac_set(&d, 0, d.f[f].bytes, d.f[f].rate));
            x->buffer = buf;
            dac_ask_feedback(&d, x, 4000);
            assert(x->number_of_packets <= 32 && x->buffer_length <= (int)sizeof buf);
            for (int k = 0; k < x->number_of_packets; k++) x->iso_frame_desc[k].actual_length = x->iso_frame_desc[k].length;
            for (size_t k = 0; k < sizeof buf; k += 4) put32(buf + k, k & 4 ? r : d.nominal + d.nominal / 9);
            dac_feedback(&d, x);
            dac_packets(&d, x, 4000);
            for (int k = 0; k < x->number_of_packets; k++) assert(x->iso_frame_desc[k].length <= d.a->out_max);
        }
    }
    pin = 1;
    free(x);
    return still;
}

int main(void)
{
    descriptors();
    clock_rates();
    many_selectors();
    raw_dsd();
    setting_it();
    packets();
    feedback();
    feedback_scales();
    int n = 300000, still = damaged(n);
    assert(still > 0 && still < n);
    printf("usb_dac: ok (%d of %d damaged ones still usable)\n", still, n);
    return 0;
}
