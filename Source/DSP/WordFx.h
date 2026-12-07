#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include "../Words/WordTrack.h"
#include <cmath>
#include <vector>

/*  MOTS : les effets posés sur des mots de la prise. Le module lit la ligne de temps du DAW : quand un mot avec effet passe,
    l'effet entre en fondu (6 ms) sur ce mot seulement, puis s'efface. ÉCHO, RÉVERBE et REVERSE sont des envois : leur queue
    continue après le mot. Rien n'est alloué pendant le traitement ; sans mot avec effet ni queue, le son passe tel quel. */
namespace onirique::words
{
enum Fx
{
    none = 0, echo, reverb, reverse, doubler, pan,
    phone, filter, robot, disto, lofi, bip,
    octUp, octDown, stutter, tapeStop, mute, boost,
    numFx
};

struct FxInfo { const char* name; const char* desc; float amount; };

inline const FxInfo& fxInfo (int fx)
{
    static const FxInfo t[numFx] {
        { "AUCUN",     "Le mot sans effet",                                 0.0f },
        { "ÉCHO",      "Le mot répété au tempo, qui s'éloigne",             0.6f },
        { "RÉVERBE",   "Le mot lancé dans une grande salle",                0.6f },
        { "REVERSE",   "Le mot rejoué à l'envers juste après lui",          0.7f },
        { "DOUBLE",    "Le mot doublé, large, à gauche et à droite",        0.7f },
        { "PAN",       "Le mot qui traverse de gauche à droite",            0.8f },
        { "TÉLÉPHONE", "Le mot dans un vieux téléphone",                    0.9f },
        { "FILTRE",    "Le mot qui se ferme, de clair à sourd",             0.6f },
        { "ROBOT",     "Le mot en voix de robot",                           0.8f },
        { "DISTO",     "Le mot saturé, sale",                               0.6f },
        { "LO-FI",     "Le mot en basse définition",                        0.6f },
        { "BIP",       "Le mot censuré : la version clean",                 1.0f },
        { "OCTAVE +",  "Le mot une octave plus haut",                       0.8f },
        { "OCTAVE -",  "Le mot une octave plus bas",                        0.8f },
        { "STUTTER",   "Le début du mot répété en rafale",                  0.5f },
        { "TAPE STOP", "Le mot qui ralentit jusqu'à l'arrêt",               0.6f },
        { "MUET",      "Le mot retiré",                                     1.0f },
        { "ACCENT",    "Le mot plus fort",                                  0.5f },
    };
    return t[juce::jlimit (0, numFx - 1, fx)];
}
inline bool isSendFx (int fx) noexcept { return fx == echo || fx == reverb || fx == reverse; }

class FxEngine
{
public:
    // ---- fil de l'interface
    void post (std::vector<Mark>&& m)
    {
        const juce::SpinLock::ScopedLockType l (boxLock);
        incoming = std::move (m);
        fresh = true;
    }

    void prepare (double rate)
    {
        fs = rate;
        auto pow2 = [] (double n) { int p = 1; while (p < (int) n) p <<= 1; return p; };
        ringSize = pow2 (3.2 * fs); ringMask = ringSize - 1;
        for (auto& r : ring) r.assign ((size_t) ringSize, 0.0f);
        echoSize = pow2 (2.2 * fs); echoMask = echoSize - 1;
        for (auto& e : echoBuf) e.assign ((size_t) echoSize, 0.0f);
        revBuf.assign ((size_t) (2.5 * fs), 0.0f);
        combBuf.assign ((size_t) (0.02 * fs) + 2, 0.0f);
        static constexpr double ms[8] { 31.7, 37.1, 41.1, 43.7, 47.3, 53.9, 59.3, 67.1 };
        for (int i = 0; i < 8; ++i) { fdnLen[i] = std::max (8, (int) (ms[i] * 0.001 * fs)); fdn[i].assign ((size_t) fdnLen[i], 0.0f); }
        preSize = pow2 (0.05 * fs); preBuf.assign ((size_t) preSize, 0.0f);
        rampStep = 1.0f / (float) (0.006 * fs);
        // TÉLÉPHONE : 500 Hz .. 3 kHz
        phHp = juce::IIRCoefficients::makeHighPass (fs, 500.0, 0.8);
        phLp = juce::IIRCoefficients::makeLowPass (fs, 3000.0, 0.8);
        for (int c = 0; c < 2; ++c) { phF[c][0].setCoefficients (phHp); phF[c][1].setCoefficients (phLp); }
        reset();
    }

