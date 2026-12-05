#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <atomic>
#include "Biquad.h"
#include "Common.h"

namespace onirique
{
/*  De-esser dynamique à bande divisée, avec anticipation (lookahead ~0.7 ms).

    Action en PARALLÈLE sur le signal retardé :
      y = x_d + (g - 1) * bp_d
    Quand g = 1 le signal est strictement inchangé ; seule la zone sibilante bouge (un passe-bande à 0 dB au centre
    ainsi soustrait est une vraie cloche à phase minimale : aucun creux de phase autour).

    Passe-bande de détection étroit (Q 1.4) sur la fréquence réglée, passe-bande d'action large (Q 0.65) centré un peu
    au-dessus : le S entier descend, pas seulement sa fondamentale.

    Détection RELATIVE : énergie de la bande / énergie large bande, donc indépendante du niveau de la voix. Genou doux
    de 4 dB, attaque 0.5 ms, relâchement naturel de 30 ms, réduction lissée en dB.
    L'anticipation retarde l'audio de 'lookahead' échantillons (latence déclarée).

    Économe : intensité à 0, seul le retard d'anticipation tourne (la latence ne change pas) ; les puissances du bouton
    ne sont recalculées que toutes les 16 échantillons et l'exponentielle du gain seulement pendant une réduction.
*/
class DeEsser
{
public:
    // live = true : aucune anticipation (latence nulle) ; sinon ~0.7 ms d'anticipation
    // multipleOf : la latence est arrondie à un multiple du facteur de suréchantillonnage de la chaîne
    void prepare (double sampleRate, bool live = false, int multipleOf = 1)
    {
        fs = sampleRate;
        multipleOf = std::max (1, multipleOf);
        lookahead = live ? 0 : std::max (multipleOf, (int) std::lround (0.0007 * fs / multipleOf) * multipleOf);
        for (int c = 0; c < 2; ++c)
        {
            dx[c].prepare (lookahead);
            d1[c].prepare (lookahead);
        }

        freqS.reset (fs, 0.03);
        amtS.reset (fs, 0.03);
        freqS.setCurrentAndTargetValue (4000.0f);
        amtS.setCurrentAndTargetValue (0.0f);

        bandAtk = coef (0.2);  bandRel = coef (10.0);
        fullAtk = coef (3.0);  fullRel = coef (40.0);
        redAtk  = coef (0.5);  redRel  = coef (30.0);  redQuick = coef (3.0);

        wake();
        updateCoeffs (4000.0f, 0.0f);
    }

    int getLatencySamples() const noexcept { return lookahead; }

    // le poids du tri (DE-ESSER de VOCALBOX, détecteur K : il n'agit que sur un K) : 1 = libre (par défaut) ; sous 0.5,
    // ce n'est plus son son et il lâche tout de suite
    void setWeight (float w) noexcept { weight = juce::jlimit (0.0f, 1.0f, w); }

    // freqHz : 3000..10000, amount01 : 0..1
    void setParams (float freqHz, float amount01, bool snap = false) noexcept
    {
        freqHz = juce::jlimit (3000.0f, 10000.0f, freqHz);
        amount01 = juce::jlimit (0.0f, 1.0f, amount01);

        if (snap)
        {
            freqS.setCurrentAndTargetValue (freqHz);
            amtS.setCurrentAndTargetValue (amount01);
            countdown = 0;
        }
        else
        {
            freqS.setTargetValue (freqHz);
            amtS.setTargetValue (amount01);
        }
    }

