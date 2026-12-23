// Closed-loop feedback simulation: mic -> suppressor -> speaker -> room IR -> mic
#include "../dsp/FeedbackSuppressor.h"
#include <cstdio>
#include <random>
#include <string>
#include <cstring>

static const double FS = 48000.0;

struct Room
{
    std::vector<float> h;
    int D = 240; // 5 ms acoustic + I/O delay
    explicit Room (unsigned seed, int len = 3072)
    {
        std::mt19937 rng (seed);
        std::normal_distribution<float> nd (0.f, 1.f);
        h.assign ((size_t) len, 0.f);
        h[0] = 1.0f;
        for (int r = 0; r < 6; ++r) h[(size_t) (20 + rng() % 600)] += 0.6f * nd (rng);
        for (int i = 1; i < len; ++i) h[(size_t) i] += 0.35f * nd (rng) * std::exp (-(float) i / (0.025f * (float) FS));

        // speaker + mic coloration: a few broad resonances and band limits, so that
        // (as in real rooms) a handful of frequencies dominate the loop response
        std::uniform_real_distribution<float> u (0.f, 1.f);
        auto apply = [&] (fbs::Biquad bq) { for (auto& v : h) v = bq.process (v, 0); };
        for (int r = 0; r < 3; ++r)
        {
            fbs::Biquad bq; bq.setPeak (FS, 200.0 * std::pow (2.0, 6.0 * u (rng)), 2.0 + 2.0 * u (rng), 4.0 + 4.0 * u (rng));
            apply (bq);
        }
        { fbs::Biquad hp; double w = 2 * M_PI * 100 / FS, al = std::sin (w) / (2 * 0.707), c = std::cos (w), a0 = 1 + al;
          hp.b0 = (1 + c) / 2 / a0; hp.b1 = -(1 + c) / a0; hp.b2 = (1 + c) / 2 / a0; hp.a1 = -2 * c / a0; hp.a2 = (1 - al) / a0; apply (hp); }
        { fbs::Biquad lp; double w = 2 * M_PI * 9000 / FS, al = std::sin (w) / (2 * 0.707), c = std::cos (w), a0 = 1 + al;
          lp.b0 = (1 - c) / 2 / a0; lp.b1 = (1 - c) / a0; lp.b2 = (1 - c) / 2 / a0; lp.a1 = -2 * c / a0; lp.a2 = (1 - al) / a0; apply (lp); }
    }
    // how many separate loop-response peaks lie within `db` of the maximum
    int peaksWithin (double db) const
    {
        std::vector<double> m;
        for (double f = 80; f < 16000; f *= 1.0004)
        {
            double re = 0, im = 0, w = 2 * M_PI * f / FS;
            for (size_t i = 0; i < h.size(); ++i) { re += h[i] * std::cos (w * (double) i); im -= h[i] * std::sin (w * (double) i); }
            m.push_back (std::sqrt (re * re + im * im));
        }
        const double mx = *std::max_element (m.begin(), m.end()), th = mx * std::pow (10.0, -db / 20.0);
        int c = 0;
        for (size_t i = 1; i + 1 < m.size(); ++i) if (m[i] > th && m[i] > m[i - 1] && m[i] >= m[i + 1]) ++c;
        return c;
    }
    // max |H(f)| on a fine grid (for the critical loop gain)
    double maxMag() const
    {
        double best = 0;
        for (double f = 80; f < 16000; f *= 1.0005)
        {
            double re = 0, im = 0, w = 2 * M_PI * f / FS;
            for (size_t i = 0; i < h.size(); ++i) { re += h[i] * std::cos (w * (double) (i + (size_t) D)); im -= h[i] * std::sin (w * (double) (i + (size_t) D)); }
            best = std::max (best, std::sqrt (re * re + im * im));
        }
        return best;
    }
};