    void reset() noexcept
    {
        for (auto& r : ring) std::fill (r.begin(), r.end(), 0.0f);
        for (auto& e : echoBuf) std::fill (e.begin(), e.end(), 0.0f);
        for (auto& f : fdn) std::fill (f.begin(), f.end(), 0.0f);
        std::fill (preBuf.begin(), preBuf.end(), 0.0f);
        std::fill (combBuf.begin(), combBuf.end(), 0.0f);
        std::fill (std::begin (g), std::end (g), 0.0f);
        for (auto& c : phF) for (auto& f : c) f.reset();
        w = 0; ew = 0; pw = 0; cw = 0;
        for (auto& i : fdnPos) i = 0;
        echoTail = revTail = 0; revRec = revPlay = -1; revLen = 0;
        lastT = -1.0; idx = 0; current = -1;
        svf[0] = svf[1] = {};
        holdN = 0; rtFor = -1.0f;
    }

    /*  Fil audio. t0 : le temps (secondes de la ligne de temps) du premier échantillon ; playing : le transport ;
        intensity : le réglage INTENSITÉ du module (0..1). */
    void process (float* const* ch, int numCh, int n, double t0, bool playing, double bpm, float intensity) noexcept
    {
        if (fresh.load (std::memory_order_acquire))
        {
            const juce::SpinLock::ScopedTryLockType l (boxLock);
            if (l.isLocked()) { std::swap (marks, incoming); fresh = false; lastT = -1.0; idx = 0; current = -1; }
        }
        if (ringSize == 0) return;
        float* L = ch[0];
        float* R = numCh > 1 && ch[1] != nullptr ? ch[1] : nullptr;
        const double dt = 1.0 / fs;
        const double beat = 60.0 / juce::jlimit (40.0, 240.0, bpm > 1.0 ? bpm : 120.0);

        // rien à faire : on garde juste la voix récente (STUTTER, TAPE STOP, OCTAVES en ont besoin dès qu'un mot arrive)
        bool anyG = false;
        for (float v : g) anyG = anyG || v > 0.0f;
        if (marks.empty() && ! anyG && echoTail <= 0 && revTail <= 0 && revPlay < 0)
        {
            for (int s = 0; s < n; ++s) { ring[0][(size_t) w] = L[s]; ring[1][(size_t) w] = R != nullptr ? R[s] : L[s]; w = (w + 1) & ringMask; }
            return;
        }

        // la lecture a sauté (ou vient de reprendre) : on retrouve le mot où l'on est
        if (! playing) lastT = -1.0;
        else if (lastT < 0.0 || t0 < lastT - 0.05 || t0 > lastT + 0.5)
        {
            idx = (int) (std::lower_bound (marks.begin(), marks.end(), t0, [] (const Mark& m, double t) { return m.end <= t; }) - marks.begin());
        }

        for (int s = 0; s < n; ++s)
        {
            const double t = t0 + (double) s * dt;
            // le mot qui joue (6 ms d'avance pour que le fondu soit centré sur son bord)
            int active = -1;
            if (playing)
            {
                const double tt = t + 0.003;
                while (idx < (int) marks.size() && marks[(size_t) idx].end <= tt) ++idx;
                if (idx < (int) marks.size() && marks[(size_t) idx].start <= tt) active = idx;
            }
            const int target = active >= 0 ? marks[(size_t) active].fx : 0;
            if (active != current)
            {
                // un nouveau mot : ses déclencheurs (et la fin du précédent)
                if (current >= 0 && current < (int) marks.size() && marks[(size_t) current].fx == reverse) startReversePlayback();
                if (active >= 0) begin (marks[(size_t) active], beat);
                current = active;
            }
            float u = 0.0f;
            if (active >= 0)
            {
                const auto& m = marks[(size_t) active];
                u = (float) juce::jlimit (0.0, 1.0, (t - m.start) / std::max (0.01, m.end - m.start));
                amt[m.fx] = m.amount;
            }
            for (int f = 1; f < numFx; ++f)
                g[f] = f == target ? std::min (1.0f, g[f] + rampStep) : std::max (0.0f, g[f] - rampStep);

            const float xl = L[s], xr = R != nullptr ? R[s] : xl;
            ring[0][(size_t) w] = xl; ring[1][(size_t) w] = xr;
            const float m = 0.5f * (xl + xr);

            // ---- effets en place : la voix glisse vers sa version traitée
            float accL = 0.0f, accR = 0.0f, sum = 0.0f;
            for (int f = doubler; f < numFx; ++f)
            {
                if (f == reverse || g[f] <= 0.0f) continue;
                const float gg = g[f] * intensity;
                float yl = xl, yr = xr;
                inlineFx (f, xl, xr, m, u, yl, yr, t);
                accL += gg * yl; accR += gg * yr; sum += gg;
            }
            sum = std::min (1.0f, sum);
            float ol = xl * (1.0f - sum) + accL, orr = xr * (1.0f - sum) + accR;

            // ---- envois : ÉCHO, RÉVERBE, REVERSE (leur queue dépasse le mot)
            const float eIn = m * g[echo] * intensity;
            if (eIn != 0.0f) echoTail = (int) (fs * 8.0);
            if (echoTail > 0)
            {
                --echoTail;
                const int d = (int) juce::jlimit (0.08 * fs, 2.0 * fs, beat * fs);
                const int r = (ew - d) & echoMask;
                const float yl = echoBuf[0][(size_t) r], yr = echoBuf[1][(size_t) r];
                const float fb = 0.35f + 0.35f * amt[echo];
                eLp[0] += 0.35f * (yr - eLp[0]); eLp[1] += 0.35f * (yl - eLp[1]);
                eHp += 0.02f * (eIn - eHp);
                echoBuf[0][(size_t) ew] = (eIn - eHp) + fb * eLp[0];   // ping-pong : la gauche nourrit la droite
                echoBuf[1][(size_t) ew] = fb * eLp[1];
                ew = (ew + 1) & echoMask;
                const float lv = 0.55f + 0.45f * amt[echo];
                ol += lv * yl; orr += lv * yr;
            }

            float rIn = m * g[reverb] * intensity * (0.4f + 0.6f * amt[reverb]);
            // REVERSE : le mot est enregistré pendant qu'il passe, puis rejoué à l'envers juste après
            if (g[reverse] > 0.0f && revRec >= 0 && revRec < (int) revBuf.size()) revBuf[(size_t) revRec++] = m;
            if (revPlay >= 0)
            {
                const float k = (float) (revLen - revPlay) / (float) std::max (1, revLen);   // 0 → 1 au fil du rejeu
                const float swell = k * k * std::min (1.0f, (float) revPlay / (float) (0.01 * fs) + 0.0f);
                const float y = revBuf[(size_t) revPlay] * swell * revLevel;
                ol += y; orr += y;
                rIn += 0.35f * y;
                if (--revPlay < 0) revPlay = -1;
            }
            if (rIn != 0.0f) revTail = (int) (fs * 6.0);
            if (revTail > 0)
            {
                --revTail;
                float yl, yr;
                reverbTick (rIn, yl, yr, amt[reverb]);
                ol += yl; orr += yr;
            }

            L[s] = ol;
            if (R != nullptr) R[s] = orr;
            w = (w + 1) & ringMask;
        }
        lastT = playing ? t0 + (double) n * dt : -1.0;
    }

private:
    // ---- lectures dans la voix récente
    float ringAt (int c, double pos) const noexcept
    {
        const int i = (int) std::floor (pos);
        const float fr = (float) (pos - (double) i);
        const float a = ring[(size_t) c][(size_t) (i & ringMask)], b = ring[(size_t) c][(size_t) ((i + 1) & ringMask)];
        return a + fr * (b - a);
    }

