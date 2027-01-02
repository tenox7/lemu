/*
 * Crystal CS4231 codec core, for the DMA engines in front of it
 *
 * Copyright (c) 2006 Fabrice Bellard
 * Copyright (c) 2026 Hans Christian Winther-Sorensen
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 *
 * SPDX-License-Identifier: MIT
 */

/*
 * The codec side of the CS4231: the index, data and status registers, the
 * indirect registers, the formats and rates, the DAC volume, and the
 * playback clock with the FIFO the DMA engine fills. The DMA engine in
 * front of it (the SPARCstation 5's APC, cs4231.c) decides when samples
 * are taken from guest memory, and raises its own interrupts; the codec
 * plays what was taken into the audiodev at its rate.
 *
 * Capture: while the DMA engine has capture on (and CEN is set in I9),
 * a clock in the codec records every CS4231_CAP_TICK_NS what the
 * audiodev's input voice has for that time, at the playback rate (I8;
 * the CS4231 has one sample clock) in the capture format (I28 in mode
 * 2, I8 in mode 1), and silence for what the voice lacks: a backend
 * without input records silence, as a machine with nothing plugged in.
 * The clock counts ticks, not time: a tick that comes late records one
 * tick's worth, as the backend, whose timer is late then too, fills the
 * voice with one period's worth. Counting time instead outran the input
 * and filled the gaps with silence (a 400 Hz tone recorded at 390 Hz).
 * A tick's samples go to the DMA engine in CS4231_CAP_STEPS parts over
 * the tick, not at once.
 * The input voice is opened when capture first runs, not before.
 *
 * Input gain: I0 (left, and mono) and I1 (right) set each channel's gain,
 * 0 to 22.5 dB in 1.5 dB steps, and with the microphone chosen as the
 * source, MGE adds 20 dB. Every recorded sample goes through it and is
 * clipped to 16 bits before it is encoded. The machine has one audiodev
 * input, plugged into the line, aux 1 and microphone inputs alike. The
 * fourth source is the post-mixed DAC output: what the output mixer
 * plays (below), as a PC's "stereo mix".
 *
 * The output mixer: the DAC's output, after its attenuation and mute
 * (I6/I7), is summed with the analog inputs: AUX1 (I2/I3) and LINE
 * (I18/I19), each +12 to -34.5 dB in 1.5 dB steps with its own mute, all
 * muted at reset. The audiodev's input is plugged into both; AUX2 (I4/I5)
 * and the mono input (I26) are wired to nothing on these machines and add
 * nothing. With LBE in I13 the ADC's data, attenuated by LBA (0 to -94.5
 * dB in 1.5 dB steps), is added digitally to the playback data before the
 * DAC: the digital loopback that Solaris's audiocs drives with its
 * monitor gain. Results are clipped to 16 bits at the DAC and at the
 * mixer's output.
 *
 * While none of these paths is in use (LBE off, AUX1 and LINE muted, and
 * capture not recording the mixed output) the codec plays as before:
 * what the FIFO holds goes to the audiodev with the DAC attenuation as the
 * voice's volume. Once one is, the codec mixes its output itself, as a
 * stereo voice at the codec's rate with the attenuations applied to the
 * samples. The mixer has one clock, the playback timeline: each audio
 * callback mixes the frames due since the last one, by
 * QEMU_CLOCK_VIRTUAL, frame by frame: the playback samples whose time has
 * come (silence before the first and after the last), the input voice's
 * next frames, the ADC's frame (from its source, the mixed source being
 * the mixer's previous frame, one sample of loopback delay as on the
 * chip), the loopback and the analog inputs. Each callback reads from the
 * input voice the frames it mixes and no more: a backend that has more
 * keeps them in QEMU's input buffer (as long as the audiodev's input
 * buffer, which then holds the input back), one that is short gives
 * silence for the rest. The input path's latency is therefore what the
 * backend's input lags behind its output, bounded by that buffer; the
 * ring never holds more than 50 ms (more would be dropped).
 *
 * Capture of the codec's inputs doesn't pass through the mixer, as on the
 * chip, and doesn't depend on its clock: the capture clock reads the
 * input voice as it does without the mixer, a tick's worth a tick, and
 * what it read is what the mixer has of the input. The mixer's frames
 * follow the time, which the input falls behind when ticks come late (see
 * above): that leaves gaps in what the mixer plays of the input, not in
 * the recording.
 *
 * While capture records the mixed output the ADC's frames go into a
 * second ring that the capture clock takes them from, each one once and in
 * order, so capture neither drifts from playback nor loses frames to a
 * late tick, and what the mixer skips when the backend holds it back for
 * long leaves no gap; it records silence only when the mixer has made
 * nothing for a second (it stopped). The mixer runs as fast as the backend
 * takes its output, so recording the mixed output lags what is played by
 * the backend's output buffer plus a capture tick. When the mixer starts,
 * the ADC's first mixed-source sample is silence (the frame before it
 * ran). Under qtest everything runs on the virtual clock and is
 * deterministic.
 *
 * The codec's own interrupt flags, INT in the status register and PI or
 * CI in I24, are set by the DMA engine with its interrupts, not by the
 * codec's sample counters (I14/I15, I30/I31, IEN in I10), which are not
 * modelled.
 * A write to I24 clears the flags written as 0, and INT when none is
 * left; a write to the status register clears them all.
 *
 * PUR in I11 (playback underrun) reads set while the codec has nothing
 * left to play: all it was given has been played (play_end), or it was
 * never given anything. The real chip sets it when its FIFO runs dry and
 * the DMA engine has stopped feeding it. Solaris's audiocs waits for it
 * after every stop of the playback DMA (apc_p_stop, eb2_p_stop: up to
 * 100000 reads of I11); without it each stop timed out, 0.1-0.3 s
 * apiece, and audioplay came back a second or more after its sound. The
 * bit is not kept once set: it follows the codec's state.
 */

#include "qemu/osdep.h"
#include "hw/audio/cs4231-codec.h"
#include "qapi/error.h"
#include "qemu/bswap.h"
#include "qemu/host-utils.h"
#include "qemu/timer.h"
#include "trace.h"

