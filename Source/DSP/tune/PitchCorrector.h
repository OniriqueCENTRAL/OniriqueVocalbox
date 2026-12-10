#pragma once

#include <array>
#include <cstdint>

namespace onirique::tune
{

/** Vibrato créé (indépendant de celui du chanteur). */
struct VibratoParams
{
    bool on = false;
    int shape = 0;               // 0 sinus, 1 triangle, 2 carré, 3 dent de scie
    float rateHz = 5.5f;
    float depthCents = 30.0f;    // écart de chaque côté de la note
    float delayMs = 150.0f;      // début de la note -> début du vibrato
    float onsetMs = 250.0f;      // début du vibrato -> pleine amplitude
    float variation = 0.15f;     // 0..1 : la durée et l'ampleur de chaque cycle changent un peu, comme chez un chanteur
    float amplitudeDb = 0.0f;    // le volume suit le vibrato (dB de part et d'autre)
    float timbreDb = 0.0f;       // la voix s'éclaircit vers 1,5 kHz quand le vibrato monte (dB de part et d'autre)
};

struct CorrectorParams
{
    float retuneMs = 20.0f;      // temps pour amener la voix sur la note (0 = immédiat ; -1 à -3 : accroche anticipée, voir SNAP)
    float flex = 0.0f;           // 0..1 : ne corrige qu'à l'approche de la note
    float humanize = 0.0f;       // 0..1 : correction plus lente sur la partie tenue des notes longues
    float vibrato = 0.0f;        // -1..1 : atténue ou accentue le vibrato naturel
    float transpose = 0.0f;      // demi-tons
    double a4 = 440.0;           // diapason
    std::uint16_t noteMask = 0x0fff;
    std::uint16_t skipMask = 0;  // notes ignorées : une voix dont c'est la note la plus proche passe sans correction
    bool hard = false;           // Hard Tune : notes plates et sauts instantanés, l'effet robot
    bool narrowVibrato = false;  // seuil de vibrato étroit : moins de mouvement compte pour du vibrato, les glissés gardent leur forme
    VibratoParams created;
};

/** Décide, trame après trame, de la hauteur à faire entendre, à la manière
    d'Auto-Tune (mode Auto).

    - La note visée est, en continu, la note de la gamme la plus proche de la
      voix.
    - La correction amène la voix sur cette note en Retune Speed millisecondes
      (deux pôles en cascade : départ et arrivée arrondis). Rapide, elle
      aplatit tout, vibrato compris ; lente, elle ne recentre que la note et
      laisse passer le vibrato et les inflexions. À 0, la note est imposée
      telle quelle.
    - Humanize allonge ce temps sur la partie tenue des notes longues.
    - Flex-Tune ne corrige que lorsque la voix s'approche de la note.
    - Natural Vibrato agrandit ou réduit le vibrato de la voix avant correction.

    SNAP (Retune de 0 à quelques ms) : l'effet autotune franc. La sortie est la
    note elle-même, plate, à tout instant : plus de glissé suivi ni de reprise
    progressive ; d'une note à l'autre elle saute d'un coup, sur la voix à peine
    lissée. Entre 1 et 5 ms on repasse en douceur au comportement naturel.
    En dessous de 0 (jusqu'à -3) : plus aucun lissage ni marge sur la décision de
    note, et la décision regarde la voix quelques ms plus loin (la mesure d'avance
    du mode HQ) : la bascule tombe sur le premier cycle de la nouvelle note, voire
    juste avant, et une note traversée en chemin n'est jamais jouée.

    Hard Tune : la sortie est exactement la note de la gamme, plate, et passe
    d'une note à l'autre d'un coup, sans glissé, dès que la voix franchit le
    milieu de deux notes (Auto-Tune, Retune Speed à 0).

    Comme le clavier d'Auto-Tune, une note peut être ignorée : tant que la voix
    en est le plus près, elle passe sans correction. Le seuil de vibrato (large
    ou étroit) règle ce qui compte pour du vibrato plutôt que pour un mouvement
    de la voix.

    Le vibrato créé s'ajoute ensuite, note par note, dans les deux modes ; chaque
    cycle varie un peu en durée et en ampleur. */
class PitchCorrector
{
public:
    struct Output
    {
        bool voiced = false;
        float inMidi = 0.0f;
        float outMidi = 0.0f;

        /** 1 = la sortie doit valoir exactement outMidi (note imposée) ; 0 = la
            correction est une simple transposition et la voix garde ses
            micro-variations. */
        float pin = 0.0f;

        /** Note visée dans la gamme, transposition comprise. */
        float noteMidi = 0.0f;

        /** Le vibrato créé à cet instant, de -1 à 1 (enveloppe comprise) : le volume et le timbre le suivent. */
        float vibratoShape = 0.0f;
    };

    void reset() noexcept;
    /** aheadHz : la hauteur de la voix quelques ms plus loin, quand le moteur la connaît déjà (HQ), sinon 0.
        clarity : netteté de la mesure (1 = voix parfaitement périodique ; une consonne voisée, un souffle, moins). */
    Output process (bool voiced, double frequencyHz, double dt, const CorrectorParams&, double aheadHz = 0.0, float clarity = 1.0f) noexcept;

