// FeedbackSuppressor.h
// Real-time adaptive feedback (howl) suppressor core.
// - Zero added latency: audio path is a bank of IIR notch (peaking) filters.
// - Detection runs on the post-notch signal with an STFT and tracks narrow,
//   frequency-stable, non-decaying peaks that stand far above their spectral
//   neighbourhood (PNPR). Harmonic peak groups (voice / instruments) are rejected.
// - No external dependencies, so the same code runs in the JUCE plugin and in tests.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>
#ifdef FBS_DEBUG
#include <cstdio>
#endif

namespace fbs
{

static constexpr double kPi = 3.14159265358979323846;

struct Params
{
    float thresholdDb   = 14.0f;   // how far a peak must stand above its neighbours (lower = more sensitive)
    float maxDepthDb    = 18.0f;   // deepest cut a single notch may reach
    float q             = 40.0f;   // notch Q (40 ~ 1/28 octave)
    int   maxNotches    = 12;      // notch filters available
    float detectMs      = 150.0f;  // how long a peak must persist before the first cut
    float releaseSec    = 60.0f;   // time before an unused notch starts to recover (>= 120 means hold forever)
    float minLevelDb    = -50.0f;  // ignore peaks quieter than this (dBFS)
    float minFreqHz     = 80.0f;
    float maxFreqHz     = 16000.0f;
    bool  freeze        = false;   // stop learning; keep current notches, no release
};

static constexpr int kMaxNotches = 24;

struct NotchInfo
{
    float freq  = 0.0f;
    float depth = 0.0f;   // current cut in dB (positive number)
};

// ---------------------------------------------------------------- small radix-2 FFT
class FFT
{
public:
    void prepare (int order)
    {
        n = 1 << order;
        tw.resize ((size_t) n / 2);
        for (int i = 0; i < n / 2; ++i)
            tw[(size_t) i] = std::polar (1.0f, -2.0f * (float) kPi * (float) i / (float) n);
        rev.resize ((size_t) n);
        for (int i = 0; i < n; ++i)
        {
            int r = 0;
            for (int b = 0; b < order; ++b)
                if (i & (1 << b)) r |= 1 << (order - 1 - b);
            rev[(size_t) i] = r;
        }
    }

    void perform (std::vector<std::complex<float>>& d) const
    {
        for (int i = 0; i < n; ++i)
            if (i < rev[(size_t) i]) std::swap (d[(size_t) i], d[(size_t) rev[(size_t) i]]);

        for (int len = 2; len <= n; len <<= 1)
        {
            const int half = len / 2, step = n / len;
            for (int i = 0; i < n; i += len)
                for (int j = 0; j < half; ++j)
                {
                    auto t = d[(size_t) (i + j + half)] * tw[(size_t) (j * step)];
                    auto u = d[(size_t) (i + j)];
                    d[(size_t) (i + j)]        = u + t;
                    d[(size_t) (i + j + half)] = u - t;
                }
        }
    }

    int size() const { return n; }

private:
    int n = 0;
    std::vector<std::complex<float>> tw;
    std::vector<int> rev;
};

// ---------------------------------------------------------------- biquad (TDF-II, double state)
struct Biquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    double z1[2] = { 0, 0 }, z2[2] = { 0, 0 };

    void setPeak (double fs, double f, double q, double gainDb)
    {
        const double A  = std::pow (10.0, gainDb / 40.0);
        const double w0 = 2.0 * kPi * f / fs;
        const double al = std::sin (w0) / (2.0 * q);
        const double c  = std::cos (w0);
        const double a0 = 1.0 + al / A;
        b0 = (1.0 + al * A) / a0;
        b1 = (-2.0 * c) / a0;
        b2 = (1.0 - al * A) / a0;
        a1 = (-2.0 * c) / a0;
        a2 = (1.0 - al / A) / a0;
    }

    inline float process (float x, int ch)
    {
        const double y = b0 * x + z1[ch];
        z1[ch] = b1 * x - a1 * y + z2[ch];
        z2[ch] = b2 * x - a2 * y;
        return (float) y;
    }