#define CS_MAXDREG  (CS4231_DREGS - 1)
#define CS_RAP(c)   ((c)->regs[CS4231_IAR] & CS_MAXDREG)
#define CS_VER      0xa0
#define CS_CDC_VER  0x8a
#define CS_DAC_MUTE 0x80
#define CS_MODE2    0x40
#define CS_ESI      11      /* error status and initialization */
#define CS_ESI_PUR  0x40    /* playback underrun (in CS_ESI) */
#define CS_LADC     0       /* left ADC input control */
#define CS_RADC     1       /* right ADC input control */
#define CS_ADC_SRC(v)  ((v) >> 6)   /* line, aux 1, microphone, mixed */
#define CS_ADC_MIC  2
#define CS_ADC_MIX  3       /* the post-mixed DAC output */
#define CS_IN_MUTE  0x80    /* mute of an analog input to the mixer */
#define CS_IN_GAIN  0x1f    /* +12 dB, then 1.5 dB steps down */
#define CS_IN_RESET 0x88    /* muted at 0 dB, the inputs' reset value */
#define CS_LBE      0x01    /* digital loopback on (in I13) */
#define CS_LBA(v)   ((v) >> 2)  /* its attenuation, 1.5 dB steps */
#define CS_ADC_MGE  0x20    /* the microphone's 20 dB gain */
#define CS_ADC_GAIN 0x0f    /* 1.5 dB steps */

static void cs_mix_restart(CS4231Codec *c);
static void cs_in_update(CS4231Codec *c);
static void cs_in_callback(void *opaque, int avail);
static void cs_mix_out(CS4231Codec *c, uint32_t room, int64_t now);

/* units a second: one sample of each channel, two for ADPCM */
static uint64_t cs_play_rate(CS4231Codec *c)
{
    return c->play_freq / (c->play_fmt == CS4231_FMT_ADPCM ? 2 : 1);
}

bool cs4231_codec_pen(CS4231Codec *c)
{
    return c->dregs[CS4231_ICONF] & CS4231_PEN;
}

bool cs4231_codec_cen(CS4231Codec *c)
{
    return c->dregs[CS4231_ICONF] & CS4231_CEN;
}

void cs4231_codec_play_irq(CS4231Codec *c)
{
    c->dregs[CS4231_IRQSTAT] |= CS4231_IRQ_PI;
    c->regs[CS4231_STATUS] |= CS4231_INT;
}

void cs4231_codec_capture_irq(CS4231Codec *c)
{
    c->dregs[CS4231_IRQSTAT] |= CS4231_IRQ_CI;
    c->regs[CS4231_STATUS] |= CS4231_INT;
}

void cs4231_codec_play_stopped(CS4231Codec *c, int64_t now)
{
    c->play_running = false;
    c->play_drain = now + CS4231_DRAIN_NS;
}

void cs4231_codec_play_run(CS4231Codec *c, bool run, int64_t now)
{
    if (run && !c->play_running) {
        /*
         * The codec goes on after what it still has to play. While it
         * still plays, what it is given next follows on without a gap,
         * however late the model takes it (at a DMA engine's TC timer or
         * an audio callback that the host ran late): the chip's DMA
         * engine fetches it before the codec gets there.
         */
        c->play_resumed = c->play_follows = c->play_end > now;
        c->play_start = MAX(now, c->play_end);
        c->play_end = c->play_start;
        c->play_units = 0;
    } else if (!run && c->play_running) {
        cs4231_codec_play_stopped(c, now);
    }
    c->play_running = run;
    if (c->voice) {
        audio_be_set_active_out(c->audio_be, c->voice,
                                run || now < c->play_drain || c->mix);
    }
}

/* G.711 decoders, after Sun's public domain g711.c */
static int16_t cs_ulaw(uint8_t u)
{
    int t;

    u = ~u;
    t = (((u & 0x0f) << 3) + 0x84) << ((u & 0x70) >> 4);
    return (u & 0x80) ? 0x84 - t : t - 0x84;
}

static int16_t cs_alaw(uint8_t a)
{
    int t, seg;

    a ^= 0x55;
    t = (a & 0x0f) << 4;
    seg = (a & 0x70) >> 4;
    if (seg == 0) {
        t += 8;
    } else {
        t = (t + 0x108) << (seg - 1);
    }
    return (a & 0x80) ? t : -t;
}

/*
 * Guest bytes per unit and host bytes per unit: a unit is one sample of
 * each channel, or two of them for 4-bit ADPCM. The host side is always
 * 16-bit signed.
 */
void cs4231_codec_play_units(CS4231Codec *c, uint32_t *in, uint32_t *out)
{
    uint32_t ch = c->play_channels;

    switch (c->play_fmt) {
    case CS4231_FMT_S16LE:
    case CS4231_FMT_S16BE:
        *in = 2 * ch;
        *out = 2 * ch;
        break;
    case CS4231_FMT_ADPCM:
        *in = ch;
        *out = 4 * ch;
        break;
    default:
        *in = ch;
        *out = 2 * ch;
        break;
    }
}

static void cs_convert(CS4231Codec *c, const uint8_t *in, int16_t *out,
                       uint32_t units)
{
    uint32_t i, n = units * c->play_channels;

    switch (c->play_fmt) {
    case CS4231_FMT_U8:
        for (i = 0; i < n; i++) {
            out[i] = (in[i] - 128) * 256;
        }
        break;
    case CS4231_FMT_ULAW:
        for (i = 0; i < n; i++) {
            out[i] = cs_ulaw(in[i]);
        }
        break;
    case CS4231_FMT_ALAW:
        for (i = 0; i < n; i++) {
            out[i] = cs_alaw(in[i]);
        }
        break;
    case CS4231_FMT_S16LE:
        for (i = 0; i < n; i++) {
            out[i] = lduw_le_p(in + 2 * i);
        }
        break;
    case CS4231_FMT_S16BE:
        for (i = 0; i < n; i++) {
            out[i] = lduw_be_p(in + 2 * i);
        }
        break;
    default:
        /* ADPCM and the reserved formats: silence at the right rate */
        memset(out, 0, units * 4 * c->play_channels);
        break;
    }
}

