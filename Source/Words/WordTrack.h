#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_data_structures/juce_data_structures.h>
#include "WordRecognizer.h"
#include <array>
#include <atomic>
#include <memory>
#include <mutex>

/*  MOTS : la voix gardée en fond et ses mots.

    Capture (fil audio) : pendant que le DAW joue, la voix qui ENTRE dans VOCALBOX est rangée à 16 kHz (entiers 16 bits) par
    secondes de la ligne de temps, avec son enveloppe par trame de 10 ms. Quelques multiplications par échantillon, aucune
    allocation : les blocs d'une seconde sont préparés d'avance par le fil de l'interface.

    Track (fil de l'interface) : l'aperçu de toute la prise (enveloppe, ce qui a été entendu, ce qui est déjà reconnu), les
    mots et leurs effets. Toutes les 100 ms il range ce que la capture a reçu, repère une prise changée (enveloppe différente
    au même endroit : ce passage sera reconnu de nouveau) et confie au moteur le passage suivant à reconnaître, quand la
    lecture l'a dépassé. Les mots arrivent donc pendant que l'utilisateur mixe ; la page MOTS les trouve prêts. */
namespace onirique::words
{
class Capture
{
public:
    static constexpr int kBlock = kRate;        // une seconde
    static constexpr int kHop = kRate / 100;    // une trame : 10 ms
    static constexpr int kFrames = 100;
    static constexpr int kMaxBlocks = 1200;     // 20 minutes entendues
    static constexpr int kMaxSeconds = 4 * 3600;

    struct Block
    {
        int sec = -1;
        int16_t pcm[kBlock] {};
        uint8_t env[kFrames] {};     // crête de la trame (0 = -90 dB, 255 = 0 dB)
        uint8_t heard[kFrames] {};   // trame entendue dans cette séance
        std::atomic<uint32_t> writes { 0 };
    };

    Capture() { std::fill (slotOf.begin(), slotOf.end(), (int16_t) -1); }

    // fil de l'interface (prepareToPlay)
    void prepare (double rate)
    {
        fs = rate;
        const double fc = std::min (7000.0, 0.45 * rate);
        // passe-bas de Butterworth d'ordre 4 (deux cellules) avant de descendre à 16 kHz
        for (int k = 0; k < 2; ++k)
            lp[k] = juce::IIRCoefficients::makeLowPass (rate, fc, k == 0 ? 0.5412 : 1.3066);
        for (auto& f : flt) f.reset();
        for (int k = 0; k < 2; ++k) flt[k].setCoefficients (lp[k]);
        prevT = -1;
    }

    /*  Fil audio. timeline : la position (échantillons de l'hôte) du premier échantillon du bloc ; playing : le transport. */
    void push (const float* l, const float* r, int n, int64_t timeline, bool playing) noexcept
    {
        if (! playing || fs <= 0.0 || timeline < 0) { prevT = -1; commitFrame(); return; }
        const double ratio = (double) kRate / fs;
        for (int i = 0; i < n; ++i)
        {
            const int64_t t = timeline + i;
            float x = r != nullptr ? 0.5f * (l[i] + r[i]) : l[i];
            if (! std::isfinite (x)) x = 0.0f;
            x = flt[1].processSingleSampleRaw (flt[0].processSingleSampleRaw (x));
            if (t != prevT + 1) { commitFrame(); lastJ = (int64_t) std::floor ((double) t * ratio) - 1; }
            prevT = t;
            const auto j = (int64_t) std::floor ((double) t * ratio);
            if (j <= lastJ) continue;
            lastJ = j;
            write (j, x);
        }
    }

    // fil de l'interface : toujours quelques blocs d'avance (la capture n'alloue jamais)
    void refill()
    {
        const int u = used.load (std::memory_order_acquire);
        int a = allocated.load (std::memory_order_relaxed);
        while (a < kMaxBlocks && a < u + 30)
        {
            blocks[(size_t) a] = std::make_unique<Block>();
            allocated.store (++a, std::memory_order_release);
        }
    }

    // lecture (fil de l'interface, moteur) : le bloc de cette seconde, ou nullptr
    const Block* blockAt (int sec) const noexcept
    {
        if (sec < 0 || sec >= kMaxSeconds) return nullptr;
        const int b = slotOf[(size_t) sec];
        return b >= 0 && b < allocated.load (std::memory_order_acquire) ? blocks[(size_t) b].get() : nullptr;
    }
    int blockCount() const noexcept { return used.load (std::memory_order_acquire); }
    const Block* block (int i) const noexcept { return i >= 0 && i < used.load (std::memory_order_acquire) ? blocks[(size_t) i].get() : nullptr; }
    bool isFull() const noexcept { return full.load(); }
    // la dernière trame écrite (ligne de temps, trames de 10 ms) et l'heure de cette écriture
    int64_t lastFrame() const noexcept { return lastFrameWritten.load (std::memory_order_relaxed); }

private:
    void write (int64_t j, float x) noexcept
    {
        const int64_t frame = j / kHop;
        if (frame != curFrame) { commitFrame(); curFrame = frame; peak = 0.0f; }
        peak = std::max (peak, std::abs (x));
        const auto sec = (int) (j / kBlock);
        if (sec < 0 || sec >= kMaxSeconds) return;
        auto* b = blockFor (sec);
        if (b == nullptr) return;
        b->pcm[(size_t) (j % kBlock)] = (int16_t) juce::jlimit (-32767.0f, 32767.0f, x * 32767.0f);
    }