    void reset() { z1[0] = z1[1] = z2[0] = z2[1] = 0; }
};

// ---------------------------------------------------------------- the suppressor
class FeedbackSuppressor
{
public:
    void prepare (double sampleRate, int numChannels)
    {
        fs = sampleRate;
        channels = std::clamp (numChannels, 1, 2);

        // ~85 ms analysis window, ~21 ms hop at 48 kHz (scaled for other rates)
        order = fs > 70000.0 ? 13 : 12;
        fft.prepare (order);
        N   = fft.size();
        hop = N / 4;

        window.resize ((size_t) N);
        for (int i = 0; i < N; ++i)
            window[(size_t) i] = 0.5f - 0.5f * std::cos (2.0f * (float) kPi * (float) i / (float) N);

        ring.assign ((size_t) N, 0.0f);
        ringPos = 0;
        hopCounter = 0;
        buf.assign ((size_t) N, {});
        mag.assign ((size_t) N / 2 + 1, -200.0f);
        tracks.clear();
        reset();
    }

    void setParams (const Params& p) { params = p; }

    void reset()
    {
        for (auto& n : notches) n = Notch{};
        for (auto& s : published) { s.freq.store (0.0f); s.depth.store (0.0f); }
        tracks.clear();
        timeSec = 0.0;
    }

    // In-place processing. ch1 may be nullptr for mono.
    void process (float* ch0, float* ch1, int numSamples)
    {
        int pos = 0;
        while (pos < numSamples)
        {
            const int n = std::min (kSubBlock, numSamples - pos);
            updateNotches ((double) n / fs);

            for (auto& nt : notches)
            {
                if (! nt.active) continue;
                for (int i = 0; i < n; ++i) ch0[pos + i] = nt.filter.process (ch0[pos + i], 0);
                if (ch1 != nullptr)
                    for (int i = 0; i < n; ++i) ch1[pos + i] = nt.filter.process (ch1[pos + i], 1);
            }

            for (int i = 0; i < n; ++i)
            {
                const float s = ch1 != nullptr ? 0.5f * (ch0[pos + i] + ch1[pos + i]) : ch0[pos + i];
                ring[(size_t) ringPos] = s;
                ringPos = (ringPos + 1) & (N - 1);
                if (++hopCounter >= hop)
                {
                    hopCounter = 0;
                    analyse();
                }
            }

            timeSec += (double) n / fs;
            pos += n;
        }
        publish();
    }

    // Thread-safe snapshot for the UI
    int getNotches (NotchInfo* out, int maxOut) const
    {
        int c = 0;
        for (int i = 0; i < kMaxNotches && c < maxOut; ++i)
        {
            const float f = published[(size_t) i].freq.load (std::memory_order_relaxed);
            const float d = published[(size_t) i].depth.load (std::memory_order_relaxed);
            if (f > 0.0f && d > 0.05f) out[c++] = { f, d };
        }
        return c;
    }

    int totalCuts = 0;   // diagnostics: number of cut/deepen events since prepare()

    int activeNotchCount() const
    {
        int c = 0;
        for (auto& n : notches) c += n.active ? 1 : 0;
        return c;
    }

private:
    static constexpr int   kSubBlock      = 32;
    static constexpr float kFirstCutDb    = 6.0f;
    static constexpr float kStepDb        = 3.0f;
    static constexpr float kAttackDbPerS  = 400.0f;  // cuts move in fast (~15 ms per 6 dB)
    static constexpr float kReleaseDbPerS = 1.5f;    // recovery is slow
    static constexpr double kRehitSec     = 0.065;   // persistence needed for each further step

    struct Notch
    {
        bool   active = false;
        float  freq = 0, depth = 0, target = 0, appliedDepth = -1, appliedQ = -1;
        double lastHit = 0;
        Biquad filter;
    };

