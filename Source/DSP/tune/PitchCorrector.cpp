#include "PitchCorrector.h"

#include <algorithm>
#include <cmath>

namespace onirique::tune
{

namespace
{
    constexpr double hangSeconds = 0.06;        // trou de voisement toléré sans repartir de zéro
    constexpr double twoPi = 6.283185307179586;

    constexpr double quickHz = 25.0;            // lissage léger de la hauteur mesurée (gigue du détecteur)
    constexpr double centreSeconds = 0.18;      // une période de vibrato à 5,5 Hz : la moyenne l'efface
    constexpr double centreJump = 0.85;         // demi-tons d'écart au centre : au-delà, la voix a changé de note
    // Seuil de vibrato étroit (comme le réglage « Narrow » d'Auto-Tune) : seul un vibrato discret compte pour du
    // vibrato ; au-delà, c'est un mouvement de la voix, que la sortie suit tel quel (glissés et attaques par en
    // dessous gardent leur forme).
    constexpr double narrowSwing = 0.2;         // demi-ton : le plus large vibrato reconnu
    // ... ou bien elle s'est posée ailleurs : immobile, loin du centre, plus
    // longtemps qu'un vibrato ne s'arrête à son sommet.
    constexpr double settledFrom = 0.15;        // demi-tons
    constexpr double settledSpeed = 2.0;        // demi-tons par seconde
    constexpr double settledFor = 0.02;         // s (un vibrato reste moins de 10 ms à son sommet)

    // Choix de la note : la plus proche de la voix, avec juste assez de marge
    // pour qu'une voix posée au milieu de deux notes ne les fasse pas papillonner.
    constexpr double naturalHysteresis = 0.10;
    constexpr double hardHysteresis = 0.04;

    // SNAP (Retune 0 et en dessous) : la voix à peine lissée décide (25 Hz -> 100 Hz, puis plus aucun lissage à -3),
    // avec une marge de 0,04 demi-ton (comme HARD TUNE) qui fond jusqu'à 0,015 à -3 : la bascule tombe au milieu des deux notes.
    constexpr double snapFrom = 1.0, snapTo = 5.0;       // ms de Retune : SNAP entier en dessous, naturel au-dessus (presets de 5 ms et plus inchangés)
    constexpr double snapQuickHz = 100.0;
    constexpr double snapHysteresis = 0.04, extremeHysteresis = 0.015;
    constexpr double hardQuickHz = 60.0;
    // ... mais une voix qui tient sa note (elle ne bouge pas) près du milieu de deux notes ferait papillonner la sortie
    // d'une note à l'autre au moindre tremblement (« hypnotisé », 6 décembre). La marge s'élargit donc tant que la voix
    // est posée, et redevient minuscule dès qu'elle bouge : un vrai changement de note bascule toujours d'un coup.
    constexpr double steadyHysteresis = 0.5;             // demi-ton : marge d'une voix immobile (entre deux notes à un ton)...
    constexpr double steadyOverGap = 0.35;               // ... et au plus 35 % de l'écart des deux notes (0,35 à un demi-ton)
    constexpr double steadyAfter = 0.04;                 // s : pas avant que la note soit posée (une attaque se corrige vite)
    constexpr double nearerFor = 0.12;                   // s : une voix restée tout ce temps plus près d'une autre note y va
    constexpr double steadySpeedFrom = 6.0, steadySpeedTo = 20.0;   // demi-tons par seconde : immobile -> en mouvement
    // Sauf si la voix va franchement vers l'autre note depuis un moment (plus loin que son vibrato) : elle monte ou descend
    // lentement, elle n'hésite pas. Elle y va dès le milieu passé, comme chez Auto-Tune (NOVI « BRUTE », 9 décembre : la
    // sortie restait sur fa alors que la voix montait de fa# vers sol). Une voix qui tremble sur place ne va nulle part.
    constexpr double trendWindow = 0.1;                  // s
    constexpr double trendLeast = 0.02;                  // s : au moins ce temps de voix pour le dire
    // Et une voix qui glisse doucement d'une note à l'autre, restée de l'autre côté du milieu un court instant sans revenir,
    // y va aussi (NOVI en si bémol mineur, 10 décembre : de mi+20 à mi-20, la sortie restait sur fa ; Auto-Tune passe sur
    // mi bémol ~25 ms après le milieu). Une voix qui tremble autour du milieu, un vibrato, ne restent pas d'un côté.
    constexpr double pastBy = 0.05;                      // demi-ton au-delà du milieu
    constexpr double pastFor = 0.03;                     // s, sans revenir
    constexpr double pastTrend = 0.25;                   // demi-ton parcouru dans ce sens (+ la moitié de l'ampleur du vibrato)
    constexpr double pastCentre = 0.15;                  // le centre de la note à moins de ça (fois l'écart des notes) du milieu
    constexpr double trendFrom = 0.3;                    // demi-ton parcouru vers l'autre note (+ deux fois l'ampleur du vibrato)
    // Et juste après une bascule, revenir à la note qu'on vient de quitter demande la marge d'une voix posée : jamais
    // d'aller-retour en quelques ms.
    constexpr double returnHold = 0.08;                  // s
    // Mais la voix elle-même (et pas la moyenne de la note, en retard de quelques dizaines de ms) nettement plus près
    // d'une autre note, un court instant : on y va. Sinon la sortie restait sur l'ancienne note pendant que la voix
    // glissait doucement vers la suivante, une fausse note de 20 à 40 ms qu'Auto-Tune n'a pas (« NOVI », 9 décembre).
    constexpr double clearlyNearer = 0.25;               // demi-ton de plus que la marge du réglage (et l'ampleur du vibrato)...
    constexpr double clearlyNearerOverGap = 0.25;        // ... ou un quart de l'écart des deux notes (un demi-ton à un ton)
    constexpr double clearlyNearerFor = 0.012;           // s
    // Et une attaque se pose : les 50 premières ms d'une phrase, la note suit la voix elle-même, avec la marge du réglage
    // (sur « NOVI », une attaque sur un la qui descend vers le la bémol restait 40 ms sur si bémol).
    constexpr double attackFor = 0.05;                   // s
    constexpr double attackMargin = 0.2;                 // demi-ton : mais pas au milieu de deux notes, où elle hésite encore
    // Une attaque qui arrive en glissant vers sa note (par en dessous, par au-dessus) passe telle quelle tant qu'elle glisse,
    // comme chez Auto-Tune à 0 ms : plus de note de départ retenue puis lâchée (le « O » de « ops », NOVI, 9 décembre).
    constexpr double scoopFrom = 6.0, scoopTo = 15.0;    // demi-tons par seconde
    constexpr double scoopHz = 40.0;                     // lissage de cette vitesse
    // Mesure trouble (une consonne voisée comme le « z », une attaque soufflée) : la hauteur lue y danse d'un demi-ton
    // ou plus d'une trame à l'autre, et la sortie descendait en escalier note après note (le « z » de « hypnotisé »,
    // 6 décembre). La note jouée tient alors, sauf si la voix part franchement ailleurs ; dès que le son redevient net,
    // tout se rejoue comme avant.
    constexpr double murkyFrom = 0.92, murkyTo = 0.78;   // netteté : nette -> trouble
    constexpr double murkyHz = 30.0;                     // lissage de la netteté (une trame trouble isolée ne compte pas)
    constexpr double murkyHysteresis = 2.0;              // demi-tons : marge d'une mesure trouble
    // La marge ne retient jamais une note à plus de ça de la voix : sur l'attaque soufflée de « hyp » (6 décembre), la
    // voix montait de 68 à 70,5 et la sortie, restée sur 68, la tirait de deux demi-tons et demi vers le bas.
    constexpr double murkyReach = 1.5;                   // demi-tons
    constexpr double murkyLeap = 7.0;                    // demi-tons : saut d'une mesure trouble qui n'est pas la voix
    constexpr double murkyReturnLeap = 3.0;              // ... ou qui revient, après un trou, loin de la note quittée
    // Après un tel saut, la mesure n'est plus crue sur parole : une voix en fry (« hyp ») fait sonner ses formants, et le
    // détecteur saute de l'un à l'autre (74,5 puis 36,7 puis 63 en 40 ms). Corriger là, c'est poser des grains sur une
    // période qui n'est pas celle de la voix : ça grésille. La voix passe donc telle quelle jusqu'à ce que le son
    // redevienne net, ou que la hauteur lue tienne vraiment.
    constexpr double trustMurky = 0.35;                  // la netteté est revenue (trouble lissé sous ça)
    constexpr double trustRange = 0.6;                   // demi-ton : une hauteur qui ne sort plus de cette plage...
    constexpr double trustFor = 0.05;                    // s : ... pendant ça est bien la voix
    // À Retune 0, une voix dont la hauteur reste trouble (fry, murmure, souffle grave) passe telle quelle : la corriger sur une
    // hauteur lue qui saute la rend floue et dédoublée. Auto-Tune n'y touche pas non plus (le « m » de « mais », NOVI
    // « NOUVEAU 2 », 9 décembre). La correction revient dès que la voix est nette.
    constexpr double murkyPassFrom = 0.6, murkyPassTo = 0.85;   // trouble lissé : corrigée -> telle quelle
    // Gigue : sur une voix soufflée, la mesure saute d'un demi-ton d'une trame à l'autre sans que la voix bouge. La
    // décision regarde alors la médiane des dernières mesures (une voix nette, même rapide, n'est jamais retardée).
    constexpr double roughHz = 40.0;
    constexpr double roughFrom = 0.3, roughTo = 0.8;     // demi-tons d'aller-retour : nette -> trouble
    // Le détecteur peut changer d'octave d'une trame à l'autre (voix éraillée : il suit deux cycles au lieu d'un). Ce
    // n'est pas la voix qui saute : tout l'état suit, et la sortie garde exactement sa correction.
    constexpr double octaveSlack = 1.0;                  // demi-ton d'écart toléré autour de l'octave