    void process (float* const* ch, int numCh, int n) noexcept
    {
        if (amtS.getTargetValue() <= 0.0f && ! amtS.isSmoothing() && red1 < 1.0e-4f)
        {
            // coupé : seul le retard d'anticipation tourne ; tout repart de zéro au réveil
            freqS.skip (n);
            for (int c = 0; c < numCh; ++c)
                for (int i = 0; i < n; ++i) ch[c][i] = dx[c].process (ch[c][i]);
            if (! asleep) { asleep = true; grMeter.store (0.0f, std::memory_order_relaxed); }
            return;
        }
        if (asleep) wake();

        float peakRed = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            const float f   = freqS.getNextValue();
            const float amt = amtS.getNextValue();

            if (--countdown <= 0)
            {
                updateCoeffs (f, amt);
                countdown = 16;
            }

            float b1[2] { 0.0f, 0.0f };
            float band1 = 0.0f, full = 0.0f;
            for (int c = 0; c < numCh; ++c)
            {
                const float x = ch[c][i];
                band1 = std::max (band1, std::abs (bpDet.process (x, c)));
                b1[c] = bp1.process (x, c);
                full  = std::max (full, std::abs (x));
            }

            env1 += (band1 > env1 ? bandAtk : bandRel) * (band1 - env1);
            envFull += (full > envFull ? fullAtk : fullRel) * (full - envFull);

            float t1 = 0.0f;
            if (amt > 0.001f && env1 > 1.0e-4f)
            {
                const float ratio = env1 / (envFull + 1.0e-6f);
                lastRatio1 = ratio;
                // progressif : réduction max et pente suivent le bouton (1 % ~ 0.3 dB, 10 % ~ 2 dB, 50 % ~ 9 dB, 100 % = 16 dB)
                t1 = reduction (ratio, thr, maxRed, slope) * weight;
            }

            red1 += (t1 > red1 ? redAtk : (weight < 0.5f ? redQuick : redRel)) * (t1 - red1);
            peakRed = std::max (peakRed, red1);
            const float g1m = red1 > 1.0e-5f ? std::exp (-red1 * 0.11512925f) - 1.0f : 0.0f;

            for (int c = 0; c < numCh; ++c)
            {
                const float xd  = dx[c].process (ch[c][i]);
                const float b1d = d1[c].process (b1[c]);
                ch[c][i] = xd + g1m * b1d;
            }
        }
        grMeter.store (peakRed, std::memory_order_relaxed);
    }

    // réduction max du dernier bloc, lisible depuis l'interface
    float getReductionDb() const noexcept { return grMeter.load (std::memory_order_relaxed); }
    float getDetectorRatio() const noexcept { return lastRatio1; }

private:
    static float reduction (float ratio, float thr, float maxRed, float slope) noexcept
    {
        if (ratio < thr * 0.6f) return 0.0f;
        constexpr float knee = 4.0f;
        const float over = 8.68588963807f * std::log (ratio / thr);
        float red;
        if (over <= -0.5f * knee)      return 0.0f;
        else if (over < 0.5f * knee)   red = slope * (over + 0.5f * knee) * (over + 0.5f * knee) / (2.0f * knee);
        else                           red = slope * over;
        return std::min (red, maxRed);
    }

    float coef (double ms) const noexcept
    {
        return (float) (1.0 - std::exp (-1.0 / (ms * 0.001 * fs)));
    }

    // réveil (ou départ) : filtres, enveloppes et retard de la bande repartent de zéro
    void wake() noexcept
    {
        asleep = false;
        env1 = red1 = 0.0f;
        envFull = 1.0f;   // la référence part haut : aucune fausse réduction le temps que les enveloppes se calent
        bpDet.reset();
        bp1.reset();
        for (auto& d : d1) d.reset();
        countdown = 0;
    }

    void updateCoeffs (float f, float amt) noexcept
    {
        bpDet.setCoeffs (BiquadCoeffs::bandpass (fs, f, 1.4));          // détection étroite
        bp1.setCoeffs   (BiquadCoeffs::bandpass (fs, f * 1.25, 0.65));  // action large, centrée un peu au-dessus
        thr = thrBase1 * std::pow (thrScale1, amt);
        maxRed = 16.0f * std::pow (amt, 0.85f);
        slope = 0.35f + 0.5f * amt;
    }

    float thrBase1 = 0.55f, thrScale1 = 0.27f, lastRatio1 = 0.0f;
    float thr = 0.55f, maxRed = 0.0f, slope = 0.35f;
    double fs = 44100.0;
    int lookahead = 32, countdown = 0;
    bool asleep = false;
    float bandAtk = 0, bandRel = 0, fullAtk = 0, fullRel = 0, redAtk = 0, redRel = 0, redQuick = 0, weight = 1.0f;
    float env1 = 0, envFull = 0, red1 = 0;

    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Multiplicative> freqS;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> amtS;
    Biquad bpDet, bp1;
    DelayLine dx[2], d1[2];
    std::atomic<float> grMeter { 0.0f };
};

/*  Le tri des attaques du DE-ESSER de VOCALBOX, celui d'ONIRIQUE DE-ESSER en mode LIVE (aucune latence ajoutée) : il repère
    le début d'un souffle aigu (l'aigu au-dessus de 2,5 kHz qui bondit d'un coup depuis une fermeture), écoute ses 4
    premières ms et dit si c'est un K (une attaque qui retombe au-dessus de 9 kHz). Le détecteur K n'agit que pendant ce K
    (~45 ms), en fondu de 2 ms. Il lit le milieu du signal et ses trois bandes de forme (2,5-4,5 / 4,5-9 / 9-16 kHz). */