uint64_t cs4231_codec_play_budget(CS4231Codec *c, int64_t now)
{
    uint64_t rate, due;
    int64_t ahead;

    /*
     * The codec starts when it asks for its first samples: now. A codec
     * that resumed after running dry asked when the buffer was loaded,
     * and one that went on playing when it got to them.
     */
    if (c->play_units == 0 && now > c->play_start) {
        if (c->play_follows) {
            /*
             * Up to CS4231_LATE_NS: beyond that, the codec goes on from
             * now less that, so that the driver keeps the rest of the
             * next buffer's time to answer its TC. Making up for a whole
             * buffer would raise that TC at once, and a driver that loads
             * one buffer per TC would lose its second buffer for good.
             */
            trace_cs4231_play_late(now - c->play_start);
            if (now - c->play_start > CS4231_LATE_NS) {
                c->play_start = now - CS4231_LATE_NS;
                c->play_end = c->play_start;
            }
        } else if (!c->play_resumed) {
            c->play_start = now;
            c->play_end = now;
        }
    }
    /* up to 50 ms ahead of the codec, which may start in the future */
    rate = cs_play_rate(c);
    ahead = now - c->play_start + NANOSECONDS_PER_SECOND / 20;
    due = ahead > 0 ? muldiv64(ahead, rate, NANOSECONDS_PER_SECOND) : 0;
    return due > c->play_units ? due - c->play_units : 0;
}

int64_t cs4231_codec_play_resume(CS4231Codec *c, int64_t start,
                                 uint32_t len)
{
    uint32_t unit_in, unit_out;

    cs4231_codec_play_units(c, &unit_in, &unit_out);
    c->play_start = start;
    c->play_end = start;
    c->play_units = 0;
    c->play_resumed = true;
    c->play_follows = false;
    return c->play_start +
        muldiv64(len / unit_in, NANOSECONDS_PER_SECOND, cs_play_rate(c));
}

uint32_t cs4231_codec_play_room(CS4231Codec *c)
{
    uint32_t unit_in, unit_out;

    cs4231_codec_play_units(c, &unit_in, &unit_out);
    return (CS4231_FIFO - c->fifo_len) / unit_out;
}

void cs4231_codec_play_push(CS4231Codec *c, const uint8_t *in,
                            uint32_t units)
{
    uint32_t unit_in, unit_out;

    cs4231_codec_play_units(c, &unit_in, &unit_out);
    cs_convert(c, in, c->fifo + c->fifo_len / 2, units);
    c->fifo_len += units * unit_out;
    c->play_units += units;
    c->play_end = c->play_start +
        muldiv64(c->play_units, NANOSECONDS_PER_SECOND, cs_play_rate(c));
}

uint32_t cs4231_codec_play_ahead(CS4231Codec *c, int64_t now)
{
    uint32_t unit_in, unit_out;
    uint64_t ahead;

    if (c->play_end <= now) {
        return 0;
    }
    cs4231_codec_play_units(c, &unit_in, &unit_out);
    ahead = muldiv64(c->play_end - now, cs_play_rate(c),
                     NANOSECONDS_PER_SECOND);
    return MIN(ahead, c->fifo_len / unit_out);
}

/* Give the audiodev, which has room for room bytes, what the codec plays */
static void cs_play_out(CS4231Codec *c, uint32_t room, int64_t now)
{
    uint32_t unit_in, unit_out, units, len;

    cs4231_codec_play_units(c, &unit_in, &unit_out);
    units = c->fifo_len / unit_out - cs4231_codec_play_ahead(c, now);
    len = MIN(units, room / unit_out) * unit_out;
    if (len == 0) {
        return;
    }
    len = audio_be_write(c->audio_be, c->voice, c->fifo, len);
    len -= len % unit_out;
    c->fifo_len -= len;
    memmove(c->fifo, c->fifo + len / 2, c->fifo_len);
}

void cs4231_codec_play_drop(CS4231Codec *c, int64_t now)
{
    uint32_t unit_in, unit_out;

    cs4231_codec_play_units(c, &unit_in, &unit_out);
    c->fifo_len -= cs4231_codec_play_ahead(c, now) * unit_out;
    c->play_end = MIN(c->play_end, now);
}

/* The audiodev has room for avail bytes */
static void cs_audio_callback(void *opaque, int avail)
{
    CS4231Codec *c = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (c->play_running) {
        c->ops->play_feed(c->opaque, now);
    }
    if (c->mix) {
        cs_mix_out(c, MAX(avail, 0), now);
    } else {
        cs_play_out(c, MAX(avail, 0), now);
    }
    /* stopped: the voice is on only to play out the last samples */
    if (!c->play_running && now >= c->play_drain) {
        c->fifo_len = 0;
        if (!c->mix) {
            audio_be_set_active_out(c->audio_be, c->voice, false);
        }
    }
}

/* DAC attenuation is 1.5 dB a step; the mixer wants 0-255 */
static uint8_t cs_dac_level(uint8_t reg)
{
    uint32_t i, v = 255 << 8;

    if (reg & CS_DAC_MUTE) {
        return 0;
    }
    for (i = 0; i < (reg & 0x3f); i++) {
        v = v * 215 / 256;
    }
    return v >> 8;
}

static void cs_set_volume(CS4231Codec *c)
{
    uint8_t l = c->dregs[CS4231_LDAC], r = c->dregs[CS4231_RDAC];

    if (c->voice && c->mix) {
        /* the mixer applies the attenuation to the samples */
        audio_be_set_volume_out_lr(c->audio_be, c->voice, false, 255, 255);
    } else if (c->voice) {
        audio_be_set_volume_out_lr(c->audio_be, c->voice,
                                   (l & r & CS_DAC_MUTE) != 0,
                                   cs_dac_level(l), cs_dac_level(r));
    }
}

/* (Re)open the voice for the codec's playback format and rate */
static void cs_play_setup(CS4231Codec *c)
{
    static const int divide[8] = { 3072, 1536, 896, 768, 448, 384, 512, 2560 };
    uint8_t val = c->dregs[CS4231_PFMT];
    struct audsettings as;
    int fmt;

    as.freq = ((val & 1) ? 16934400 : 24576000) / divide[(val >> 1) & 7];
    as.nchannels = (val & 0x10) ? 2 : 1;
    as.fmt = AUDIO_FORMAT_S16;
    as.big_endian = HOST_BIG_ENDIAN;
    fmt = (val >> 5) & ((c->dregs[CS4231_MODE] & CS_MODE2) ? 7 : 3);
    if (fmt != c->play_fmt || as.nchannels != c->play_channels) {
        /* what the FIFO holds is in the old layout */
        c->fifo_len = 0;
    }
    if (c->mix && as.freq != c->play_freq) {
        /* the mixer's timeline starts again at the new rate */
        cs_mix_restart(c);
    }
    c->play_channels = as.nchannels;
    c->play_freq = as.freq;
    c->play_fmt = fmt;
    trace_cs4231_play_format(as.freq, as.nchannels, c->play_fmt);
    if (!c->audio_be) {
        return;
    }
    if (c->mix) {
        /* the mixer's output is stereo, whatever the DAC plays */
        as.nchannels = 2;
    }
    c->voice = audio_be_open_out(c->audio_be, c->voice, "cs4231", c,
                                 cs_audio_callback, &as);
    cs_set_volume(c);
    if (c->mix) {
        cs_in_update(c);
    }
}