    // Transitions. La voix quitte sa note dès qu'elle s'en écarte plus que son
    // propre vibrato, vite, et en s'éloignant : la correction se fige alors à
    // celle de la note quittée, et la sortie glisse exactement comme la voix.
    // Se tromper ici est sans danger (la voix passe telle quelle un instant).
    constexpr double departFrom = 0.12;         // demi-tons d'écart au centre, au minimum
    constexpr double departOverSwing = 1.25;    // ... ou un peu plus que le vibrato de la voix
    constexpr double departSpeed = 4.0;         // demi-tons par seconde
    constexpr double swingRelease = 0.5;        // s : mémoire de l'amplitude du vibrato
    constexpr double releaseMs = 5.0;           // la correction rejoint sa valeur figée
    // Arrivée : depuis le départ, la voix est entrée dans la zone d'une note et
    // y reste ; et elle a nettement ralenti par rapport à son propre glissé, ou
    // bien elle a fait demi-tour (un dépassement, ou le vibrato de la nouvelle note).
    constexpr double arriveAfter = 0.03;        // s dans la zone de la même note
    constexpr double calmRatio = 0.25;          // vitesse résiduelle, en part de la vitesse du glissé
    constexpr double calmSpeed = 3.0;           // ... et au plus ça (demi-tons par seconde)
    constexpr double calmFor = 0.012;           // s
    constexpr double stillRange = 0.15;         // demi-ton : la voix qui ne sort plus de cette plage...
    constexpr double stillFor = 0.025;          // ... pendant ça s'est posée, même entre deux notes
    constexpr double longestGlide = 0.6;        // s : au-delà, on reprend quoi qu'il arrive
    constexpr double shortestMove = 0.6;        // demi-ton : en deçà (sans changer de note), ce n'était qu'un vibrato
    constexpr double resumeSeconds = 0.03;      // après l'arrivée, la reprise ne se fait jamais d'un coup
    constexpr double resumeMs = 4.0;

    // Humanize : sur la partie tenue d'une note longue, la correction peut
    // devenir jusqu'à 7 fois plus lente.
    constexpr double sustainFrom = 0.15, sustainTo = 0.40;   // s : la note devient "tenue"
    constexpr double humanizeSlowdown = 6.0;