    void begin (const Mark& m, double beat) noexcept
    {
        const double len = std::max (0.02, m.end - m.start) * fs;
        switch (m.fx)
        {
            case stutter:
            {
                const double div = m.amount < 0.34f ? 0.5 : m.amount < 0.67f ? 0.25 : 0.125;   // 1/8, 1/16, 1/32
                stLen = std::max ((int) (0.03 * fs), (int) (beat * div * fs));
                stStart = w; stPhase = 0;
                break;
            }
            case tapeStop:
                tsPos = (double) w; tsElapsed = 0.0;
                tsStop = std::max (0.1 * fs, len * (1.0 - 0.55 * m.amount));
                break;
            case reverse:
                revRec = 0; revPlay = -1;
                revLevel = 0.5f + 0.5f * m.amount;
                break;
            default: break;
        }
    }

    void startReversePlayback() noexcept
    {
        if (revRec <= 0) return;
        revLen = revRec;
        revPlay = revLen - 1;
        revRec = -1;
    }

    void inlineFx (int f, float xl, float xr, float m, float u, float& yl, float& yr, double t) noexcept
    {
        const float a = amt[f];
        switch (f)
        {
            case doubler:
            {
                phD1 += 0.8 / fs; phD2 += 0.55 / fs;
                const double d1 = (0.016 + 0.002 * std::sin (juce::MathConstants<double>::twoPi * phD1)) * fs;
                const double d2 = (0.025 + 0.0025 * std::sin (juce::MathConstants<double>::twoPi * phD2)) * fs;
                const float v1 = 0.5f * (ringAt (0, w - d1) + ringAt (1, w - d1)), v2 = 0.5f * (ringAt (0, w - d2) + ringAt (1, w - d2));
                const float norm = 1.0f / (1.0f + 0.3f * a);
                yl = (xl + 0.8f * a * v1) * norm; yr = (xr + 0.8f * a * v2) * norm;
                break;
            }
            case pan:
            {
                const float p = (2.0f * u - 1.0f) * a;
                const float th = (p + 1.0f) * juce::MathConstants<float>::pi * 0.25f;
                yl = m * std::cos (th) * 1.4142f; yr = m * std::sin (th) * 1.4142f;
                break;
            }
            case phone:
            {
                float v[2] { xl, xr };
                for (int c = 0; c < 2; ++c)
                {
                    const float b = phF[c][1].processSingleSampleRaw (phF[c][0].processSingleSampleRaw (v[c]));
                    v[c] = v[c] * (1.0f - a) + a * 1.4f * std::tanh (2.5f * b) * 0.6f;
                }
                yl = v[0]; yr = v[1];
                break;
            }
            case filter:
            {
                if ((filterTick++ & 15) == 0)
                {
                    const double fc = 9000.0 * std::pow (300.0 / 9000.0, std::pow ((double) u, 0.8));
                    const double gg = std::tan (juce::MathConstants<double>::pi * std::min (fc, 0.45 * fs) / fs);
                    const double k = 1.0 / (0.7 + 4.0 * a);
                    sa1 = 1.0 / (1.0 + gg * (gg + k)); sa2 = gg * sa1; sa3 = gg * sa2;
                }
                float v[2] { xl, xr };
                for (int c = 0; c < 2; ++c)
                {
                    auto& z = svf[c];
                    const double v3 = v[c] - z.ic2, v1 = sa1 * z.ic1 + sa2 * v3, v2 = z.ic2 + sa2 * z.ic1 + sa3 * v3;
                    z.ic1 = 2.0 * v1 - z.ic1; z.ic2 = 2.0 * v2 - z.ic2;
                    v[c] = (float) v2;
                }
                yl = v[0]; yr = v[1];
                break;
            }
            case robot:
            {
                const float rm = m * (float) std::sin (juce::MathConstants<double>::twoPi * 50.0 * t) * 1.6f;
                const int len = (int) combBuf.size() - 1;
                const float c = rm + 0.5f * combBuf[(size_t) cw];
                combBuf[(size_t) cw] = c;
                cw = (cw + 1) % std::max (1, len);
                yl = xl * (1.0f - a) + a * 0.8f * c; yr = xr * (1.0f - a) + a * 0.8f * c;
                break;
            }
            case disto:
            {
                const float k = 2.0f + 30.0f * a, norm = 0.25f / std::tanh (0.25f * k);
                const float dl = std::tanh (k * xl) * norm, dr = std::tanh (k * xr) * norm;
                dLp[0] += 0.45f * (dl - dLp[0]); dLp[1] += 0.45f * (dr - dLp[1]);
                yl = dLp[0]; yr = dLp[1];
                break;
            }
            case lofi:
            {
                const int hold = 2 + juce::roundToInt (10.0f * a);
                if (holdN <= 0)
                {
                    const float step = std::pow (2.0f, -(10.0f - 6.0f * a - 1.0f));
                    held[0] = std::round (xl / step) * step; held[1] = std::round (xr / step) * step;
                    holdN = hold;
                }
                --holdN;
                yl = held[0]; yr = held[1];
                break;
            }
            case bip:
            {
                const float ax = std::abs (m);
                bipEnv += (ax > bipEnv ? 0.3f : 0.0008f) * (ax - bipEnv);
                const float tone = (float) std::sin (juce::MathConstants<double>::twoPi * 1000.0 * t) * std::min (0.9f, bipEnv * 1.5f);
                yl = xl * (1.0f - a) + tone * a; yr = xr * (1.0f - a) + tone * a;
                break;
            }
            case octUp:
            case octDown:
            {
                const bool up = f == octUp;
                const double W = (up ? 0.05 : 0.07) * fs;
                double& ph = up ? phUp : phDown;
                ph += (up ? -1.0 : 0.5) / W;
                ph -= std::floor (ph);
                double ph2 = ph + 0.5; ph2 -= std::floor (ph2);
                const double d1 = 32.0 + ph * W, d2 = 32.0 + ph2 * W;
                const float w1 = (float) std::pow (std::sin (juce::MathConstants<double>::pi * ph), 2.0);
                const float w2 = (float) std::pow (std::sin (juce::MathConstants<double>::pi * ph2), 2.0);
                const float sl = w1 * ringAt (0, w - d1) + w2 * ringAt (0, w - d2);
                const float sr = w1 * ringAt (1, w - d1) + w2 * ringAt (1, w - d2);
                yl = xl * (1.0f - a) + sl * a; yr = xr * (1.0f - a) + sr * a;
                break;
            }
            case stutter:
            {
                const int k = stPhase % std::max (1, stLen);
                if (stPhase >= stLen)
                {
                    const float fade = (float) (0.002 * fs);
                    const float win = std::min (1.0f, std::min ((float) k, (float) (stLen - k)) / fade);
                    const int p = (stStart + k) & ringMask;
                    yl = ring[0][(size_t) p] * win; yr = ring[1][(size_t) p] * win;
                }
                ++stPhase;
                break;
            }
            case tapeStop:
            {
                const double rate = std::max (0.0, 1.0 - tsElapsed / tsStop);
                tsPos += rate;
                tsElapsed += 1.0;
                const float fade = rate < 0.05 ? (float) (rate / 0.05) : 1.0f;
                yl = ringAt (0, tsPos) * fade; yr = ringAt (1, tsPos) * fade;
                break;
            }
            case mute: yl = xl * (1.0f - a); yr = xr * (1.0f - a); break;
            case boost:
            {
                // jusqu'à +12 dB, avec un genou doux au-dessus de -3,5 dB : le mot ressort sans jamais dépasser -0,5 dB
                const float k = std::pow (10.0f, 12.0f * a / 20.0f);
                auto knee = [] (float v) noexcept
                {
                    constexpr float t = 0.67f, c = 0.94f;
                    const float m = std::abs (v);
                    return m <= t ? v : std::copysign (t + (c - t) * std::tanh ((m - t) / (c - t)), v);
                };
                yl = knee (xl * k); yr = knee (xr * k);
                break;
            }
            default: break;
        }
    }