/* G.711 encoders, after Sun's public domain g711.c */
static uint8_t cs_seg(int v, const int *end)
{
    uint8_t seg;

    for (seg = 0; seg < 8 && v > end[seg]; seg++) {
        /* find the segment */
    }
    return seg;
}

static uint8_t cs_enc_ulaw(int16_t pcm)
{
    static const int end[8] = {
        0x3f, 0x7f, 0xff, 0x1ff, 0x3ff, 0x7ff, 0xfff, 0x1fff
    };
    int v = pcm >> 2, mask;
    uint8_t seg;

    if (v < 0) {
        v = -v;
        mask = 0x7f;
    } else {
        mask = 0xff;
    }
    v = MIN(v, 8159) + 0x21;
    seg = cs_seg(v, end);
    if (seg >= 8) {
        return 0x7f ^ mask;
    }
    return ((seg << 4) | ((v >> (seg + 1)) & 0x0f)) ^ mask;
}

static uint8_t cs_enc_alaw(int16_t pcm)
{
    static const int end[8] = {
        0x1f, 0x3f, 0x7f, 0xff, 0x1ff, 0x3ff, 0x7ff, 0xfff
    };
    int v = pcm >> 3, mask;
    uint8_t seg, aval;

    if (v >= 0) {
        mask = 0xd5;
    } else {
        mask = 0x55;
        v = -v - 1;
    }
    seg = cs_seg(v, end);
    if (seg >= 8) {
        return 0x7f ^ mask;
    }
    aval = seg << 4;
    aval |= seg < 2 ? (v >> 1) & 0x0f : (v >> seg) & 0x0f;
    return aval ^ mask;
}

/* The capture format and channels: I28 in mode 2, else I8's */
static void cs_cap_format(CS4231Codec *c, int *fmt, int *channels)
{
    bool mode2 = c->dregs[CS4231_MODE] & CS_MODE2;
    uint8_t val = c->dregs[mode2 ? CS4231_CFMT : CS4231_PFMT];

    *fmt = (val >> 5) & (mode2 ? 7 : 3);
    *channels = (val & 0x10) ? 2 : 1;
}

/* The input gain in 1/256: 256 * 10^(1.5 * gain / 20) */
static const uint16_t cs_in_gain_q8[16] = {
    256, 304, 362, 430, 511, 607, 722, 858,
    1019, 1211, 1440, 1711, 2033, 2417, 2872, 3414,
};

static int32_t cs_in_factor(uint8_t adc)
{
    int32_t g = cs_in_gain_q8[adc & CS_ADC_GAIN];

    if (CS_ADC_SRC(adc) == CS_ADC_MIC && (adc & CS_ADC_MGE)) {
        g *= 10;
    }
    return g;
}

/* I0 and I1's gain on frames of recorded samples (mono: I0's) */
static void cs_in_gain(CS4231Codec *c, int channels, int16_t *pcm,
                       uint32_t frames)
{
    int32_t g[2] = {
        cs_in_factor(c->dregs[CS_LADC]), cs_in_factor(c->dregs[CS_RADC]),
    };
    uint32_t i, n = frames * channels;

    if (g[0] == 256 && g[1] == 256) {
        return;
    }
    for (i = 0; i < n; i++) {
        int32_t v = (int32_t)pcm[i] * g[i % channels] / 256;

        pcm[i] = MIN(MAX(v, INT16_MIN), INT16_MAX);
    }
}

static void cs_trace_input(CS4231Codec *c)
{
    static const char *const src[4] = { "line", "aux1", "mic", "mixed" };
    uint8_t l = c->dregs[CS_LADC], r = c->dregs[CS_RADC];

    trace_cs4231_capture_input(src[CS_ADC_SRC(l)], l & CS_ADC_GAIN,
                               CS_ADC_SRC(l) == CS_ADC_MIC &&
                               (l & CS_ADC_MGE) ? 20 : 0,
                               src[CS_ADC_SRC(r)], r & CS_ADC_GAIN,
                               CS_ADC_SRC(r) == CS_ADC_MIC &&
                               (r & CS_ADC_MGE) ? 20 : 0);
}

/* Encode frames of recorded samples into the capture format */
static uint32_t cs_cap_encode(int fmt, int channels, const int16_t *pcm,
                              uint8_t *out, uint32_t frames)
{
    uint32_t i, n = frames * channels;

    switch (fmt) {
    case CS4231_FMT_U8:
        for (i = 0; i < n; i++) {
            out[i] = (pcm[i] >> 8) + 128;
        }
        return n;
    case CS4231_FMT_ULAW:
        for (i = 0; i < n; i++) {
            out[i] = cs_enc_ulaw(pcm[i]);
        }
        return n;
    case CS4231_FMT_ALAW:
        for (i = 0; i < n; i++) {
            out[i] = cs_enc_alaw(pcm[i]);
        }
        return n;
    case CS4231_FMT_S16LE:
        for (i = 0; i < n; i++) {
            stw_le_p(out + 2 * i, pcm[i]);
        }
        return 2 * n;
    case CS4231_FMT_S16BE:
        for (i = 0; i < n; i++) {
            stw_be_p(out + 2 * i, pcm[i]);
        }
        return 2 * n;
    default:
        /* ADPCM and the reserved formats: a byte a channel per two frames */
        memset(out, 0, frames / 2 * channels);
        return frames / 2 * channels;
    }
}


/*
 * The output mixer; see the top. Gains are factors in 1/65536: an
 * attenuation of steps 1.5 dB steps from 0 dB, and the analog inputs'
 * gain, +12 dB less 1.5 dB a step.
 */
static uint32_t cs_att_q16(uint64_t v, unsigned steps)
{
    while (steps--) {
        v = v * 55142 >> 16;    /* 10^(-1.5 / 20) */
    }
    return v;
}

#define CS_Q16_0DB      65536
#define CS_Q16_12DB     260904  /* 10^(12 / 20) */

typedef struct CSMix {
    int src[2];             /* the ADC's source */
    int32_t adc[2];         /* the ADC's gain, in 1/256 */
    uint32_t lba;           /* the loopback's, 0 when off */
    uint32_t dac[2];        /* the DAC's, 0 when muted */
    uint32_t in[2];         /* AUX1 and LINE, each 0 when muted */
} CSMix;

