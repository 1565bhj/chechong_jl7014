#include "chengchong_residual_echo.h"
#include "chengchong_residual_calibration.h"
#include <math.h>
#include <string.h>

enum { FRAME = 512, BINS = FRAME / 2 + 1, BANDS = 6 };
_Static_assert(sizeof(short) == 2 && CC_RESIDUAL_DELAY + CC_RESIDUAL_HOP == FRAME,
               "residual filter PCM format or frame layout changed");

/* ceil(frequency / 31.25 Hz) for the six [150, 4000) Hz speech bands. */
static const unsigned char band_edge[BANDS + 1] = {5, 12, 20, 32, 48, 80, 128};

struct residual_state {
    short mic[FRAME], ref[FRAME];
    float real[FRAME], imag[FRAME], overlap[FRAME];
    float window[FRAME], cosine[FRAME / 2];
    unsigned short reversed[FRAME];
    /* Two permanent zero bins on either side implement zero-padded convolution. */
    float mic_history[BINS + 4], ref_history[BINS + 4];
    float observed[BINS], tail[BINS], noise[BANDS], support[BANDS];
    float broad_noise, protection, phrase;
    unsigned strong_hops, phrase_age;
};

static float maximum(float a, float b)
{
    return a > b ? a : b;
}

static float clip01(float x)
{
    return x < 0 ? 0 : x > 1 ? 1 : x;
}

unsigned cc_residual_bytes(void)
{
    return sizeof(struct residual_state);
}

void cc_residual_init(void *state)
{
    struct residual_state *s = state;
    memset(s, 0, sizeof(*s));
    s->phrase_age = 140;
    /* sqrt(periodic Hann) is sin(pi*n/N). The same table supplies FFT sines. */
    for (unsigned n = 1; n <= FRAME / 2; n++) {
        float w = sinf(3.14159265358979323846f * n / FRAME);
        s->window[n] = s->window[FRAME - n] = w;
    }
    for (unsigned n = 0; n < FRAME / 2; n++) {
        int delta = FRAME / 2 - (int)(2 * n);
        s->cosine[n] = delta < 0 ? -s->window[-delta] : s->window[delta];
    }
    for (unsigned n = 1; n < FRAME; n++) {
        s->reversed[n] = (s->reversed[n >> 1] >> 1) | ((n & 1) * (FRAME / 2));
    }
    s->broad_noise = 1;
    for (unsigned b = 0; b < BANDS; b++) {
        float floor = 0;
        for (unsigned k = band_edge[b]; k < band_edge[b + 1]; k++) {
            floor += cc_mic_floor[k];
        }
        s->noise[b] = 2 * floor + 1;
        s->broad_noise += 2 * floor;
    }
}

/* In-place radix-2 FFT. Both directions are unnormalized. */
static void fft(struct residual_state *s, int inverse)
{
    for (unsigned i = 0; i < FRAME; i++) {
        unsigned j = s->reversed[i];
        if (i < j) {
            float r = s->real[i], im = s->imag[i];
            s->real[i] = s->real[j];
            s->imag[i] = s->imag[j];
            s->real[j] = r;
            s->imag[j] = im;
        }
    }
    for (unsigned half = 1; half < FRAME; half *= 2) {
        unsigned span = half * 2, step = FRAME / span;
        for (unsigned offset = 0; offset < half; offset++) {
            unsigned k = offset * step;
            float wr = s->cosine[k], wi = s->window[k * 2];
            if (!inverse) {
                wi = -wi;
            }
            for (unsigned i = offset; i < FRAME; i += span) {
                unsigned j = i + half;
                float re = wr * s->real[j] - wi * s->imag[j];
                float im = wi * s->real[j] + wr * s->imag[j];
                s->real[j] = s->real[i] - re;
                s->imag[j] = s->imag[i] - im;
                s->real[i] += re;
                s->imag[i] += im;
            }
        }
    }
}

static void append_hop(short *history, const short *input)
{
    memmove(history, history + CC_RESIDUAL_HOP, CC_RESIDUAL_DELAY * sizeof(short));
    if (input) {
        memcpy(history + CC_RESIDUAL_DELAY, input, CC_RESIDUAL_HOP * sizeof(short));
    } else {
        memset(history + CC_RESIDUAL_DELAY, 0, CC_RESIDUAL_HOP * sizeof(short));
    }
}

static float smooth_bins(const float *x)
{
    return (x[0] + 2 * x[1] + 3 * x[2] + 2 * x[3] + x[4]) * (1.0f / 9);
}