    double smoothStep (double lo, double hi, double x) noexcept
    {
        if (x <= lo) return 0.0;
        if (x >= hi) return 1.0;
        const double t = (x - lo) / (hi - lo);
        return t * t * (3.0 - 2.0 * t);
    }

    /** Coefficient d'un filtre à un pôle, par constante de temps en ms. */
    double follow (double dt, double tauMs) noexcept
    {
        return tauMs < 0.05 ? 1.0 : 1.0 - std::exp (-dt * 1000.0 / tauMs);
    }

    /** Coefficient d'un filtre à un pôle, par fréquence de coupure. */
    double followHz (double dt, double hz) noexcept
    {
        return 1.0 - std::exp (-twoPi * hz * dt);
    }

    bool inMask (int note, std::uint16_t mask) noexcept
    {
        return (mask & (1u << (((note % 12) + 12) % 12))) != 0;
    }

    bool allowed (int note, std::uint16_t mask) noexcept
    {
        return (mask & 0x0fff) == 0 || inMask (note, mask);
    }

    /** Note ignorée : la plus proche de la voix, au demi-ton près, est marquée « laisser passer ». */
    bool skipped (double midi, std::uint16_t skipMask) noexcept
    {
        return skipMask != 0 && inMask ((int) std::floor (midi + 0.5), skipMask);
    }

    /** Moitié de l'écart entre une note et sa voisine dans la gamme, du côté
        où se trouve la voix : c'est là que la voix est à mi-chemin. */
    double halfGap (int note, double voice, std::uint16_t mask) noexcept
    {
        const int direction = voice >= (double) note ? 1 : -1;
        for (int step = 1; step <= 12; ++step)
            if (allowed (note + direction * step, mask))
                return 0.5 * (double) step;

        return 6.0;
    }

    /** Flex-Tune : la correction n'agit que dans une zone autour de la note,
        d'autant plus étroite que Flex-Tune est haut ; au-delà, la voix reste libre. */
    double flexWeight (double distance, float flex) noexcept
    {
        if (flex <= 0.001f)
            return 1.0;

        const double f = flex > 1.0f ? 1.0 : (double) flex;
        const double inner = std::pow (1.0 - f, 1.5) * 0.5 + 0.04;
        const double outer = inner * 1.6 + 0.08;
        return 1.0 - smoothStep (inner, outer, std::abs (distance));
    }