static uint32_t cs_mixer_input(uint8_t reg)
{
    return reg & CS_IN_MUTE ? 0 :
           cs_att_q16(CS_Q16_12DB, reg & CS_IN_GAIN);
}

static void cs_mix_settings(CS4231Codec *c, CSMix *m)
{
    uint8_t lb = c->dregs[CS4231_LOOPBACK];
    int ch;

    for (ch = 0; ch < 2; ch++) {
        uint8_t adc = c->dregs[CS4231_LADC + ch];
        uint8_t dac = c->dregs[CS4231_LDAC + ch];

        m->src[ch] = CS_ADC_SRC(adc);
        m->adc[ch] = cs_in_factor(adc);
        m->dac[ch] = dac & CS_DAC_MUTE ? 0 :
                     cs_att_q16(CS_Q16_0DB, dac & 0x3f);
        m->in[ch] = cs_mixer_input(c->dregs[CS4231_LAUX1 + ch]) +
                    cs_mixer_input(c->dregs[CS4231_LLINE + ch]);
    }
    m->lba = lb & CS_LBE ? cs_att_q16(CS_Q16_0DB, CS_LBA(lb)) : 0;
}

static int16_t cs_clip(int64_t v)
{
    return MIN(MAX(v, INT16_MIN), INT16_MAX);
}

/*
 * Mix n stereo frames: the DAC's samples and the audiodev's input in,
 * the mixer's output and the ADC's samples out. The ADC takes the
 * mixed source from the mixer's previous frame.
 */
static void cs_mix_frames(CS4231Codec *c, const CSMix *m,
                          const int16_t *dac, const int16_t *in,
                          int16_t *out, int16_t *adc, uint32_t n)
{
    uint32_t i;
    int ch;

    for (i = 0; i < n; i++) {
        for (ch = 0; ch < 2; ch++) {
            int32_t a = m->src[ch] == CS_ADC_MIX ? c->mix_prev[ch] :
                        in[2 * i + ch];
            int16_t av = cs_clip((int64_t)a * m->adc[ch] / 256);
            int16_t d = cs_clip(dac[2 * i + ch] +
                                ((int64_t)av * m->lba >> 16));
            int64_t o = ((int64_t)d * m->dac[ch] >> 16) +
                        ((int64_t)in[2 * i + ch] * m->in[ch] >> 16);

            out[2 * i + ch] = c->mix_prev[ch] = cs_clip(o);
            adc[2 * i + ch] = av;
        }
    }
}

/*
 * The DAC's next n frames, the first of them due at `at`, in stereo:
 * what the FIFO has whose time has come by now, after silence until its
 * first sample's time, and silence after it.
 */
static void cs_mix_dac(CS4231Codec *c, int16_t *dac, uint32_t n,
                       int64_t at, int64_t now)
{
    uint32_t ch = c->play_channels, frames = c->fifo_len / (2 * ch);
    uint32_t ahead = 0, pad = 0, take, i;
    int64_t head;

    if (c->play_end > now) {
        ahead = MIN(muldiv64(c->play_end - now, c->play_freq,
                             NANOSECONDS_PER_SECOND), frames);
    }
    head = c->play_end - (int64_t)muldiv64(frames, NANOSECONDS_PER_SECOND,
                                           c->play_freq);
    if (frames && head > at) {
        pad = MIN(muldiv64(head - at, c->play_freq, NANOSECONDS_PER_SECOND),
                  n);
    }
    take = MIN(n - pad, frames - ahead);
    memset(dac, 0, pad * 4);
    for (i = 0; i < take; i++) {
        dac[2 * (pad + i)] = c->fifo[i * ch];
        dac[2 * (pad + i) + 1] = c->fifo[i * ch + ch - 1];
    }
    memset(dac + 2 * (pad + take), 0, (n - pad - take) * 4);
    c->fifo_len -= take * 2 * ch;
    memmove(c->fifo, c->fifo + take * ch, c->fifo_len);
}

/* Read from the input voice into in_ring until it holds want frames */
static void cs_in_fill(CS4231Codec *c, uint64_t want)
{
    want = MIN(want, CS4231_MIX_RING);
    while (c->voice_in && c->in_len < want) {
        size_t r = audio_be_read(c->audio_be, c->voice_in,
                                 c->in_ring + 2 * c->in_len,
                                 (want - c->in_len) * 4);
        if (r < 4) {
            break;
        }
        c->in_len += r / 4;
    }
}

/* The capture clock read n stereo frames: the mixer's input has them too */
static void cs_in_put(CS4231Codec *c, const int16_t *in, uint32_t n)
{
    if (c->in_len + n > CS4231_MIX_RING) {
        uint32_t drop = c->in_len + n - CS4231_MIX_RING;

        trace_cs4231_mix_input_drop(drop);
        c->in_len -= drop;
        memmove(c->in_ring, c->in_ring + 2 * drop, c->in_len * 4);
    }
    memcpy(c->in_ring + 2 * c->in_len, in, n * 4);
    c->in_len += n;
}

/* The input's next n frames, then silence for what it doesn't have */
static void cs_in_take(CS4231Codec *c, int16_t *in, uint32_t n)
{
    uint32_t got = MIN(n, c->in_len);

    memcpy(in, c->in_ring, got * 4);
    memset(in + 2 * got, 0, (n - got) * 4);
    c->in_len -= got;
    memmove(c->in_ring, c->in_ring + 2 * got, c->in_len * 4);
}

/* Keep the frames the ring holds ahead of the mixer under 50 ms */
static void cs_in_trim(CS4231Codec *c)
{
    uint32_t max = c->play_freq / 20, keep = c->play_freq / 40;

    if (c->in_len > max) {
        trace_cs4231_mix_input_drop(c->in_len - keep);
        memmove(c->in_ring, c->in_ring + 2 * (c->in_len - keep), keep * 4);
        c->in_len = keep;
    }
}

/* Drop the n oldest frames of the ADC's ring */
static void cs_adc_drop(CS4231Codec *c, uint32_t n)
{
    c->adc_len -= n;
    memmove(c->adc_ring, c->adc_ring + 2 * n, c->adc_len * 4);
}

/* The ADC's frames for the capture clock; the oldest go when it is full */
static void cs_adc_put(CS4231Codec *c, const int16_t *adc, uint32_t n)
{
    c->adc_at = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    if (c->adc_len + n > CS4231_MIX_RING) {
        cs_adc_drop(c, c->adc_len + n - CS4231_MIX_RING);
    }
    memcpy(c->adc_ring + 2 * c->adc_len, adc, n * 4);
    c->adc_len += n;
}