    struct Track
    {
        float  bin = 0, minBin = 0, maxBin = 0;
        float  startDb = 0, lastDb = 0, pnpr = 0;
        double since = 0, lastHitAt = -1;
        int    missed = 0;
        bool   harmonic = false;
        bool   matched = false;
    };

    struct Peak { float bin, db, pnpr; };

    struct Published { std::atomic<float> freq { 0 }, depth { 0 }; };

    Params params;
    double fs = 48000.0, timeSec = 0.0;
    int channels = 1, order = 12, N = 4096, hop = 1024;
    FFT fft;
    std::vector<float> window, ring, mag;
    std::vector<std::complex<float>> buf;
    int ringPos = 0, hopCounter = 0;
    std::array<Notch, kMaxNotches> notches;
    std::array<Published, kMaxNotches> published;
    std::vector<Track> tracks;
    std::vector<Peak> peaks;
    float frameMaxDb = -300.0f;

    // ------------------------------------------------------------ notch bank
    void updateNotches (double dt)
    {
        const int maxN = std::clamp (params.maxNotches, 1, kMaxNotches);
        const bool hold = params.freeze || params.releaseSec >= 120.0f;

        int idx = 0;
        for (auto& n : notches)
        {
            if (! n.active) { ++idx; continue; }

            n.target = std::min (n.target, params.maxDepthDb);
            if (idx >= maxN) n.target = 0.0f;                                      // slot removed by user
            else if (! hold && timeSec - n.lastHit > params.releaseSec)
                n.target = std::max (0.0f, n.target - kReleaseDbPerS * (float) dt);

            if (n.depth < n.target)      n.depth = std::min (n.target, n.depth + kAttackDbPerS * (float) dt);
            else if (n.depth > n.target) n.depth = std::max (n.target, n.depth - (idx >= maxN ? 30.0f : kReleaseDbPerS) * (float) dt);

            if (n.depth <= 0.01f && n.target <= 0.0f) { n.active = false; n.filter.reset(); ++idx; continue; }

            if (std::abs (n.depth - n.appliedDepth) > 0.01f || n.appliedQ != params.q)
            {
                n.filter.setPeak (fs, n.freq, params.q, -n.depth);
                n.appliedDepth = n.depth;
                n.appliedQ = params.q;
            }
            ++idx;
        }
    }

    void hit (float freq)
    {
        ++totalCuts;
        const int maxN = std::clamp (params.maxNotches, 1, kMaxNotches);
        const float tolOct = std::max (1.0f / 48.0f, 0.5f / params.q);

        // 1) deepen an existing notch close to this frequency
        int best = -1; float bestDist = 1e9f;
        for (int i = 0; i < maxN; ++i)
        {
            auto& n = notches[(size_t) i];
            if (! n.active) continue;
            const float d = std::abs (std::log2 (freq / n.freq));
            if (d < tolOct && d < bestDist) { best = i; bestDist = d; }
        }
        if (best >= 0)
        {
            auto& n = notches[(size_t) best];
            n.target  = std::min (params.maxDepthDb, std::max (n.target, n.depth) + kStepDb);
            n.freq    = 0.85f * n.freq + 0.15f * freq;       // gentle refinement
            n.appliedDepth = -1;
            n.lastHit = timeSec;
            return;
        }

        // 2) free slot, otherwise steal the shallowest / oldest notch
        int slot = -1;
        for (int i = 0; i < maxN; ++i) if (! notches[(size_t) i].active) { slot = i; break; }
        if (slot < 0)
        {
            float score = 1e9f;
            for (int i = 0; i < maxN; ++i)
            {
                auto& n = notches[(size_t) i];
                const float s = n.target * 10.0f + (float) n.lastHit;   // shallow first, then oldest
                if (s < score) { score = s; slot = i; }
            }
        }

        auto& n = notches[(size_t) slot];
        n.filter.reset();
        n.active = true;
        n.freq = freq;
        n.depth = 0.0f;
        n.target = std::min (kFirstCutDb, params.maxDepthDb);
        n.appliedDepth = -1;
        n.lastHit = timeSec;
    }