    /** Forme du vibrato créé, phase 0..1, de -1 à 1. */
    double vibratoShape (int shape, double phase) noexcept
    {
        switch (shape)
        {
            case 1:  return phase < 0.5 ? 4.0 * phase - 1.0 : 3.0 - 4.0 * phase;   // triangle
            case 2:  return phase < 0.5 ? 1.0 : -1.0;                               // carré
            case 3:  return 2.0 * phase - 1.0;                                      // dent de scie montante
            default: return std::sin (twoPi * phase);
        }
    }
}

void PitchCorrector::reset() noexcept
{
    active = false;
    silentFor = 1.0e9;
    target = snapTarget = shownNote = 0;
    held = 0.0;
    leftNote = -1000;
    sinceSwitch = 1.0e9;
    phraseTime = closerTime = voiceNearerTime = 0.0;
    attackRate = attackLast = scoop = trend = pastTime = 0.0;
    trendCount = 0;
    quick = fast = 0.0;
    recentIndex = recentCount = 0;
    resetCentre (0.0);
    shiftA = shift = 0.0;
    vibPhase = vibTime = vibShapeNow = 0.0;
    vibRateScale = vibDepthScale = 1.0;
    velocity = 0.0;
    murky = rough = 0.0;
    wantedCount = 0;
    distrust = false;
    gliding = false;
    glideHold = glideTime = swing = excursion = bandTime = 0.0;
    resumeTime = 1.0;
}

int PitchCorrector::nearestNote (double midi, std::uint16_t mask) noexcept
{
    const int base = (int) std::floor (midi + 0.5);
    if ((mask & 0x0fff) == 0)
        return base;

    int best = base;
    double bestDistance = 1.0e9;
    for (int note = base - 6; note <= base + 6; ++note)
    {
        if (! inMask (note, mask))
            continue;

        const double distance = std::abs (midi - (double) note);
        if (distance < bestDistance)
        {
            bestDistance = distance;
            best = note;
        }
    }

    return best;
}

/** La note visée change quand une autre note de la gamme est nettement plus
    proche de la voix ; chaque nouvelle note relance le vibrato créé. */
void PitchCorrector::chooseNote (double judged, double hysteresis, std::uint16_t mask) noexcept
{
    const int candidate = nearestNote (judged, mask);
    if (candidate == target)
        return;

    if (! allowed (target, mask) || std::abs (judged - (double) candidate) + hysteresis < std::abs (judged - (double) target))
    {
        target = candidate;
        held = 0.0;
        vibTime = 0.0;
        vibPhase = 0.0;
        varyVibrato();
    }
}

/** Note de SNAP et de HARD TUNE : la plus proche de la voix, avec une marge ; et en regardant où sera la voix un peu
    plus loin : une note qu'elle ne fait que traverser (un saut d'une tierce traverse la seconde) n'est jamais jouée,
    on va droit à celle où elle arrive. */
int PitchCorrector::pickSnapNote (int current, double judged, double ahead, double hysteresis, std::uint16_t mask) noexcept
{
    const int candidate = nearestNote (judged, mask);
    if (candidate == current)
        return current;

    if (allowed (current, mask) && std::abs (judged - (double) candidate) + hysteresis >= std::abs (judged - (double) current))
        return current;

    int next = candidate;
    if (ahead > 0.0)
    {
        const int further = nearestNote (ahead, mask);
        const int direction = candidate > current ? 1 : -1;
        if ((further - candidate) * direction > 0 && std::abs (ahead - (double) further) < 0.45)
            next = further;
    }

    return next;
}

/** Marge de SNAP et de HARD TUNE : celle du réglage tant que la voix bouge, celle d'une voix posée quand elle tient sa
    note (ou qu'elle voudrait revenir tout de suite à la note qu'on vient de quitter). */
double PitchCorrector::snapMargin (double base, double judged, int current, double dt, std::uint16_t mask) noexcept
{
    const int candidate = nearestNote (judged, mask);
    if (candidate == current)
    {
        closerTime = 0.0;
        return base;
    }

    // une voix restée longtemps plus près d'une autre note y va, quoi qu'il arrive (jamais de note fausse qui s'installe)
    closerTime = std::abs (judged - (double) candidate) + base < std::abs (judged - (double) current) ? closerTime + dt : 0.0;
    if (closerTime >= nearerFor)
        return base;

    const double steady = std::max (base, std::min (steadyHysteresis, steadyOverGap * (double) std::abs (candidate - current)));
    // au début d'une phrase ou d'une note la voix se pose : marge du réglage (une attaque se corrige vite)
    const bool posed = recentCount == (int) recent.size() && std::min (phraseTime, sinceSwitch) >= steadyAfter;
    const double still = posed ? 1.0 - smoothStep (steadySpeedFrom, steadySpeedTo, std::abs (velocity)) : 0.0;
    const bool heading = trendCounts && (double) (candidate - current) * trend > 0.0 && std::abs (trend) > trendFrom + 2.0 * std::min (swing, 0.5);
    double margin = heading ? base : base + still * (steady - base);
    if (sinceSwitch < returnHold && candidate == leftNote)
        margin = std::max (margin, steady);
    // mesure trouble : la note jouée tient (sauf départ franc de la voix), mais jamais loin de la voix
    // (la voix lissée doit s'en être éloignée elle aussi : une trame qui gigue seule ne fait pas changer de note)
    if (std::abs (judged - (double) current) > murkyReach && std::abs (quick - (double) current) > murkyReach)
        return margin;
    return margin + murky * std::max (0.0, murkyHysteresis - margin);
}

/** Une bascule de SNAP ou de HARD TUNE : la note quittée est retenue un instant (voir returnHold). */
void PitchCorrector::noteSwitched (int from) noexcept
{
    leftNote = from;
    sinceSwitch = 0.0;
}

/** Le détecteur a changé d'octave (la voix, elle, n'a pas sauté d'une octave en une trame) : tout l'état suit. */
void PitchCorrector::shiftOctaves (double semitones) noexcept
{
    const int notes = (int) std::lround (semitones);
    quick += semitones;
    fast += semitones;
    attackLast += semitones;
    for (auto& v : trendRing) v += semitones;
    for (auto& r : recent) r += semitones;
    for (auto& w : lastWanted) w += semitones;
    for (auto& c : centreRing) c += semitones;
    centreSum += semitones * (double) centreCount;
    centre += semitones;
    anchor += semitones;
    stillFrom += semitones;
    velocityAt += semitones;
    target += notes;
    snapTarget += notes;
    shownNote += notes;
    bandNote += notes;
    departNote += notes;
    if (leftNote > -1000)
        leftNote += notes;
}

/** Décision de SNAP et de HARD TUNE sur une mesure qui gigote : la médiane des dernières mesures, d'autant plus que la
    gigue est forte. Sur une voix nette (gigue faible), la décision reste telle quelle. */
double PitchCorrector::steadiedJudge (double judged, double wanted, double dt) noexcept
{
    lastWanted[(size_t) (wantedCount % (int) lastWanted.size())] = wanted;
    ++wantedCount;
    const int n = std::min (wantedCount, (int) lastWanted.size());
    if (n >= 3)
    {
        // étendue des dernières mesures moins le chemin net : nulle pour un saut de note ou un glissé (la voix part et
        // reste), grande quand la mesure va et vient sans que la voix bouge
        double lo = 1.0e9, hi = -1.0e9;
        for (int k = 0; k < n; ++k)
        {
            const double w = lastWanted[(size_t) ((wantedCount - 1 - k) % (int) lastWanted.size())];
            lo = std::min (lo, w);
            hi = std::max (hi, w);
        }
        const double net = std::abs (lastWanted[(size_t) ((wantedCount - 1) % (int) lastWanted.size())]
                                     - lastWanted[(size_t) ((wantedCount - n) % (int) lastWanted.size())]);
        rough += followHz (dt, roughHz) * ((hi - lo - net) - rough);
    }

    const double weight = smoothStep (roughFrom, roughTo, rough);
    if (weight <= 0.0 || n < (int) lastWanted.size())
        return judged;

    std::array<double, 5> sorted = lastWanted;
    std::sort (sorted.begin(), sorted.end());
    return judged + weight * (sorted[2] - judged);
}

/** Variation du vibrato créé : chaque cycle a sa durée et son ampleur, un peu différentes. */
void PitchCorrector::varyVibrato() noexcept
{
    seed = seed * 1664525u + 1013904223u;
    const double r1 = (double) (seed >> 8) / 16777216.0 * 2.0 - 1.0;
    seed = seed * 1664525u + 1013904223u;
    const double r2 = (double) (seed >> 8) / 16777216.0 * 2.0 - 1.0;
    vibRateScale = 1.0 + 0.25 * r1;
    vibDepthScale = 1.0 + 0.35 * r2;
}

PitchCorrector::Output PitchCorrector::process (bool voiced, double frequencyHz, double dt, const CorrectorParams& p, double aheadHz, float clarity) noexcept
{
    if (! voiced || frequencyHz <= 0.0)
    {
        silentFor += dt;
        if (silentFor > hangSeconds)
            active = false;

        return { false, lastIn, lastOut, 0.0f, lastNote };
    }

    const double pitch = 69.0 + 12.0 * std::log2 (frequencyHz / p.a4);
    const double wanted = pitch + (double) p.transpose;

    // SNAP : 1 à Retune 1 ms et en dessous, 0 à 5 ms et au-dessus. extreme : 0 à Retune 0, 1 à -3.
    const double retune = (double) p.retuneMs;
    const double snap = 1.0 - smoothStep (snapFrom, snapTo, retune);
    const double extreme = std::clamp (-retune / 3.0, 0.0, 1.0);
    // La voix un peu plus loin (HQ) ; en dessous de 0, la décision s'y avance d'autant.
    const double ahead = aheadHz > 0.0 ? 69.0 + 12.0 * std::log2 (aheadHz / p.a4) + (double) p.transpose : 0.0;

    murky += followHz (dt, murkyHz) * ((1.0 - smoothStep (murkyTo, murkyFrom, (double) clarity)) - murky);

    if (active)
    {
        const double jump = wanted - quick;
        const double octaves = std::round (jump / 12.0);
        if (! distrust && octaves != 0.0 && std::abs (octaves) <= 2.0 && std::abs (jump - 12.0 * octaves) < octaveSlack)
        {
            shiftOctaves (12.0 * octaves);
        }
        else if (! distrust && murky > 0.5 && std::abs (jump) > (silentFor > 0.0 ? murkyReturnLeap : murkyLeap))
        {
            // Mesure trouble qui saute loin de la voix (une voix éraillée, un souffle) : on ne décale pas la voix vers
            // une note qui n'a rien à voir, elle passe telle quelle le temps que la mesure se reprenne ; on repartira
            // de là où elle est, une fois la mesure crue.
            distrust = true;
            trustFrom = wanted;
            trustTime = 0.0;
        }

        if (distrust)
        {
            if (std::abs (wanted - trustFrom) > trustRange) { trustFrom = wanted; trustTime = 0.0; }
            trustTime += dt;
            if (murky > trustMurky && trustTime < trustFor)
                return { false, lastIn, lastOut, 0.0f, lastNote };

            distrust = false;
            quick = fast = attackLast = wanted;
            trendCount = 0;
            resetCentre (wanted);
            recentIndex = recentCount = 0;
            wantedCount = 0;
            rough = 0.0;
        }
    }

    if (! active)
    {
        // Nouvelle phrase : on repart de la voix telle qu'elle arrive. La
        // correction part de zéro : à Retune Speed lent, l'attaque glisse vers
        // la note, comme chez Auto-Tune ; à 0, la note est juste d'emblée.
        active = true;
        target = nearestNote (wanted, p.noteMask);
        snapTarget = shownNote = target;
        held = 0.0;
        quick = fast = wanted;
        leftNote = -1000;
        sinceSwitch = 1.0e9;
        phraseTime = closerTime = voiceNearerTime = 0.0;
        recentIndex = recentCount = 0;
        resetCentre (wanted);
        shiftA = shift = 0.0;
        vibTime = vibPhase = 0.0;
        velocity = 0.0;
        gliding = false;
        swing = excursion = 0.0;
        resumeTime = 1.0;
        bandNote = target;
        bandTime = 0.0;
        anchor = wanted;
        murky = 0.0;
        attackRate = scoop = trend = pastTime = 0.0;
        trendCount = 0;
        attackLast = wanted;
        wantedCount = 0;
    distrust = false;
        rough = 0.0;
    }

    silentFor = 0.0;
    held += dt;
    sinceSwitch += dt;
    phraseTime += dt;

    quick += followHz (dt, quickHz) * (wanted - quick);
    updateCentre (quick, dt);

    // La décision de note de SNAP et de HARD TUNE regarde une mesure moins lissée (le lissage retarde d'autant la
    // bascule) : 25 Hz -> 100 Hz en SNAP, 60 Hz au moins en HARD TUNE, et plus aucun lissage à -3 ; avancée vers la
    // mesure d'avance en dessous de 0. Le suivi des notes (centre, vibrato, glissés) garde `quick`.
    trendCounts = ! p.hard && extreme <= 0.0;     // à Retune 0 seulement (voir trendWindow)
    const double fastHz = std::max (p.hard ? hardQuickHz : 0.0, quickHz + (snapQuickHz - quickHz) * snap);
    const double fastBefore = fast;
    fast += followHz (dt, fastHz) * (wanted - fast);
    fast += extreme * (wanted - fast);
    // La mesure d'avance (brute) n'est prise que si elle est plus loin dans le sens où va la voix : au milieu d'un
    // saut elle peut encore traîner derrière la mesure affinée, et l'anticipation retarderait alors la bascule.
    const bool aheadLeads = ahead > 0.0 && std::abs (ahead - fast) < 7.0 && (ahead - fast) * (fast - fastBefore) > 0.0;
    const double judgedSnap = steadiedJudge (aheadLeads ? fast + extreme * (ahead - fast) : fast, wanted, dt);
    attackRate += followHz (dt, scoopHz) * ((judgedSnap - attackLast) / dt - attackRate);
    attackLast = judgedSnap;
    {
        const int back = std::clamp ((int) std::lround (trendWindow / dt), 1, (int) trendRing.size() - 1);
        const int least = std::max (1, (int) std::lround (trendLeast / dt));   // au début d'une phrase : depuis son début
        trend = trendCount >= least ? judgedSnap - trendRing[(size_t) ((trendCount - std::min (back, trendCount)) % (int) trendRing.size())] : 0.0;
        trendRing[(size_t) (trendCount % (int) trendRing.size())] = judgedSnap;
        ++trendCount;
    }

    const double vibrato = createdVibrato (dt, p.created);

    // Note ignorée : la voix passe telle quelle tant que c'est d'elle qu'elle est le plus près (le vibrato créé
    // s'ajoute toujours). La correction repart de zéro en sortant : aucun saut.
    if (p.hard && skipped (quick, p.skipMask))
    {
        shiftA = shift = 0.0;
        snapTarget = shownNote = target;
        return finish (pitch, wanted + vibrato, 0.0f);
    }

    if (p.hard)
    {
        // La note se juge sur la voix à peine lissée, et la sortie est la note
        // elle-même : plate, et le saut se fait d'un coup.
        const int picked = pickSnapNote (target, judgedSnap, ahead,
                                         snapMargin (hardHysteresis + (extremeHysteresis - hardHysteresis) * extreme, judgedSnap, target, dt, p.noteMask), p.noteMask);
        if (picked != target)
        {
            noteSwitched (target);
            target = picked;
            held = 0.0;
            vibTime = vibPhase = 0.0;
            varyVibrato();
        }
        snapTarget = shownNote = target;

        // Garde la correction prête : repasser en accordage classique se fait sans saut.
        shiftA = shift = (double) target - wanted;
        return finish (pitch, (double) target + vibrato, 1.0f);
    }

    // Note de la gamme dont la voix est la plus proche en ce moment, et depuis
    // quand : c'est ainsi qu'on sait qu'elle est arrivée quelque part.
    const int band = nearestNote (quick, p.noteMask);
    bandTime = band == bandNote ? bandTime + dt : 0.0;
    bandNote = band;

    const double away = quick - centre;
    resumeTime += dt;

    // Le plus large vibrato reconnu comme tel : celui de la voix, ou moins avec le seuil étroit.
    const double vibratoSwing = p.narrowVibrato ? std::min (swing, narrowSwing) : swing;

    if (! gliding)
    {
        // Dernier endroit où la voix était encore posée sur sa note : c'est de là
        // qu'elle part (le centre, une moyenne, a déjà un peu suivi le départ).
        if (std::abs (away) < 0.5 * std::max (departFrom, departOverSwing * vibratoSwing))
            anchor = quick;

        // La voix part : plus loin que son vibrato, vite, en s'éloignant.
        if (std::abs (away) > std::max (departFrom, departOverSwing * vibratoSwing)
            && std::abs (velocity) > departSpeed && velocity * away > 0.0)
        {
            gliding = true;
            glideTime = 0.0;
            bandTime = 0.0;
            calmTime = 0.0;
            glideSpeed = std::abs (velocity);
            glideDirection = velocity > 0.0 ? 1 : -1;
            turned = false;
            departNote = target;
            stillFrom = quick;
            stillTime = 0.0;
            riseCount = 0;
            rememberRise (glideSpeed, std::max (0.0, (double) glideDirection * (velocityAt - anchor)));

            // On garde la correction de la note quittée, telle qu'elle était
            // avant le départ (vibrato et départ ôtés).
            const double left = (double) target - anchor;
            glideHold = flexWeight (left, p.flex) * left;
        }
        else
        {
            // Amplitude du vibrato : le plus loin où la voix est allée depuis
            // qu'elle a passé le centre, retenu seulement une fois qu'elle en
            // revient (un vibrato revient, un départ non).
            if (away * excursion < 0.0)
                excursion = 0.0;
            if (std::abs (away) > std::abs (excursion))
                excursion = away;

            swing -= dt / swingRelease * swing;
            if (velocity * away <= 0.0)
                swing = std::max (swing, std::abs (excursion));
        }
    }
    else
    {
        glideTime += dt;
        if (std::abs (velocity) > glideSpeed)
        {
            glideSpeed = std::abs (velocity);
            rememberRise (glideSpeed, std::max (0.0, (double) glideDirection * (velocityAt - anchor)));
        }
        turned = turned || velocity * (double) glideDirection < 0.0;
        calmTime = std::abs (velocity) < std::min (calmSpeed, calmRatio * glideSpeed) ? calmTime + dt : 0.0;

        if (std::abs (quick - stillFrom) > stillRange)
        {
            stillFrom = quick;
            stillTime = 0.0;
        }
        stillTime += dt;

        if ((bandTime >= arriveAfter && (calmTime >= calmFor || turned)) || stillTime >= stillFor || glideTime > longestGlide)
        {
            // Arrivée : la nouvelle note repart d'un centre neuf, et la
            // correction rejoint la note depuis sa valeur figée, en douceur.
            // Si la voix n'a pas vraiment changé de note, c'était le premier
            // aller d'un vibrato : rien n'est recalé, et son amplitude est
            // retenue pour que les suivants ne passent plus pour des départs.
            gliding = false;
            resumeTime = 0.0;

            if (band != departNote && std::abs (quick - anchor) > shortestMove)
                resetCentre (quick);
            else
                swing = std::max (swing, std::abs (quick - centre));
        }
    }

    // Natural Vibrato : le vibrato de la voix (ce qui bouge autour du centre de
    // la note), agrandi ou réduit avant la correction ; jamais le glissé.
    const double voice = gliding ? wanted : wanted + (double) p.vibrato * (wanted - centre);

    // La note se choisit sur le centre de la voix (vibrato ôté) : un vibrato
    // large sur une note un peu fausse ne fait pas sauter la correction d'une
    // note à l'autre. Pendant un glissé, sur la voix elle-même. C'est aussi le
    // choix qui sert au suivi des notes (centre, glissés, vibrato), même en SNAP.
    chooseNote (gliding ? quick : centre, naturalHysteresis, p.noteMask);

    // SNAP choisit à part la note qu'il fait entendre. À 0 : sur le centre de la note, et pendant un mouvement sur la
    // voix à peine lissée (avec une marge qui compte l'ampleur de son vibrato : une note tenue au large vibrato ne saute
    // pas d'une note à l'autre à chaque cycle). En dessous de 0 : toujours sur la voix elle-même, avancée vers la mesure
    // d'avance, avec une marge qui fond (comme HARD TUNE) : une attaque par en dessous bascule dès le milieu passé.
    if (snap > 0.0)
    {
        // ... ou dès que la voix est nettement plus loin du centre que son vibrato (un saut, sans attendre qu'il soit
        // reconnu comme un glissé).
        const bool leapt = std::abs (fast - centre) > std::max (0.5, 1.25 * vibratoSwing + 0.15);
        const bool clear = murky < trustMurky;     // une consonne voisée ou un souffle gardent leur marge
        const bool attack = phraseTime < attackFor && clear;
        scoop = attack && extreme <= 0.0 ? smoothStep (scoopFrom, scoopTo, std::abs (attackRate)) : 0.0;
        const bool direct = gliding || leapt || extreme > 0.0 || attack;
        const double margin = snapHysteresis + (extremeHysteresis - snapHysteresis) * extreme
                            + (gliding && ! leapt ? (1.0 - extreme) * std::min (vibratoSwing, 0.5) : 0.0);
        const double judged = direct ? judgedSnap : centre;
        const double kept = snapMargin (margin, judged, snapTarget, dt, p.noteMask);
        int picked = pickSnapNote (snapTarget, judged, direct ? ahead : 0.0, attack ? (scoop > 0.5 ? 0.0 : margin + attackMargin) : kept, p.noteMask);

        // la voix elle-même nettement plus près d'une autre note depuis un instant (voir clearlyNearer)
        const int voiceNote = nearestNote (judgedSnap, p.noteMask);
        const bool nearer = clear && voiceNote != snapTarget
                            && std::abs (judgedSnap - (double) voiceNote) + margin + std::max (clearlyNearer, clearlyNearerOverGap * std::abs (voiceNote - snapTarget)) + vibratoSwing
                               < std::abs (judgedSnap - (double) snapTarget);
        voiceNearerTime = nearer ? (voiceNote == voiceNearerNote ? voiceNearerTime + dt : dt) : 0.0;
        voiceNearerNote = voiceNote;
        // ... ou la voix elle-même passée de l'autre côté du milieu, et qui y va franchement (voir trendWindow)
        const bool heading = trendCounts && clear && ! direct && voiceNote != snapTarget
                             && (voiceNote > snapTarget ? trend : -trend) > trendFrom + 2.0 * std::min (swing, 0.5)
                             && std::abs (judgedSnap - (double) voiceNote) + margin < std::abs (judgedSnap - (double) snapTarget);
        const bool beyond = trendCounts && clear && voiceNote != snapTarget
                            && std::abs (judgedSnap - (double) voiceNote) + 2.0 * pastBy < std::abs (judgedSnap - (double) snapTarget);
        pastTime = beyond && voiceNote == pastNote ? pastTime + dt : (beyond ? dt : 0.0);
        pastNote = voiceNote;
        // (le centre de la note, vibrato ôté, a presque rejoint le milieu lui aussi : un vibrato qui déborde n'y va pas)
        const double gapNotes = std::abs ((double) (voiceNote - snapTarget));
        const bool settledPast = pastTime >= pastFor && (voiceNote > snapTarget ? trend : -trend) > pastTrend + 0.5 * std::min (swing, 0.5)
                                 && std::abs (centre - (double) voiceNote) < std::abs (centre - (double) snapTarget) + pastCentre * gapNotes;
        if (picked == snapTarget && (voiceNearerTime >= clearlyNearerFor || heading || settledPast))
            picked = voiceNote;
        // et jamais de bascule décidée sur la moyenne de la note (en retard) vers une note dont la voix elle-même est plus loin
        // que de celle jouée : sur le « han » de NOVI, la sortie repassait sur ré alors que la voix tenait son mi bémol
        else if (picked != snapTarget && ! direct && std::abs (judgedSnap - (double) picked) > std::abs (judgedSnap - (double) snapTarget))
            picked = snapTarget;

        if (picked != snapTarget)
            noteSwitched (snapTarget);
        snapTarget = picked;
    }
    else
    {
        snapTarget = target;
        scoop = 0.0;
    }

    const double toNote = (double) target - voice;
    const bool ignored = skipped (gliding ? quick : centre, p.skipMask);
    double aim = ignored ? 0.0 : flexWeight (toNote, p.flex) * toNote;

    // SNAP : la sortie vise sa note à tout instant, glissés compris (la voix saute d'une note à l'autre).
    const double toSnap = (double) snapTarget - voice;
    const double snapAim = ignored ? 0.0 : flexWeight (toSnap, p.flex) * toSnap;

    if (gliding && snap < 1.0)
    {
        // Tant que la voix accélère, elle garde la correction de la note
        // quittée : la sortie glisse exactement comme elle. Un glissé chanté
        // freine à peu près comme il a accéléré : à chaque vitesse en freinant,
        // il lui reste à peu près le chemin qu'elle avait fait en accélérant
        // jusqu'à cette vitesse. On sait donc où elle va se poser, et la
        // correction passe peu à peu à celle de cette note, au fil du chemin :
        // la sortie y arrive en même temps que la voix. Quand la voix s'arrête,
        // c'est là où elle est qui compte. Près du milieu de deux notes la
        // correction visée vaut zéro : jamais d'à-coup d'une note à l'autre.
        const auto towards = [&p] (double at)
        {
            if (skipped (at, p.skipMask))
                return 0.0;
            const int note = nearestNote (at, p.noteMask);
            const double to = (double) note - at;
            const double half = halfGap (note, at, p.noteMask);
            return (1.0 - smoothStep (0.7 * half, half, std::abs (to))) * flexWeight (to, p.flex) * to;
        };

        const double peakTravel = riseTravel[(size_t) riseCount - 1];
        const double remaining = travelAtRise (std::abs (velocity));
        const double braking = std::clamp (1.0 - std::abs (velocity) / glideSpeed, 0.0, 1.0);
        const double stopped = braking * braking;
        const double landing = (1.0 - stopped) * towards (velocityAt + (double) glideDirection * remaining) + stopped * towards (quick);
        const double progress = std::max (stopped, peakTravel > 0.02 ? std::clamp (1.0 - remaining / peakTravel, 0.0, 1.0) : 0.0);
        aim = glideHold + progress * (landing - glideHold);
    }

    aim += snap * (snapAim - aim);
    const double unsure = snap * (1.0 - extreme) * smoothStep (murkyPassFrom, murkyPassTo, murky);
    aim *= (1.0 - snap * scoop) * (1.0 - unsure);       // attaque qui glisse encore vers sa note, ou hauteur trouble : la voix passe telle quelle (voir scoopFrom, murkyPassFrom)

    // Retune Speed : temps pour atteindre la note (90 % du chemin), par deux
    // pôles en cascade. Humanize l'allonge sur la partie tenue des notes longues.
    // Pendant un glissé, la correction rejoint vite sa valeur figée ; juste
    // après l'arrivée, elle ne reprend jamais d'un coup.
    const double sustain = smoothStep (sustainFrom, sustainTo, held);
    const double retuneMs = (double) p.retuneMs * (1.0 + humanizeSlowdown * (double) p.humanize * sustain);
    // En SNAP, ni reprise progressive après un glissé ni valeur figée : le temps de Retune seul (0 = d'un coup).
    const double tauNatural = gliding ? releaseMs : std::max (0.26 * retuneMs, resumeTime < resumeSeconds ? resumeMs : 0.0);
    const double tauMs = snap * 0.26 * std::max (0.0, retuneMs) + (1.0 - snap) * tauNatural;
    const double alpha = follow (dt, tauMs);
    shiftA += alpha * (aim - shiftA);
    shift += alpha * (shiftA - shift);

    // À Retune 0 la note est imposée exactement (sans la gigue de la mesure) ;
    // dès que la correction prend du temps, la voix garde ses micro-variations.
    // Pendant un glissé, et le temps de la reprise, la voix garde les siennes.
    const double resumedNatural = gliding || ignored ? 0.0 : smoothStep (0.0, resumeSeconds, resumeTime);
    const double resumed = ignored ? 0.0 : snap + (1.0 - snap) * resumedNatural;
    const float pin = (float) ((1.0 - snap * scoop) * (1.0 - unsure) * resumed * (1.0 - smoothStep (0.5, 4.0, retuneMs)) * smoothStep (0.9, 0.999, flexWeight (snap >= 0.5 ? toSnap : toNote, p.flex)));
    shownNote = snap >= 0.5 ? snapTarget : target;
    return finish (pitch, voice + shift + vibrato, pin);
}

void PitchCorrector::rememberRise (double speed, double travel) noexcept
{
    riseCount = std::min (riseCount, (int) riseSpeed.size() - 1);   // pleine : la dernière case suit le pic
    riseSpeed[(size_t) riseCount] = speed;
    riseTravel[(size_t) riseCount] = travel;
    ++riseCount;
}

/** Chemin qu'avait fait la voix, depuis la note quittée, quand en accélérant
    elle allait à cette vitesse (les vitesses retenues vont croissant). */
double PitchCorrector::travelAtRise (double speed) const noexcept
{
    if (speed <= riseSpeed[0])
        return riseTravel[0] * speed / riseSpeed[0];

    for (int i = 1; i < riseCount; ++i)
    {
        if (speed <= riseSpeed[(size_t) i])
        {
            const double u = (speed - riseSpeed[(size_t) i - 1]) / (riseSpeed[(size_t) i] - riseSpeed[(size_t) i - 1]);
            return riseTravel[(size_t) i - 1] + u * (riseTravel[(size_t) i] - riseTravel[(size_t) i - 1]);
        }
    }

    return riseTravel[(size_t) riseCount - 1];
}

void PitchCorrector::resetCentre (double pitch) noexcept
{
    centreRing.fill (pitch);
    centreWrite = 0;
    centreCount = 1;
    centreSum = pitch;
    centre = pitch;
    settled = 0.0;
}

void PitchCorrector::updateCentre (double pitch, double dt) noexcept
{
    // Vitesse de la voix sur une vingtaine de millisecondes.
    const double past = recent[(size_t) recentIndex];
    recent[(size_t) recentIndex] = pitch;
    recentIndex = (recentIndex + 1) % (int) recent.size();
    recentCount = std::min (recentCount + 1, (int) recent.size());
    const double speed = recentCount == (int) recent.size() ? std::abs (pitch - past) / (dt * (double) recent.size()) : 1.0e9;
    velocity = recentCount == (int) recent.size() ? (pitch - past) / (dt * (double) recent.size()) : 0.0;
    velocityAt = recentCount == (int) recent.size() ? 0.5 * (pitch + past) : pitch;

    if (std::abs (pitch - centre) > settledFrom && speed < settledSpeed)
        settled += dt;
    else
        settled = 0.0;

    if (std::abs (pitch - centre) > centreJump || settled >= settledFor)
    {
        resetCentre (pitch);
        return;
    }

    const int length = std::clamp ((int) std::lround (centreSeconds / std::max (dt, 1.0e-4)), 1, centreSize);
    if (centreCount >= length)
    {
        // fenêtre pleine : la plus ancienne valeur sort de la moyenne
        const int oldest = (centreWrite - centreCount + centreSize) % centreSize;
        centreSum -= centreRing[(size_t) oldest];
        --centreCount;
    }

    centreRing[(size_t) centreWrite] = pitch;
    centreWrite = (centreWrite + 1) % centreSize;
    centreSum += pitch;
    ++centreCount;
    centre = centreSum / (double) centreCount;
}

/** Vibrato créé : nul pendant le délai, puis monte jusqu'à l'amplitude choisie
    en `onsetMs`, relancé à chaque note. Renvoie un écart en demi-tons. */
double PitchCorrector::createdVibrato (double dt, const VibratoParams& v) noexcept
{
    vibTime += dt;
    vibShapeNow = 0.0;
    if (! v.on)
        return 0.0;

    const double variation = std::clamp ((double) v.variation, 0.0, 1.0);
    const double rate = std::max (0.05, (double) v.rateHz * (1.0 + variation * (vibRateScale - 1.0)));
    vibPhase += rate * dt;
    if (vibPhase >= 1.0)
    {
        vibPhase -= std::floor (vibPhase);
        varyVibrato();      // un nouveau cycle, un peu différent du précédent
    }

    const double since = vibTime * 1000.0 - (double) v.delayMs;
    if (since <= 0.0)
        return 0.0;

    const double envelope = v.onsetMs <= 1.0f ? 1.0 : std::min (1.0, since / (double) v.onsetMs);
    vibShapeNow = envelope * (1.0 + variation * (vibDepthScale - 1.0)) * vibratoShape (v.shape, vibPhase);
    return (double) v.depthCents / 100.0 * vibShapeNow;
}

PitchCorrector::Output PitchCorrector::finish (double pitch, double outMidi, float pin) noexcept
{
    lastIn = (float) pitch;
    lastOut = (float) outMidi;
    lastNote = (float) shownNote;
    return { true, lastIn, lastOut, pin, lastNote, (float) vibShapeNow };
}

} // namespace onirique::tune