/* Give the audiodev, which has room for room bytes, what the mixer plays */
static void cs_mix_out(CS4231Codec *c, uint32_t room, int64_t now)
{
    int16_t dac[CS4231_MIX_CHUNK * 2], in[CS4231_MIX_CHUNK * 2];
    int16_t out[CS4231_MIX_CHUNK * 2], adc[CS4231_MIX_CHUNK * 2];
    uint64_t due, n;
    CSMix m;

    /* what was mixed but not taken goes first */
    if (c->pend_len) {
        size_t w = audio_be_write(c->audio_be, c->voice, c->pend,
                                  MIN(c->pend_len * 4, room)) / 4;

        c->pend_len -= w;
        memmove(c->pend, c->pend + 2 * w, c->pend_len * 4);
        room -= w * 4;
        if (c->pend_len) {
            return;
        }
    }
    if (now <= c->mix_start) {
        return;
    }
    due = muldiv64(now - c->mix_start, c->play_freq,
                   NANOSECONDS_PER_SECOND) - c->mix_frames;
    n = MIN(due, room / 4);
    if (due - n > c->play_freq) {
        /* a second behind: the backend took nothing; go on from now */
        c->mix_frames += due - n;
    }
    cs_mix_settings(c, &m);
    if (!c->cap_running || c->cap_mixed) {
        cs_in_fill(c, n);
    }
    while (n) {
        uint32_t k = MIN(n, CS4231_MIX_CHUNK);
        int64_t at = c->mix_start + muldiv64(c->mix_frames,
                                             NANOSECONDS_PER_SECOND,
                                             c->play_freq);
        size_t w;

        cs_mix_dac(c, dac, k, at, now);
        cs_in_take(c, in, k);
        cs_mix_frames(c, &m, dac, in, out, adc, k);
        if (c->cap_running && c->cap_mixed) {
            cs_adc_put(c, adc, k);
        }
        c->mix_frames += k;
        n -= k;
        w = audio_be_write(c->audio_be, c->voice, out, k * 4) / 4;
        if (w < k) {
            memcpy(c->pend, out + 2 * w, (k - w) * 4);
            c->pend_len = k - w;
            break;
        }
    }
    cs_in_trim(c);
}

/* The mixer's timeline starts now, with nothing mixed or read ahead */
static void cs_mix_restart(CS4231Codec *c)
{
    c->mix_start = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    c->mix_frames = 0;
    c->mix_prev[0] = c->mix_prev[1] = 0;
    c->in_len = 0;
    c->adc_len = 0;
    c->pend_len = 0;
}

/* The ADC of either channel takes the mixer's output */
static bool cs_adc_mixed(CS4231Codec *c)
{
    return CS_ADC_SRC(c->dregs[CS4231_LADC]) == CS_ADC_MIX ||
           CS_ADC_SRC(c->dregs[CS4231_RADC]) == CS_ADC_MIX;
}

/*
 * Capture takes the frames the mixer makes from now on while it records
 * the mixed output, and else reads the input voice
 */
static void cs_cap_source(CS4231Codec *c)
{
    bool mixed = c->mix && c->cap_running && cs_adc_mixed(c);

    if (mixed != c->cap_mixed) {
        c->cap_mixed = mixed;
        c->adc_len = 0;
        c->adc_at = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    }
}

/* The codec mixes its output itself while one of the paths is in use */
static bool cs_mix_wanted(CS4231Codec *c)
{
    uint8_t *d = c->dregs;

    if (!c->audio_be) {
        return false;
    }
    return (d[CS4231_LOOPBACK] & CS_LBE) ||
           !(d[CS4231_LAUX1] & d[CS4231_RAUX1] & CS_IN_MUTE) ||
           !(d[CS4231_LLINE] & d[CS4231_RLINE] & CS_IN_MUTE) ||
           (c->cap_running && cs_adc_mixed(c));
}

/*
 * The input voice: stereo for the mixer, or in capture's channels for the
 * capture clock, on while either needs it.
 */
static void cs_in_update(CS4231Codec *c)
{
    bool on = c->mix || c->cap_running;
    int fmt, channels = 2;
    uint32_t cfg;

    if (!c->mix) {
        cs_cap_format(c, &fmt, &channels);
    }
    cfg = channels | (uint32_t)c->play_freq << 8;
    if (on && c->audio_be && !c->in_failed &&
        (!c->voice_in || c->in_vcfg != cfg)) {
        struct audsettings as = {
            .freq = c->play_freq,
            .nchannels = channels,
            .fmt = AUDIO_FORMAT_S16,
            .big_endian = HOST_BIG_ENDIAN,
        };

        c->voice_in = audio_be_open_in(c->audio_be, c->voice_in,
                                       "cs4231.capture", c, cs_in_callback,
                                       &as);
        /* no input in this backend: don't ask again until a reset */
        c->in_failed = !c->voice_in;
        c->in_vcfg = cfg;
    }
    if (c->voice_in) {
        audio_be_set_active_in(c->audio_be, c->voice_in, on);
    }
}

static void cs_mix_update(CS4231Codec *c)
{
    bool want = cs_mix_wanted(c);
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (want == c->mix) {
        cs_cap_source(c);
        return;
    }
    trace_cs4231_mix(want);
    c->mix = want;
    cs_mix_restart(c);
    cs_cap_source(c);
    /* reopen the voice: stereo while mixing, else the DAC's channels */
    cs_play_setup(c);
    cs_in_update(c);
    if (c->voice) {
        audio_be_set_active_out(c->audio_be, c->voice,
                                c->play_running || now < c->play_drain ||
                                c->mix);
    }
}

/*
 * Capture of the mixed output: the frames the mixer has made since the
 * last tick, all of them, whatever time they are for. A mixer that the
 * backend holds back leaves no gap in the recording; only when it has
 * made nothing for a second (it stopped) does capture record silence, a
 * tick's worth a tick.
 */