static void analyze(struct residual_state *s)
{
    for (unsigned i = 0; i < FRAME; i++) {
        s->real[i] = s->mic[i] * s->window[i];
        s->imag[i] = s->ref[i] * s->window[i];
    }
    fft(s, 0);
    /* Pack the two real inputs into one complex FFT. Recover both positive
     * half-spectra using Z[k] and conj(Z[-k]), saving the MIC for reconstruction. */
    for (unsigned k = 0; k < BINS; k++) {
        unsigned opposite = (FRAME - k) % FRAME;
        float ar = 0.5f * (s->real[k] + s->real[opposite]);
        float ai = 0.5f * (s->imag[k] - s->imag[opposite]);
        float br = 0.5f * (s->imag[k] + s->imag[opposite]);
        float bi = 0.5f * (s->real[opposite] - s->real[k]);
        s->real[k] = ar;
        s->imag[k] = ai;
        s->mic_history[k + 2] = 0.65f * s->mic_history[k + 2] + 0.35f * (ar * ar + ai * ai);
        s->ref_history[k + 2] = 0.65f * s->ref_history[k + 2] + 0.35f * (br * br + bi * bi);
    }
    for (unsigned k = 0; k < BINS; k++) {
        s->observed[k] = smooth_bins(s->mic_history + k);
        float ref = maximum(0, smooth_bins(s->ref_history + k) - cc_ref_floor[k]);
        s->tail[k] = maximum(0.95f * s->tail[k], ref * cc_echo_ratio[k]);
    }
}

/* Clip the log-domain evidence before calling libm. Input ratios outside the
 * interpolation interval already select an endpoint of the Python expression. */
static float broad_evidence(float ratio)
{
    if (ratio <= 1) {
        return 0;
    }
    if (ratio >= 3.98107171f) { /* +6 dB */
        return 1;
    }
    return (10.0f / 6) * log10f(ratio);
}

static float band_evidence(float ratio)
{
    if (ratio <= 0.794328235f) { /* -1 dB */
        return 0;
    }
    if (ratio >= 1.99526231f) { /* +3 dB */
        return 1;
    }
    return (10 * log10f(ratio) + 1) * 0.25f;
}

static float update_protection(struct residual_state *s)
{
    float broad_echo = 0, broad_observed = 0;
    for (unsigned b = 0; b < BANDS; b++) {
        float echo = 0, observed = 0;
        for (unsigned k = band_edge[b]; k < band_edge[b + 1]; k++) {
            echo += s->tail[k];
            observed += s->observed[k];
        }
        broad_echo += echo;
        broad_observed += observed;
        float support = band_evidence(observed / (echo + s->noise[b]));
        s->support[b] = maximum(support, 0.86f * s->support[b]);
    }
    float broad = broad_evidence(broad_observed / (broad_echo + s->broad_noise));
    s->protection = maximum(broad, 0.96f * s->protection);
    if (broad < 1) {
        s->strong_hops = 0;
    } else if (s->strong_hops < 3) {
        s->strong_hops++;
    }
    if (s->strong_hops == 3) {
        s->phrase_age = 0;
    } else if (s->phrase_age < 140) {
        s->phrase_age++;
    }
    /* Hold for 125 hops (1 s); release over the next 15 (120 ms). */
    float target = clip01((140 - (int)s->phrase_age) * (1.0f / 15));
    s->phrase = s->phrase + 0.25f < target ? s->phrase + 0.25f : target;
    return 1 - clip01(broad_echo / s->broad_noise) * (1 - s->protection);
}

void cc_residual_process(void *state, const short *aec, const short *pg8, short *out)
{
    struct residual_state *s = state;
    append_hop(s->mic, aec);
    append_hop(s->ref, pg8);
    analyze(s);
    float gate = update_protection(s);
    unsigned band = 0;
    for (unsigned k = 0; k < BINS; k++) {
        float ratio = s->tail[k] / maximum(s->observed[k], 1);
        float spectral = maximum(0.001f, 1 - 8 * ratio);
        float gain = 0.001f + (spectral - 0.001f) * gate;
        gain *= gain;
        if (k >= band_edge[0] && k < band_edge[BANDS]) {
            if (k == band_edge[band + 1]) {
                band++;
            }
            float clean = maximum(0, 1 - 2 * ratio);
            gain += s->phrase * s->support[band] * maximum(0, clean * clean - gain);
        }
        s->real[k] *= gain;
        s->imag[k] *= gain;
        if (k > 0 && k < FRAME / 2) {
            s->real[FRAME - k] = s->real[k];
            s->imag[FRAME - k] = -s->imag[k];
        }
    }
    fft(s, 1);
    /* Four overlapping periodic Hann windows sum to two at every retained
     * sample. Discarding the first three hops removes the startup boundary. */
    for (unsigned i = 0; i < FRAME; i++) {
        s->overlap[i] += s->real[i] * s->window[i] * (0.5f / FRAME);
    }
    for (unsigned i = 0; i < CC_RESIDUAL_HOP; i++) {
        float sample = s->overlap[i];
        out[i] = sample >= 32767 ? 32767 : sample <= -32768 ? -32768 : (short)lrintf(sample);
    }
    memmove(s->overlap, s->overlap + CC_RESIDUAL_HOP, CC_RESIDUAL_DELAY * sizeof(float));
    memset(s->overlap + CC_RESIDUAL_DELAY, 0, CC_RESIDUAL_HOP * sizeof(float));
}
