// Music spectrum for players (user 2026-11-23 23:36: "MP3 播放請增加 EQ 長條").
// The music host calls xdos_audio_analyze() with every block of 16-bit PCM it queues
// (core 0). Every 512 mono samples, 32 log-spaced bands (50 Hz .. 14 kHz at 44.1 kHz)
// are measured with the Goertzel algorithm on a Hann window and smoothed (fast rise,
// slow fall). XAPPs read them with xdos_audio_spectrum() from any core.
#include <circle/timer.h>
#include <stdint.h>
#include <string.h>

namespace {
constexpr unsigned Window = 512;
constexpr unsigned Bands = 32;
float samples[Window];
unsigned filled;
float coeff[Bands];
float hann[Window];
bool ready;
volatile uint8_t level[Bands];
volatile unsigned lastUpdateUs;

// No libm in the kernel: a Taylor cosine (only at start) and a bit-level log2.
float Cos(float x)
{
    const float pi = 3.14159265f;
    while (x > pi) x -= 2 * pi;
    while (x < -pi) x += 2 * pi;
    const double x2 = double(x) * x;
    double term = 1, sum = 1;
    for (int n = 1; n <= 9; ++n) { term *= -x2 / ((2 * n - 1) * (2 * n)); sum += term; }
    return float(sum);
}
float Log2(float v)   // v > 0; error < 0.01
{
    uint32_t bits;
    memcpy(&bits, &v, 4);
    const int e = int((bits >> 23) & 255) - 127;
    bits = (bits & 0x007FFFFFu) | 0x3F800000u;
    float m;
    memcpy(&m, &bits, 4);   // 1 <= m < 2
    return e + (-0.34484843f * m + 2.02466578f) * m - 0.67487759f;
}

void Prepare()
{
    const float pi = 3.14159265f;
    for (unsigned i = 0; i < Window; ++i) hann[i] = 0.5f - 0.5f * Cos(2 * pi * i / (Window - 1));
    float hz = 50.0f;
    for (unsigned b = 0; b < Bands; ++b, hz *= 1.199344f) {   // (14000/50)^(1/31)
        coeff[b] = 2 * Cos(2 * pi * hz / 44100.0f);
    }
    ready = true;
}

void Analyze()
{
    for (unsigned b = 0; b < Bands; ++b) {
        float s1 = 0, s2 = 0;
        const float c = coeff[b];
        for (unsigned i = 0; i < Window; ++i) {
            const float s0 = samples[i] * hann[i] + c * s1 - s2;
            s2 = s1;
            s1 = s0;
        }
        const float power = s1 * s1 + s2 * s2 - c * s1 * s2;
        // dB over a -60 dB floor (full-scale sine ~ Window^2/16 power) -> 0..255.
        const float db = 3.0103f * (Log2(power + 1e-3f) - Log2(Window * Window / 16.0f));
        float v = (db + 60) * (255.0f / 60.0f);
        v = v < 0 ? 0 : v > 255 ? 255 : v;
        const unsigned old = level[b];
        const unsigned now = unsigned(v);
        level[b] = uint8_t(now > old ? now : (old * 7 + now) / 8);   // rise at once, fall slowly
    }
    lastUpdateUs = CTimer::GetClockTicks();
}
}

extern "C" void xdos_audio_analyze(const unsigned char *data, unsigned bytes, unsigned channels)
{
    if (!data || (channels != 1 && channels != 2)) return;
    if (!ready) Prepare();
    const int16_t *pcm = reinterpret_cast<const int16_t *>(data);
    const unsigned frames = bytes / (2 * channels);
    for (unsigned i = 0; i < frames; ++i) {
        const int sample = channels == 2 ? (pcm[2 * i] + pcm[2 * i + 1]) / 2 : pcm[i];
        samples[filled++] = sample / 32768.0f;
        if (filled == Window) { Analyze(); filled = 0; }
    }
}

// Copies `count` bars (0..255) resampled from the 32 bands; returns 1 while music
// is being queued, 0 when it stopped more than 0.3 s ago (bars then fall to 0).
extern "C" int xdos_audio_spectrum(unsigned char *out, int count)
{
    if (!out || count <= 0) return 0;
    const bool active = unsigned(CTimer::GetClockTicks() - lastUpdateUs) < 300000U && ready;
    for (int i = 0; i < count; ++i) {
        const unsigned b = unsigned(i) * Bands / unsigned(count);
        out[i] = active ? level[b] : 0;
    }
    if (!active) for (unsigned b = 0; b < Bands; ++b) level[b] = 0;
    return active ? 1 : 0;
}