static void cs_cap_record_mix(CS4231Codec *c, uint32_t due, int fmt,
                              int channels)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint32_t got = c->adc_len, total = got, done, i;
    int16_t pcm[512];

    if (!got && now - c->adc_at > NANOSECONDS_PER_SECOND) {
        total = due;
    }
    total = MIN(total, CS4231_CAP_BLOCK / (2 * channels));
    if (fmt == CS4231_FMT_ADPCM) {
        /* whole bytes: an odd frame waits for the next tick */
        total &= ~1U;
    }
    got = MIN(got, total);
    if (total > got) {
        trace_cs4231_capture_silence(got, total - got);
    }
    for (done = 0; done < total;) {
        uint32_t frames = MIN(total - done, ARRAY_SIZE(pcm) / 2);

        for (i = 0; i < frames; i++) {
            const int16_t *adc = c->adc_ring + 2 * (done + i);
            int16_t l = got ? adc[0] : 0, r = got ? adc[1] : 0;

            /* mono records the left ADC */
            if (channels == 2) {
                pcm[2 * i] = l;
                pcm[2 * i + 1] = r;
            } else {
                pcm[i] = l;
            }
        }
        assert(c->cap_len + frames * channels * 2 <= CS4231_CAP_BLOCK);
        c->cap_len += cs_cap_encode(fmt, channels, pcm,
                                    c->cap_block + c->cap_len, frames);
        done += frames;
    }
    cs_adc_drop(c, got);
}

/*
 * The capture clock: the samples of one tick, encoded into cap_block, from
 * the input voice (silence for what it lacks) or the mixer
 */
static void cs_cap_record(CS4231Codec *c)
{
    int16_t pcm[512];
    uint64_t due;
    int fmt, channels;

    cs_cap_format(c, &fmt, &channels);
    c->cap_ticks++;
    due = muldiv64(c->cap_ticks * CS4231_CAP_TICK_NS, c->play_freq,
                   NANOSECONDS_PER_SECOND) - c->cap_frames;
    c->cap_len = 0;
    c->cap_done = 0;
    if (c->cap_mixed) {
        c->cap_frames += due;
        cs_cap_record_mix(c, due, fmt, channels);
        return;
    }
    while (due) {
        /* the mixer's input voice is stereo */
        int vch = c->mix ? 2 : channels;
        uint32_t frames = MIN(due, ARRAY_SIZE(pcm) / vch);
        uint32_t frame = vch * 2, got = 0, i;

        if (fmt == CS4231_FMT_ADPCM) {
            /* whole bytes: an odd frame waits for the next tick */
            frames &= ~1U;
        }
        if (!frames) {
            break;
        }
        /* a read stops at the end of the backend's ring: read on */
        while (c->voice_in && got < frames) {
            size_t r = audio_be_read(c->audio_be, c->voice_in,
                                     (uint8_t *)pcm + got * frame,
                                     (frames - got) * frame);
            if (r < frame) {
                break;
            }
            got += r / frame;
        }
        if (got < frames) {
            trace_cs4231_capture_silence(got, frames - got);
            memset((uint8_t *)pcm + got * frame, 0, (frames - got) * frame);
        }
        if (c->mix) {
            cs_in_put(c, pcm, got);
        }
        if (channels < vch) {
            /* mono records the left ADC */
            for (i = 0; i < frames; i++) {
                pcm[i] = pcm[2 * i];
            }
        }
        cs_in_gain(c, channels, pcm, frames);
        assert(c->cap_len + frames * channels * 2 <= CS4231_CAP_BLOCK);
        c->cap_frames += frames;
        due -= frames;
        c->cap_len += cs_cap_encode(fmt, channels, pcm,
                                    c->cap_block + c->cap_len, frames);
    }
}

/*
 * The capture clock. Each tick records what the input has for it; the
 * DMA engine gets it in CS4231_CAP_STEPS parts over the tick, as the
 * codec's FIFO would fill, so a driver with buffers shorter than a tick
 * (Solaris 8 and 9: 1,096 bytes, 5.7 ms at 48 kHz) can load the next
 * one in time. The next tick comes CS4231_CAP_TICK_NS after this one
 * began, even when it began late (see the top).
 */
static void cs_cap_tick(void *opaque)
{
    CS4231Codec *c = opaque;
    int fmt, channels;
    uint32_t unit, upto;

    if (!c->cap_running) {
        return;
    }
    if (c->cap_step == 0) {
        c->cap_tick_at = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        cs_cap_record(c);
    }
    cs_cap_format(c, &fmt, &channels);
    unit = fmt == CS4231_FMT_ADPCM ? 1 :
           channels * (fmt == CS4231_FMT_S16LE || fmt == CS4231_FMT_S16BE ?
                       2 : 1);
    c->cap_step++;
    upto = c->cap_len * c->cap_step / CS4231_CAP_STEPS;
    upto -= upto % unit;
    if (c->cap_step == CS4231_CAP_STEPS) {
        upto = c->cap_len;
    }
    if (upto > c->cap_done) {
        uint32_t from = c->cap_done;

        c->cap_done = upto;
        c->ops->capture(c->opaque, c->cap_block + from, upto - from);
    }
    if (!c->cap_running) {
        return;
    }
    if (c->cap_step == CS4231_CAP_STEPS) {
        c->cap_step = 0;
    }
    timer_mod(c->cap_timer, c->cap_tick_at + (c->cap_step ?
              CS4231_CAP_TICK_NS * c->cap_step / CS4231_CAP_STEPS :
              CS4231_CAP_TICK_NS));
}

/* the capture clock pulls what the input voice has */
static void cs_in_callback(void *opaque, int avail)
{
}

void cs4231_codec_capture_run(CS4231Codec *c, bool on)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int fmt, channels;
    uint32_t cfg;

    if (!on) {
        if (c->cap_running) {
            c->cap_running = false;
            timer_del(c->cap_timer);
            cs_mix_update(c);
            cs_in_update(c);
        }
        return;
    }
    cs_cap_format(c, &fmt, &channels);
    cfg = fmt | channels << 4 | (uint32_t)c->play_freq << 8;
    if (!c->cap_running || c->in_cfg != cfg) {
        /* the clock starts now, also after a change of format or rate */
        if (c->in_cfg != cfg) {
            trace_cs4231_capture_format(c->play_freq, channels, fmt);
        }
        c->cap_running = true;
        c->cap_ticks = 0;
        c->cap_frames = 0;
        c->cap_step = 0;
        c->cap_len = 0;
        c->cap_done = 0;
        c->adc_len = 0;
        c->adc_at = now;
        timer_mod(c->cap_timer, now + CS4231_CAP_TICK_NS);
    }
    c->in_cfg = cfg;
    cs_mix_update(c);
    cs_in_update(c);
}