    // ------------------------------------------------------------ detection
    void analyse()
    {
        if (params.freeze) { tracks.clear(); return; }

        for (int i = 0; i < N; ++i)
        {
            const float s = ring[(size_t) ((ringPos + i) & (N - 1))];
            buf[(size_t) i] = { s * window[(size_t) i], 0.0f };
        }
        fft.perform (buf);

        // dBFS for a full-scale sine with a Hann window: |X| = N/4
        const float norm = 4.0f / (float) N;
        const int half = N / 2;
        for (int k = 0; k <= half; ++k)
            mag[(size_t) k] = 20.0f * std::log10 (std::abs (buf[(size_t) k]) * norm + 1e-9f);

        findPeaks();
        frameMaxDb = -300.0f;
        for (auto& pk : peaks) frameMaxDb = std::max (frameMaxDb, pk.db);
        updateTracks();
    }

    void findPeaks()
    {
        peaks.clear();
        const float binHz = (float) fs / (float) N;
        const int kMin = std::max (18, (int) (params.minFreqHz / binHz));
        const int kMax = std::min (N / 2 - 18, (int) (params.maxFreqHz / binHz));

        for (int k = kMin; k <= kMax; ++k)
        {
            const float m = mag[(size_t) k];
            if (m < params.minLevelDb) continue;
            if (! (m > mag[(size_t) k - 1] && m >= mag[(size_t) k + 1])) continue;

            // neighbourhood power, skipping the main lobe (+-3 bins)
            double p = 0; int cnt = 0;
            for (int o = 4; o <= 16; ++o)
            {
                p += std::pow (10.0, mag[(size_t) (k - o)] / 10.0) + std::pow (10.0, mag[(size_t) (k + o)] / 10.0);
                cnt += 2;
            }
            const float neigh = 10.0f * (float) std::log10 (p / cnt + 1e-20);
            const float pnpr = m - neigh;
            if (pnpr < params.thresholdDb - 6.0f) continue;     // keep weaker ones for the harmonic test

            const float a = mag[(size_t) k - 1], b = m, c = mag[(size_t) k + 1];
            const float den = a - 2.0f * b + c;
            const float delta = std::abs (den) > 1e-6f ? std::clamp (0.5f * (a - c) / den, -0.5f, 0.5f) : 0.0f;
            peaks.push_back ({ (float) k + delta, m, pnpr });
        }
    }

    float pnprAt (int k) const
    {
        double p = 0; int cnt = 0;
        for (int o = 4; o <= 16; ++o)
        {
            if (k - o > 0) { p += std::pow (10.0, mag[(size_t) (k - o)] / 10.0); ++cnt; }
            if (k + o < N / 2) { p += std::pow (10.0, mag[(size_t) (k + o)] / 10.0); ++cnt; }
        }
        return mag[(size_t) k] - 10.0f * (float) std::log10 (p / std::max (1, cnt) + 1e-20);
    }

    bool isHarmonicMember (const Peak& pk) const
    {
        // A sung/spoken/played note has several harmonics of comparable strength.
        // Look for real spectral peaks at f/4, f/3, f/2, 2f, 3f (within 1.5 %).
        static constexpr float ratios[] = { 0.25f, 1.0f / 3.0f, 0.5f, 2.0f, 3.0f };
        const float binHz = (float) fs / (float) N;
        int related = 0;
        for (float r : ratios)
        {
            const float kb = pk.bin * r;
            if (kb * binHz < 60.0f || kb > (float) (N / 2 - 20)) continue;
            const int lo = std::max (2, (int) std::floor (kb * 0.985f) - 1);
            const int hi = std::min (N / 2 - 2, (int) std::ceil (kb * 1.015f) + 1);
            int bestK = -1; float bestDb = -300.0f;
            for (int k = lo; k <= hi; ++k)
                if (mag[(size_t) k] > bestDb) { bestDb = mag[(size_t) k]; bestK = k; }
            if (bestK <= lo || bestK >= hi) continue;                     // not a local peak
            if (bestDb < pk.db - 15.0f) continue;
            if (pnprAt (bestK) < 6.0f) continue;
            ++related;
        }
        return related >= 2;
    }