    // RÉVERBE : huit lignes qui se mélangent (Householder), amorties dans l'aigu, 25 ms de pré-délai
    void reverbTick (float in, float& outL, float& outR, float a) noexcept
    {
        preBuf[(size_t) pw] = in;
        const float x = preBuf[(size_t) ((pw - (int) (0.025 * fs)) & (preSize - 1))];
        pw = (pw + 1) & (preSize - 1);
        rHp += 0.03f * (x - rHp);
        const float xin = (x - rHp) * 0.35f;
        if (std::abs (a - rtFor) > 1.0e-4f)
        {
            rtFor = a;
            const double rt = 1.8 + 2.7 * a;
            for (int i = 0; i < 8; ++i) fdnGain[i] = (float) std::pow (10.0, -3.0 * fdnLen[i] / (rt * fs));
        }
        float y[8], sum = 0.0f;
        for (int i = 0; i < 8; ++i) { y[i] = fdn[(size_t) i][(size_t) fdnPos[i]]; sum += y[i]; }
        const float h = sum * 0.25f;   // 2 / N
        outL = 0.0f; outR = 0.0f;
        for (int i = 0; i < 8; ++i)
        {
            const float gain = fdnGain[i];
            damp[i] += 0.6f * ((y[i] - h) - damp[i]);
            fdn[(size_t) i][(size_t) fdnPos[i]] = xin + gain * damp[i];
            fdnPos[i] = (fdnPos[i] + 1) % fdnLen[i];
            (i & 1 ? outR : outL) += y[i];
        }
        outL *= 0.5f; outR *= 0.5f;
    }