void cs4231_codec_reset(CS4231Codec *c)
{
    memset(c->regs, 0, sizeof(c->regs));
    memset(c->dregs, 0, sizeof(c->dregs));
    c->dregs[12] = CS_CDC_VER;
    c->dregs[25] = CS_VER;
    /* the mixer's analog inputs start muted */
    c->dregs[CS4231_LAUX1] = c->dregs[CS4231_RAUX1] = CS_IN_RESET;
    c->dregs[CS4231_LAUX2] = c->dregs[CS4231_RAUX2] = CS_IN_RESET;
    c->dregs[CS4231_LLINE] = c->dregs[CS4231_RLINE] = CS_IN_RESET;
    c->play_running = false;
    c->play_drain = 0;
    c->play_end = 0;
    c->fifo_len = 0;
    cs4231_codec_capture_run(c, false);
    cs_mix_update(c);
    c->in_failed = false;
    cs_play_setup(c);
}

uint32_t cs4231_codec_read(CS4231Codec *c, int reg)
{
    uint32_t ret;

    if (reg == CS4231_IDR) {
        ret = c->dregs[CS_RAP(c)];
        if (CS_RAP(c) == CS_ESI &&
            qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) >= c->play_end) {
            ret |= CS_ESI_PUR;
        }
        trace_cs4231_mem_readl_dreg(CS_RAP(c), ret);
    } else {
        ret = c->regs[reg];
        trace_cs4231_mem_readl_reg(reg, ret);
    }
    return ret;
}

void cs4231_codec_write(CS4231Codec *c, int reg, uint32_t val)
{
    int rap = CS_RAP(c);
    uint8_t old;

    trace_cs4231_mem_writel_reg(reg, c->regs[reg], val);
    switch (reg) {
    case CS4231_IDR:
        trace_cs4231_mem_writel_dreg(rap, c->dregs[rap], val);
        old = c->dregs[rap];
        switch (rap) {
        case CS_ESI:
        case 25: /* read only */
            return;
        case CS4231_MODE:
            val &= CS_MODE2;
            val |= CS_CDC_VER;
            c->dregs[rap] = val;
            cs_play_setup(c);
            break;
        case CS4231_LDAC:
        case CS4231_RDAC:
            c->dregs[rap] = val;
            cs_set_volume(c);
            break;
        case CS_LADC:
        case CS_RADC:
            c->dregs[rap] = val;
            if (val != old) {
                cs_trace_input(c);
            }
            cs_mix_update(c);
            break;
        case CS4231_LAUX1:
        case CS4231_RAUX1:
        case CS4231_LLINE:
        case CS4231_RLINE:
            c->dregs[rap] = val;
            if (val != old) {
                int l = rap & ~1;

                trace_cs4231_mixer_input(rap < CS4231_LLINE ? "aux1" : "line",
                                         c->dregs[l] & CS_IN_MUTE ? 1 : 0,
                                         c->dregs[l] & CS_IN_GAIN,
                                         c->dregs[l + 1] & CS_IN_MUTE ? 1 : 0,
                                         c->dregs[l + 1] & CS_IN_GAIN);
            }
            cs_mix_update(c);
            break;
        case CS4231_LOOPBACK:
            c->dregs[rap] = val;
            if (val != old) {
                trace_cs4231_loopback(val & CS_LBE, CS_LBA(val));
            }
            cs_mix_update(c);
            break;
        case CS4231_PFMT:
            c->dregs[rap] = val;
            cs_play_setup(c);
            break;
        case CS4231_IRQSTAT:
            /* 0s clear the flags; INT goes when none is left */
            c->dregs[CS4231_IRQSTAT] &= val;
            if (!(c->dregs[CS4231_IRQSTAT] & CS4231_IRQ_ALL)) {
                c->regs[CS4231_STATUS] &= ~CS4231_INT;
            }
            break;
        default:
            c->dregs[rap] = val;
            break;
        }
        c->ops->reg_written(c->opaque, rap, old);
        break;
    case CS4231_STATUS:
        /*
         * A write clears INT and PI, CI and TI in I24, as the datasheet
         * says; the other bits are read only
         */
        c->dregs[CS4231_IRQSTAT] &= ~CS4231_IRQ_ALL;
        c->regs[CS4231_STATUS] &= ~CS4231_INT;
        break;
    default:
        c->regs[reg] = val;
        break;
    }
}

/*
 * A state from before the codec had its mixer. The input registers were 0
 * after a reset then and did nothing; now 0 is an input that is on at 0 dB.
 * One that is still 0 was most likely never written: mute it, as a reset
 * does now, or loading the state would turn on the host's input and play
 * it. What the guest did write stays.
 */
void cs4231_codec_mute_old_inputs(CS4231Codec *c)
{
    static const uint8_t in[] = {
        CS4231_LAUX1, CS4231_RAUX1, CS4231_LAUX2, CS4231_RAUX2,
        CS4231_LLINE, CS4231_RLINE,
    };
    int i;

    for (i = 0; i < ARRAY_SIZE(in); i++) {
        if (!c->dregs[in[i]]) {
            c->dregs[in[i]] = CS_IN_RESET;
        }
    }
}

void cs4231_codec_post_load(CS4231Codec *c)
{
    uint32_t fifo_len = c->fifo_len;

    c->play_running = false;
    c->play_drain = 0;
    c->cap_running = false;
    c->cap_mixed = false;
    c->mix = false;
    /* it compares the layout with the defaults here and would empty it */
    cs_play_setup(c);
    c->fifo_len = fifo_len;
    if (fifo_len) {
        /* the codec still has these to play, also when the pipe is empty */
        c->play_drain = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                        CS4231_DRAIN_NS;
    }
    cs_mix_update(c);
}

void cs4231_codec_init(CS4231Codec *c, const CS4231CodecOps *ops,
                       void *opaque)
{
    c->ops = ops;
    c->opaque = opaque;
    c->cap_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, cs_cap_tick, c);
}

/* Also of an instance that was never realized (device-list-properties) */
void cs4231_codec_finalize(CS4231Codec *c)
{
    timer_free(c->cap_timer);
}

/*
 * Without an audiodev the codec takes the default backend. The codec is
 * on the board, so if there is none the machine still starts: the codec
 * keeps its registers and plays nothing.
 */
void cs4231_codec_realize(CS4231Codec *c)
{
    Error *err = NULL;

    if (!audio_be_check(&c->audio_be, &err)) {
        error_prepend(&err, "cs4231: no sound: ");
        warn_report_err(err);
        return;
    }
    cs_play_setup(c);
}