// speech-like source: gliding harmonic voice with syllables + breath noise
static std::vector<float> makeVoice (double sec, unsigned seed, bool music)
{
    std::mt19937 rng (seed);
    std::uniform_real_distribution<float> u (0.f, 1.f);
    std::normal_distribution<float> nd (0.f, 1.f);
    const int n = (int) (sec * FS);
    std::vector<float> x ((size_t) n);
    double ph = 0, f0 = 140, target = 140, env = 0;
    int syl = 0;
    double vibPh = 0;
    for (int i = 0; i < n; ++i)
    {
        if (--syl <= 0)
        {
            syl = (int) ((music ? 0.6 + 0.8 * u (rng) : 0.12 + 0.25 * u (rng)) * FS);
            target = music ? 220.0 * std::pow (2.0, std::floor (u (rng) * 12) / 12.0) : 100 + 150 * u (rng);
        }
        f0 += (target - f0) * (music ? 0.01 : 0.0005);
        vibPh += 2 * M_PI * 5.5 / FS;
        const double f = f0 * (1.0 + (music ? 0.012 : 0.0) * std::sin (vibPh));
        const double sylPos = 1.0 - (double) syl / (music ? 0.9 * FS : 0.25 * FS);
        const double gate = music ? 1.0 : (std::sin (M_PI * std::clamp (sylPos, 0.0, 1.0)) > 0.15 ? 1.0 : 0.0);
        env += (gate - env) * 0.002;
        ph += 2 * M_PI * f / FS;
        double s = 0;
        for (int h = 1; h <= 20; ++h) s += std::sin (h * ph) / h * (h < 4 ? 1.0 : 0.6);
        x[(size_t) i] = (float) (0.08 * env * s + 0.004 * nd (rng));
    }
    return x;
}

struct Result { double outRmsLast, peakDb; int notches; double maxDepth; int cuts; double howlSec; };

static Result run (const Room& room, double G, const std::vector<float>& src, bool useSup, fbs::Params p, bool verbose = false, const char* wavName = nullptr)
{
    fbs::FeedbackSuppressor sup;
    sup.prepare (FS, 1);
    sup.setParams (p);

    const int n = (int) src.size(), B = 64;
    const int L = (int) room.h.size(), D = room.D;
    std::vector<float> out ((size_t) n, 0.f), spk ((size_t) n, 0.f), blk ((size_t) B);
    double lastE = 0; int lastCnt = 0; float pk = 0;
    double winE = 0; int winN = 0; double howlSec = 0;
    const double srcRms = [&] { double e = 0; for (float v : src) e += v * v; return std::sqrt (e / src.size()) + 1e-6; }();

    for (int s0 = 0; s0 < n; s0 += B)
    {
        const int len = std::min (B, n - s0);
        for (int i = 0; i < len; ++i)
        {
            const int t = s0 + i;
            double fb = 0;
            const int kmax = std::min (L, t - D + 1);
            for (int k = 0; k < kmax; ++k) fb += room.h[(size_t) k] * spk[(size_t) (t - D - k)];
            blk[(size_t) i] = src[(size_t) t] + (float) (G * fb);
        }
        if (useSup) sup.process (blk.data(), nullptr, len);
        for (int i = 0; i < len; ++i)
        {
            const int t = s0 + i;
            out[(size_t) t] = blk[(size_t) i];
            spk[(size_t) t] = std::tanh (blk[(size_t) i]);   // amp clipping keeps the loop finite
            winE += (double) spk[(size_t) t] * spk[(size_t) t];
            if (++winN == (int) (0.05 * FS)) { if (std::sqrt (winE / winN) > 3.0 * srcRms) howlSec += 0.05; winE = 0; winN = 0; }
            if (t > n - (int) (3 * FS)) { lastE += (double) spk[(size_t) t] * spk[(size_t) t]; ++lastCnt; pk = std::max (pk, std::abs (spk[(size_t) t])); }
        }
        if (verbose && (s0 / B) % (int) (FS / B) == 0)
        {
            fbs::NotchInfo ni[32]; int c = sup.getNotches (ni, 32);
            std::printf ("  t=%5.1fs notches=%d :", s0 / FS, c);
            for (int i = 0; i < c; ++i) std::printf (" %.0fHz/-%.0f", ni[i].freq, ni[i].depth);
            std::printf ("\n");
        }
    }

    if (wavName)
    {
        FILE* f = std::fopen (wavName, "wb");
        auto w32 = [&] (uint32_t v) { std::fwrite (&v, 4, 1, f); };
        auto w16 = [&] (uint16_t v) { std::fwrite (&v, 2, 1, f); };
        std::fwrite ("RIFF", 1, 4, f); w32 (36 + (uint32_t) n * 2); std::fwrite ("WAVEfmt ", 1, 8, f);
        w32 (16); w16 (1); w16 (1); w32 ((uint32_t) FS); w32 ((uint32_t) FS * 2); w16 (2); w16 (16);
        std::fwrite ("data", 1, 4, f); w32 ((uint32_t) n * 2);
        for (int i = 0; i < n; ++i) { int16_t v = (int16_t) std::lround (std::clamp (spk[(size_t) i] * 0.7f, -1.f, 1.f) * 32767); std::fwrite (&v, 2, 1, f); }
        std::fclose (f);
    }

    fbs::NotchInfo ni[32]; int c = sup.getNotches (ni, 32);
    double md = 0; for (int i = 0; i < c; ++i) md = std::max (md, (double) ni[i].depth);
    return { std::sqrt (lastE / std::max (1, lastCnt)), 20 * std::log10 (pk + 1e-9), c, md, sup.totalCuts, howlSec };
}