    double fs = 48000.0;
    juce::SpinLock boxLock;
    std::vector<Mark> marks, incoming;
    std::atomic<bool> fresh { false };

    float g[numFx] {}, amt[numFx] { 0.7f, 0.7f, 0.7f, 0.7f, 0.7f, 0.7f, 0.7f, 0.7f, 0.7f, 0.7f, 0.7f, 0.7f, 0.7f, 0.7f, 0.7f, 0.7f, 0.7f, 0.7f };
    float rampStep = 0.003f;
    double lastT = -1.0;
    int idx = 0, current = -1;

    std::array<std::vector<float>, 2> ring;
    int ringSize = 0, ringMask = 0, w = 0;
    // ÉCHO
    std::array<std::vector<float>, 2> echoBuf;
    int echoSize = 0, echoMask = 0, ew = 0, echoTail = 0;
    float eLp[2] {}, eHp = 0.0f;
    // RÉVERBE
    std::array<std::vector<float>, 8> fdn;
    int fdnLen[8] {}, fdnPos[8] {};
    float damp[8] {}, rHp = 0.0f, fdnGain[8] {}, rtFor = -1.0f;
    std::vector<float> preBuf;
    int preSize = 1, pw = 0, revTail = 0;
    // REVERSE
    std::vector<float> revBuf;
    int revRec = -1, revPlay = -1, revLen = 0;
    float revLevel = 1.0f;
    // effets en place
    double phD1 = 0.0, phD2 = 0.0, phUp = 0.0, phDown = 0.0;
    juce::IIRCoefficients phHp, phLp;
    juce::IIRFilter phF[2][2];
    struct Svf { double ic1 = 0.0, ic2 = 0.0; } svf[2];
    double sa1 = 0.0, sa2 = 0.0, sa3 = 0.0;
    int filterTick = 0;
    std::vector<float> combBuf;
    int cw = 0;
    float dLp[2] {}, held[2] {}, bipEnv = 0.0f;
    int holdN = 0;
    int stStart = 0, stLen = 1, stPhase = 0;
    double tsPos = 0.0, tsElapsed = 0.0, tsStop = 1.0;
};
} // namespace onirique::words