    static int nearestNote (double midi, std::uint16_t mask) noexcept;


private:
    void chooseNote (double judged, double hysteresis, std::uint16_t mask) noexcept;
    static int pickSnapNote (int current, double judged, double ahead, double hysteresis, std::uint16_t mask) noexcept;
    double snapMargin (double base, double judged, int current, double dt, std::uint16_t mask) noexcept;
    void noteSwitched (int from) noexcept;
    void shiftOctaves (double semitones) noexcept;
    double steadiedJudge (double judged, double wanted, double dt) noexcept;
    double createdVibrato (double dt, const VibratoParams&) noexcept;
    Output finish (double pitch, double outMidi, float pin) noexcept;

    bool active = false;
    double silentFor = 1.0e9;
    int target = 0;
    int snapTarget = 0;          // la note que fait entendre SNAP (Retune 0 et en dessous)
    int shownNote = 0;           // la note visée annoncée (affichage, vocodeur)
    int leftNote = -1000;        // la dernière note quittée par SNAP / HARD TUNE...
    double sinceSwitch = 1.0e9;  // ... et depuis quand
    double phraseTime = 0.0;     // depuis le début de la phrase
    double closerTime = 0.0;     // depuis quand la voix est plus près d'une autre note que celle jouée
    double voiceNearerTime = 0.0; // depuis quand la voix elle-même est nettement plus près d'une autre note...
    int voiceNearerNote = -1000;  // ... laquelle
    double attackRate = 0.0;      // vitesse de la voix à l'attaque (demi-tons par seconde)
    double attackLast = 0.0;
    double scoop = 0.0;           // 1 : l'attaque glisse encore vers sa note, elle passe telle quelle
    std::array<double, 64> trendRing {};   // la voix (judgedSnap) des dernières trames : où va-t-elle ?
    int trendCount = 0;
    double trend = 0.0;           // chemin fait par la voix en trendWindow
    bool trendCounts = false;
    double pastTime = 0.0;        // depuis quand la voix est passée de l'autre côté du milieu, sans revenir
    int pastNote = -1000;
    double held = 0.0;           // depuis quand la note visée n'a pas changé
    double murky = 0.0;          // 0 = voix nette, 1 = mesure trouble (consonne voisée, souffle) : la note jouée tient
    std::array<double, 5> lastWanted {};  // dernières mesures de la voix, telles quelles
    int wantedCount = 0;
    bool distrust = false;       // une mesure trouble a sauté loin de la voix : elle passe telle quelle jusqu'à ce qu'on la croie
    double trustFrom = 0.0, trustTime = 0.0;   // la hauteur lue depuis, et depuis quand elle tient
    double rough = 0.0;          // gigue de la mesure (demi-tons, d'une trame à l'autre, hors mouvement régulier)

    void resetCentre (double pitch) noexcept;
    void updateCentre (double pitch, double dt) noexcept;
    void varyVibrato() noexcept;

    double quick = 0.0;          // hauteur à peine lissée (gigue du détecteur ôtée)
    double fast = 0.0;           // ... moins lissée encore : la décision de note de SNAP et HARD TUNE

    // Centre de la note (vibrato ôté) : moyenne de la voix sur une période de
    // vibrato, repartie de zéro dès que la voix s'en écarte trop pour que ce
    // soit du vibrato (un changement de note) : il ne traîne jamais derrière elle.
    static constexpr int centreSize = 256;
    std::array<double, centreSize> centreRing {};
    int centreWrite = 0, centreCount = 0;
    double centreSum = 0.0, centre = 0.0;
    std::array<double, 8> recent {};     // dernières valeurs de `quick` : vitesse de la voix
    int recentIndex = 0, recentCount = 0;
    double velocity = 0.0;       // vitesse signée de la voix (demi-tons par seconde)
    double velocityAt = 0.0;     // ... mesurée là (milieu de sa fenêtre)
    std::array<double, 48> riseSpeed {}, riseTravel {};   // glissé en cours, en accélérant : vitesse -> chemin fait
    int riseCount = 0;
    void rememberRise (double speed, double travel) noexcept;
    double travelAtRise (double speed) const noexcept;

    // Transitions : quand la voix quitte sa note pour une autre, la correction
    // se fige (la sortie glisse comme la voix) puis reprend à l'arrivée.
    bool gliding = false;
    double glideHold = 0.0, glideTime = 0.0, swing = 0.0, excursion = 0.0, resumeTime = 1.0, anchor = 0.0;
    int bandNote = 0, glideDirection = 1, departNote = 0;
    double bandTime = 0.0, calmTime = 0.0, glideSpeed = 0.0, stillTime = 0.0, stillFrom = 0.0;
    bool turned = false;
    double settled = 0.0;        // depuis quand la voix est posée loin du centre
    double shiftA = 0.0, shift = 0.0;     // correction en cours (demi-tons), deux pôles

    // vibrato créé
    double vibPhase = 0.0, vibTime = 0.0, vibRateScale = 1.0, vibDepthScale = 1.0, vibShapeNow = 0.0;
    std::uint32_t seed = 0x9e3779b9u;

    float lastIn = 0.0f;
    float lastOut = 0.0f;
    float lastNote = 0.0f;
};

} // namespace onirique::tune