class KSorter
{
public:
    void prepare (double rate, double topHz)
    {
        fs = rate;
        for (auto& b : onsetHp) b.setCoeffs (BiquadCoeffs::highpass (fs, 2500.0, 0.7071));
        auto k = [this] (double sec) { return 1.0 - std::exp (-1.0 / (sec * fs)); };
        fastAtk = k (0.001); fastRel = k (0.003); slowK = k (0.040); envK = k (0.006);
        shapeW[0] = 2000.0; shapeW[1] = 4500.0; shapeW[2] = std::max (1000.0, topHz - 9000.0);
        reset();
    }
    void reset() noexcept
    {
        for (auto& b : onsetHp) b.reset();
        hfFast = hfSlow = allEnv = 0.0;
        for (auto& e : env) e = 0.0;
        for (auto& a : acc) a = 0.0;
        armed = true; onset = judging = false; age = 1 << 30; cur = 0; other = 0.0; heldK = 0.0f; weight = 0.0f; count = 0;
    }
    // un échantillon : le milieu et la puissance (v²) de chacune des trois bandes de forme
    void push (float mid, const double* band2) noexcept
    {
        for (int k = 0; k < 3; ++k) env[k] += envK * (band2[k] - env[k]);
        allEnv += envK * ((double) mid * mid - allEnv);
        float hv = mid;
        for (auto& b : onsetHp) hv = b.process (hv, 0);
        const double hfNow = (double) hv * hv;
        hfFast += fastAtk * (hfNow - hfFast);
        hfSlow += (hfFast < hfSlow ? fastRel : slowK) * (hfFast - hfSlow);
        if (hfFast < 3.0 * hfSlow) armed = true;
        if (armed && hfFast > 12.0 * hfSlow && hfFast > 1.0e-8) { age = 0; armed = false; onset = true; }
        else if (age < (1 << 30)) ++age;
        if (++count >= 16) { count = 0; judge(); }
    }
    float weightK() const noexcept { return weight; }

private:
    // le son tenu d'après sa forme : 0 S, 1 CH, 2 F (mêmes repères qu'ONIRIQUE DE-ESSER)
    static int heldShape (double rise, double fall) noexcept
    {
        if (rise < 2.0 && fall > 2.0) return 1;
        if (rise >= 5.0 && rise < 9.0 && fall >= 2.0 && fall <= 5.5) return 2;
        return 0;
    }
    void judge() noexcept
    {
        auto d = [] (double v) { return 10.0 * std::log10 (v + 1.0e-30); };
        const double step = 16.0 / fs, a = (double) age / fs, win = 0.004;
        if (onset) { onset = false; judging = true; for (auto& v : acc) v = 0.0; }
        if (judging)
        {
            for (int k = 0; k < 3; ++k) acc[k] += env[k];
            if (a >= win)
            {
                judging = false; other = 0.0;
                const double ch = d (acc[0] / shapeW[0]), sD = d (acc[1] / shapeW[1]), aD = d (acc[2] / shapeW[2]);
                const double rise = std::max (sD, aD) - ch, fall = sD - aD;
                // une attaque qui retombe au-dessus de 9 kHz : un K ; un souffle plat : un T ; le reste se juge à sa forme
                cur = fall > 4.5 ? 3 : (rise < 5.0 && fall < 2.0) ? 4 : heldShape (rise, fall);
            }
        }
        else
        {
            const double ch = d (env[0] / shapeW[0]), sD = d (env[1] / shapeW[1]), aD = d (env[2] / shapeW[2]);
            const bool hiss = env[0] + env[1] + env[2] >= 0.35 * allEnv;
            const int cand = hiss ? heldShape (std::max (sD, aD) - ch, sD - aD) : 0;
            if (cur >= 3) { if (a > 0.045) { cur = cand; other = 0.0; } }   // une attaque finie
            else if (cand == cur) other = 0.0;
            else if ((other += step) >= 0.025) { cur = cand; other = 0.0; }
        }
        const float g = (float) (1.0 - std::exp (-step / 0.002));
        heldK += g * ((cur == 3 ? 1.0f : 0.0f) - heldK);
        const float burstWin = 1.0f - juce::jlimit (0.0f, 1.0f, (float) ((a - 0.050) / 0.010 + 0.5));   // une attaque s'efface ~45 ms après
        weight = heldK * burstWin;
    }

    double fs = 48000.0, fastAtk = 0.1, fastRel = 0.01, slowK = 0.001, envK = 0.01;
    double hfFast = 0.0, hfSlow = 0.0, allEnv = 0.0, env[3] {}, acc[3] {}, shapeW[3] { 2000.0, 4500.0, 7000.0 }, other = 0.0;
    Biquad onsetHp[2];
    bool armed = true, onset = false, judging = false;
    int age = 1 << 30, cur = 0, count = 0;
    float heldK = 0.0f, weight = 0.0f;
};
} // namespace onirique