    void updateTracks()
    {
        const double hopSec = (double) hop / fs;
        for (auto& t : tracks) t.matched = false;

        for (auto& pk : peaks)
        {
            Track* t = nullptr; float bestD = 1.01f;
            for (auto& cand : tracks)
            {
                const float d = std::abs (cand.bin - pk.bin);
                if (! cand.matched && d < bestD) { bestD = d; t = &cand; }
            }
            const bool harm = isHarmonicMember (pk);

            if (t == nullptr)
            {
                if (pk.pnpr < params.thresholdDb) continue;
                Track nt;
                nt.bin = nt.minBin = nt.maxBin = pk.bin;
                nt.startDb = nt.lastDb = pk.db;
                nt.pnpr = pk.pnpr;
                nt.since = timeSec;
                nt.harmonic = harm;
                nt.matched = true;
                tracks.push_back (nt);
                continue;
            }

            t->matched = true;
            t->missed = 0;
            t->bin = pk.bin;
            t->minBin = std::min (t->minBin, pk.bin);
            t->maxBin = std::max (t->maxBin, pk.bin);
            t->lastDb = pk.db;
            t->pnpr = pk.pnpr;
            t->harmonic = t->harmonic || harm;

            // a sinusoid that drifts in pitch (vibrato, glide) is music, not feedback
            if (t->maxBin - t->minBin > 1.0f) { t->since = timeSec; t->minBin = t->maxBin = pk.bin; t->startDb = pk.db; t->harmonic = harm; }
        }

        const double detect = std::max (0.03, (double) params.detectMs / 1000.0);
        for (auto& t : tracks)
        {
            if (! t.matched) { ++t.missed; continue; }
            if (t.pnpr < params.thresholdDb) continue;

            const double age  = timeSec - t.since;
            const bool loud     = t.lastDb > -12.0f && t.pnpr > params.thresholdDb + 10.0f;   // screaming: skip the music test
            const bool growing  = t.lastDb >= t.startDb + 3.0f;                               // runaway loop
            const bool dominant = t.lastDb >= frameMaxDb - 6.0f && t.lastDb >= t.startDb - 1.5f; // steady ring that rules the spectrum
            if (t.harmonic && ! loud) continue;
            if (! (growing || dominant)) continue;

            const bool first = t.lastHitAt < 0.0;
            const bool fastRunaway = t.lastDb >= t.startDb + 6.0f && age >= 3.0 * hopSec;   // obvious runaway: don't wait
            const bool ready = first ? (age >= detect || fastRunaway)
                                     : (timeSec - t.lastHitAt) >= kRehitSec + hopSec * 0.5;
            if (ready)
            {
#ifdef FBS_DEBUG
                std::printf ("    [%.2fs] cut %.1f Hz lvl %.1f dB pnpr %.1f age %.0f ms harm %d\n", timeSec, t.bin * fs / (double) N, t.lastDb, t.pnpr, age * 1000.0, (int) t.harmonic);
#endif
                hit ((float) (t.bin * fs / (double) N));
                t.lastHitAt = timeSec;
                t.startDb = t.lastDb;
            }
        }

        tracks.erase (std::remove_if (tracks.begin(), tracks.end(), [] (const Track& t) { return t.missed > 1; }), tracks.end());
        if (tracks.size() > 64) tracks.resize (64);
    }

    void publish()
    {
        for (int i = 0; i < kMaxNotches; ++i)
        {
            auto& n = notches[(size_t) i];
            published[(size_t) i].freq.store (n.active ? n.freq : 0.0f, std::memory_order_relaxed);
            published[(size_t) i].depth.store (n.active ? n.depth : 0.0f, std::memory_order_relaxed);
        }
    }
};

} // namespace fbs