#ifndef SIM_NO_MAIN
int main (int argc, char** argv)
{
    fbs::Params p;
    const bool wav = argc > 1 && std::strcmp (argv[1], "wav") == 0;
    const auto voice = makeVoice (12.0, 7, false);
    const double srcRms = [&] { double e = 0; for (float v : voice) e += v * v; return std::sqrt (e / voice.size()); }();
    std::printf ("source rms %.4f (%.1f dBFS)\n", srcRms, 20 * std::log10 (srcRms));

    for (unsigned seed : { 1u, 2u, 3u })
    {
        Room room (seed);
        const double Gc = 1.0 / room.maxMag();
        std::printf ("\nroom %u: critical loop gain %.4f, loop peaks within 3/6/9 dB of max: %d/%d/%d\n", seed, Gc, room.peaksWithin (3), room.peaksWithin (6), room.peaksWithin (9));
        for (double extraDb : { 0.0, 3.0, 6.0, 9.0 })
        {
            const double G = Gc * std::pow (10.0, extraDb / 20.0);
            auto a = run (room, G, voice, false, p);
            auto b = run (room, G, voice, true, p);
            std::printf ("  gain %+5.1f dB | OFF: howling %4.1f s of %.0f | ON: howling %4.2f s, last-3s rms %.3f (src %.3f), notches %2d, deepest -%.0f dB\n",
                         extraDb, a.howlSec, voice.size() / FS, b.howlSec, b.outRmsLast, srcRms, b.notches, b.maxDepth);
        }
    }

    if (argc > 1 && std::strcmp (argv[1], "quick") == 0) return 0;
    std::printf ("\nverbose run, room 1, +6 dB over critical:\n");
    { Room room (1); run (room, 1.0 / room.maxMag() * std::pow (10.0, 6.0 / 20.0), voice, true, p, true, wav ? "on.wav" : nullptr);
      if (wav) run (room, 1.0 / room.maxMag() * std::pow (10.0, 6.0 / 20.0), voice, false, p, false, "off.wav"); }

    // false positives: no feedback at all
    std::printf ("\nfalse-positive check (no feedback loop):\n");
    Room silent (1);
    for (bool music : { false, true })
    {
        auto src = makeVoice (60.0, 11, music);
        auto r = run (silent, 0.0, src, true, p);
        std::printf ("  %s 60 s: cut events %d, notches left %d, deepest -%.0f dB\n", music ? "music (sustained notes, vibrato)" : "speech", r.cuts, r.notches, r.maxDepth);
    }
    return 0;
}
#endif