    void commitFrame() noexcept
    {
        if (curFrame < 0) return;
        const auto sec = (int) (curFrame / kFrames);
        if (auto* b = sec >= 0 && sec < kMaxSeconds ? blockFor (sec) : nullptr)
        {
            const float db = peak > 1.0e-6f ? 20.0f * std::log10 (peak) : -120.0f;
            const auto f = (size_t) (curFrame % kFrames);
            b->env[f] = (uint8_t) juce::jlimit (0.0f, 255.0f, (db + 90.0f) * (255.0f / 90.0f));
            b->heard[f] = 1;
            b->writes.fetch_add (1, std::memory_order_release);
            lastFrameWritten.store (curFrame, std::memory_order_relaxed);
        }
        curFrame = -1;
        peak = 0.0f;
    }

    Block* blockFor (int sec) noexcept
    {
        int b = slotOf[(size_t) sec];
        if (b >= 0) return blocks[(size_t) b].get();
        const int u = used.load (std::memory_order_relaxed);
        if (u >= allocated.load (std::memory_order_acquire)) { full.store (u >= kMaxBlocks); return nullptr; }
        blocks[(size_t) u]->sec = sec;
        used.store (u + 1, std::memory_order_release);
        slotOf[(size_t) sec] = (int16_t) u;
        return blocks[(size_t) u].get();
    }

    double fs = 0.0;
    juce::IIRCoefficients lp[2];
    juce::IIRFilter flt[2];
    int64_t prevT = -1, lastJ = -1, curFrame = -1;
    float peak = 0.0f;
    std::array<std::unique_ptr<Block>, kMaxBlocks> blocks;
    std::array<int16_t, kMaxSeconds> slotOf;
    std::atomic<int> used { 0 }, allocated { 0 };
    std::atomic<bool> full { false };
    std::atomic<int64_t> lastFrameWritten { -1 };
};

// un mot avec effet, tel que le module MOTS le lit (secondes de la ligne de temps)
struct Mark { double start = 0.0, end = 0.0; int fx = 0; float amount = 0.7f; };

class Track
{
public:
    explicit Track (Capture&);
    ~Track();

    // fil de l'interface, 10 fois par seconde : range la capture, confie le passage suivant au moteur, reçoit les mots
    // recognise = false : la voix est gardée, mais rien ne part au moteur (pas de module MOTS dans cette VOCALBOX)
    void tick (bool playing, bool recognise = true);
    // où joue le DAW (secondes), pour savoir quel passage est encore en cours d'écriture
    std::atomic<double> playhead { 0.0 };

    // ---- ce que montre la page MOTS (sous le verrou)
    juce::CriticalSection lock;
    std::vector<Word> words;                 // dans l'ordre
    std::vector<uint8_t> env, flags;         // par trame de 10 ms depuis le début de la ligne de temps
    enum Flag : uint8_t { heard = 1, done = 2 };
    int revision = 0;                        // change à chaque modification (l'interface redessine)

    // état du moteur : en cours (part du passage), mots en attente, message d'erreur
    bool busy() const noexcept { return inFlight; }
    float busyProgress() const;
    int pendingSeconds() const noexcept { return pendingSec; }
    juce::String error() const { const juce::ScopedLock l (lock); return lastError; }
    ModelStatus modelStatus() const { return engine->modelStatus(); }

    // ---- les effets (fil de l'interface)
    void setFx (const std::vector<int>& indices, int fx, float amount);
    void setAmount (const std::vector<int>& indices, float amount);
    void clearFx();
    std::function<void (std::vector<Mark>&&)> onMarks;   // le module MOTS reçoit les mots avec effet
    void pushMarks();

    // ---- avec le projet
    void save (juce::ValueTree& state) const;
    void load (const juce::ValueTree& state);

private:
    void syncCapture();
    void schedule (bool playing);
    void merge (int a, int b, std::vector<Word>&& fresh);

    Capture& capture;
    juce::SharedResourcePointer<Engine> engine;
    std::vector<uint32_t> seenWrites;
    bool inFlight = false;
    int pendingSec = 0;
    juce::String lastError;
    double errorAt = 0.0;
    // la réponse du moteur (son fil), relevée par tick()
    std::mutex inboxLock;
    bool inboxReady = false, inboxOk = false;
    int inboxA = 0, inboxB = 0;
    std::vector<Word> inbox;
    juce::String inboxError;
    std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>> (true);
};
} // namespace onirique::words
