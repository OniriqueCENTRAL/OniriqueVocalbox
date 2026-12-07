#pragma once

#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>

#include "License/LicenseGuard.h"
#include "Parameters.h"
#include "Modules.h"
#include "DSP/ModularChain.h"
#include "DSP/SpectrumTap.h"
#include "StockPresets.h"
#include "Words/WordTrack.h"
#include <map>

class OniriqueVocalBoxAudioProcessor : public juce::AudioProcessor,
                                       private juce::AudioProcessorValueTreeState::Listener,
                                       private juce::AsyncUpdater,
                                       private juce::Timer
{
public:
    OniriqueVocalBoxAudioProcessor();
    ~OniriqueVocalBoxAudioProcessor() override;

    int getOversamplingOrder() const noexcept { return osNow; }

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    /* Identité VST3 : le code fabricant « Onir », celui du plugin depuis sa sortie (tous les projets le cherchent sous ce
       nom). La version publiée du 2 au 6 décembre 2026 avait le code « Onrq » : on la déclare compatible, pour que les
       projets enregistrés avec elle retrouvent aussi le plugin dans les DAW qui lisent cette compatibilité. */
    struct Vst3Identity : juce::VST3ClientExtensions
    {
        std::vector<InterfaceId> getCompatibleClasses() const override
        {
            const auto onrq = convertJucePluginId (0x4f6e7271u /* Onrq */, (uint32_t) JucePlugin_PluginCode);
           #if JUCE_WINDOWS
            // JUCE 8.0.6 écrit ces identifiants octet par octet dans moduleinfo.json ; sous Windows, l'ordre COM des huit
            // premiers octets donne alors une chaîne que le DAW lit de travers. La même UID dans l'ordre du texte en plus :
            // la chaîne écrite est la bonne (l'autre entrée ne correspond à aucun plugin et reste sans effet).
            auto text = onrq;
            std::reverse (text.begin(), text.begin() + 4);
            std::reverse (text.begin() + 4, text.begin() + 6);
            std::reverse (text.begin() + 6, text.begin() + 8);
            return { onrq, text };
           #else
            return { onrq };
           #endif
        }
    } vst3Identity;
    juce::VST3ClientExtensions* getVST3ClientExtensions() override { return &vst3Identity; }

    // Le bypass du DAW pilote directement le paramètre "Bypass" (fondu propre + latence alignée)
    juce::AudioProcessorParameter* getBypassParameter() const override { return apvts.getParameter (onirique::ids::bypass); }

    const juce::String getName() const override { return "ONIRIQUE VOCALBOX"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    juce::AudioProcessorValueTreeState apvts;
    /** Les presets d'usine et ceux de l'utilisateur, la comparaison A/B : ce que montre la barre du haut. */
    onirique::PresetBank presets { apvts, "VocalBox", onirique::vocalbox::stockPresets(), onirique::vocalbox::tagNames(),
                                   onirique::vocalbox::notStored() };
    onirique::SpectrumTap inputTap, outputTap;   // analyseur : entrée et sortie du plugin (mono)

    // ---- la chaîne, côté interface (thread de l'interface)
    onirique::modules::Chain getChain() const;
    void setChain (const onirique::modules::Chain&);
    /** Ajoute un module (exemplaire libre suivant) en fin de chaîne, réglages d'usine, allumé ; rend son code (0 : plus de place). */
    int addModule (int type);
    void removeModule (int code);
    void moveModule (int fromIndex, int toIndex);
    onirique::ChainModule* module (int code) const noexcept
    {
        return chain.module (onirique::modules::typeOf (code), onirique::modules::instanceOf (code));
    }
    juce::RangedAudioParameter* param (const char* id, int instance) const { return apvts.getParameter (onirique::ids::inst (id, instance)); }

    // lus par l'éditeur (thread GUI) : crête de sortie depuis le dernier appel, correction d'Auto Gain
    float consumeOutputPeak() noexcept { return outPeak.exchange (0.0f); }
    float getAutoGainDb() const noexcept { return autoGainDbShown.load(); }
    float consumeInputLevel (int c) noexcept  { return chain.consumeInputLevel (c); }
    float consumeOutputLevel (int c) noexcept { return chain.consumeOutputLevel (c); }
    double getHostBpm() const noexcept { return hostBpm.load(); }

    // écoute d'une bande de l'EQ paramétrique : vraie seulement pendant qu'on tient une bande
    std::atomic<bool> peqListenHold { false };

    // AUTO MIX : la prise écoutée (mono, 10 s de voix ; les blocs silencieux ne comptent pas)
    void startCapture() noexcept { capPos.store (0); capturing.store (capLen > 0, std::memory_order_release); }
    void stopCapture() noexcept { capturing.store (false); }
    float captureProgress() const noexcept { return capLen > 0 ? (float) capPos.load() / (float) capLen : 0.0f; }
    bool captureDone() const noexcept { return capLen > 0 && capPos.load (std::memory_order_acquire) >= capLen; }
    // à lire seulement quand captureDone() (le thread audio n'y écrit plus)
    const std::vector<float>& capturedTake() const noexcept { return capBuf; }
    double captureRate() const noexcept { return currentRate; }

    // L'APPRENTISSAGE (seulement si l'utilisateur l'a allumé, menu ⋯) : le mix monté par AUTO MIX attend sa note
    // (👍 / 👎) ou 10 minutes de retouches, puis part au serveur, anonyme, sans audio. Thread de l'interface.
    void learnArm (juce::var payload, std::vector<std::pair<juce::String, float>> applied);
    bool learnPending() const noexcept { return learnPayload.isObject(); }
    void learnSend (int rating);   // -1, 0 (pas de note), +1 : avec les retouches, puis oublié
    // le retour d'un mix pas encore parti, quand l'utilisateur demande un NOUVEAU MIX (ou en essaie un autre) : il part tel
    // quel, avant que la chaîne ne change (ses retouches sont encore là)
    void learnFlush (const char* why) { if (learnPending()) { learnPayload.getDynamicObject()->setProperty ("ended", why); learnSend (0); } }
    // une retouche dite en mots après le mix (« moins de réverbe ») : jointe au retour, c'est ce qui apprend le plus au cerveau
    void learnRefine (const juce::String& text)
    {
        if (! learnPayload.isObject()) return;
        auto arr = learnPayload["refine"];
        if (! arr.isArray()) { learnPayload.getDynamicObject()->setProperty ("refine", juce::Array<juce::var>()); arr = learnPayload["refine"]; }
        if (auto* a = arr.getArray(); a != nullptr && a->size() < 12) a->add (text.substring (0, 200));
    }
    // MOTS : la voix gardée en fond pendant que le DAW joue, ses mots reconnus au fil du mix, leurs effets (thread de
    // l'interface ; voir Words/WordTrack.h)
    onirique::words::Track& wordTrack() noexcept { return *words; }
    double playheadSeconds() const noexcept { return playSeconds.load (std::memory_order_relaxed); }
    bool isHostPlaying() const noexcept { return hostPlaying.load (std::memory_order_relaxed); }

    // AUTO MIX vient de monter la chaîne : l'interface ouvre l'écran AUTO MIX (les macros, affiner en mots)
    std::atomic<bool> showMixPage { false };

    // LES HABITUDES (Habits.h, sur l'ordinateur seulement) : AUTO MIX vient de monter la chaîne, la retouche de l'utilisateur
    // sera suivie ; habitOffer : la page AUTO MIX peut proposer la correction habituelle. Thread de l'interface.
    void habitArm();
    // COMPARER (bouton du haut) : la prise brute au volume du mix
    void setCompare (bool on) noexcept { chain.compare.store (on); if (on) compareCount.fetch_add (1); }
    bool isComparing() const noexcept { return chain.compare.load(); }
    std::atomic<bool> habitOffer { false };

    // LE POURQUOI de chaque module monté par AUTO MIX (sa ligne du compte rendu), gardé avec le projet ; oublié quand le
    // module quitte la chaîne. Thread de l'interface.
    void setWhy (const std::map<int, juce::String>& w);
    juce::String whyOf (int code) const;

    // ONR Neural Learning, les propositions de la page AUTO MIX après un mix (thread de l'interface) :
    // offerVoice : la voix mesurée du cerveau qui ressemble à la prise ; offerChain : la chaîne de la communauté (validée)
    // d'un artiste demandé. L'interface les lit une fois. onRemix / onApplyChain : l'écran de départ refait le mix (même prise).
    juce::String offerVoice;
    juce::var offerChain;
    std::function<void (const juce::String&)> onRemix;
    std::function<void (const juce::var&)> onApplyChain;
    juce::String lastRequest;          // la demande du dernier AUTO MIX, et ses artistes reconnus (MixPage, partage)
    juce::StringArray lastArtists;
    // la chaîne telle qu'elle est (types, exemplaires, tous les réglages) : PARTAGER À LA COMMUNAUTÉ
    juce::var chainSnapshot() const;
    // MON PROFIL : monte la chaîne habituelle de l'utilisateur (Habits.h), chaque module avec ses réglages habituels s'il en a
    bool buildUsualChain();
    // LA BIBLIOTHÈQUE : monte une chaîne de la communauté (modules, exemplaires, réglages) à la place de la chaîne actuelle
    bool loadCommunityChain (const juce::var& chain);

private:
    std::atomic<float>* pBypass = nullptr;
    std::atomic<float>* pOversampling = nullptr;
    std::atomic<double> hostBpm { 120.0 };

    // le suréchantillonnage change la latence : la chaîne est reconfigurée sur le thread de l'interface (audio suspendu le
    // temps du changement), puis la nouvelle latence est annoncée au DAW
    void parameterChanged (const juce::String&, float) override { triggerAsyncUpdate(); }
    void handleAsyncUpdate() override;
    void configureChain (double sampleRate);
    // la chaîne change : sa latence est annoncée au DAW (thread de l'interface)
    void timerCallback() override;
    int osNow = 3;
    double currentRate = 0.0;

    onirique::ModularChain chain { apvts, hostBpm, peqListenHold };
    std::atomic<float> outPeak { 0.0f }, autoGainDbShown { 0.0f };
    std::vector<float> capBuf;
    juce::var learnPayload;
    std::vector<std::pair<juce::String, float>> learnApplied;   // les réglages posés par AUTO MIX
    double learnAt = 0.0;
    // habitudes : l'état de chaque module à son arrivée dans la chaîne (on ne retient que ce que l'utilisateur a touché),
    // la dernière empreinte écrite, et la chaîne d'AUTO MIX de référence
    void habitTick (bool now);
    std::map<juce::String, float> habitSnapshot (int type, int k) const;
    std::map<int, std::map<juce::String, float>> habitArrival, habitWritten;
    std::map<int, std::map<juce::String, float>> habitMixBase;   // la chaîne d'AUTO MIX telle qu'il l'a montée
    onirique::modules::Chain habitChain {};
    juce::int64 habitSession = juce::Time::currentTimeMillis(), habitMixId = 0;
    int habitRole = -1, habitCompares = 0;      // le rôle du mix suivi, et COMPARER déjà compté avant lui
    bool habitStarted = false;                  // la chaîne trouvée à l'ouverture (projet rouvert) : pas une construction
    onirique::modules::Chain habitStartChain {};
    std::vector<int> habitChainWritten;
    bool manualChainPending = false;            // une chaîne construite à la main dans cette séance (pour ONR Neural Learning)
    std::atomic<int> compareCount { 0 };        // COMPARER allumé, depuis l'ouverture
    onirique::modules::Chain learnChain {};     // la chaîne montée par AUTO MIX (ce que l'utilisateur en garde)
    int learnCompares = 0;
    juce::var learnFinal();                     // le retour complet (retouches, ce qui est gardé), prêt à partir
    void sendPendingFromDisk();                 // un retour gardé à la fermeture du projet part à l'ouverture suivante
    int habitTicks = 0;
    juce::ThreadPool learnPool { 1 };   // l'envoi, hors de l'interface ; attendu à la fermeture
    std::atomic<int> capPos { 0 };
    std::atomic<bool> capturing { false };
    int capLen = 0;
    // MOTS (la capture avant le suivi : le suivi part le premier)
    onirique::words::Capture wordCapture;
    std::unique_ptr<onirique::words::Track> words;
    std::atomic<double> playSeconds { 0.0 };
    std::atomic<bool> hostPlaying { false };

public:
    /** Licence ONIRIQUE (acheté, essai, démo) : voir License/LicenseGuard.h. */
    onirique::license::Guard license { "vocalbox" };
    /** La licence d'ONIRIQUE OPTOBOX : le module OPTOBOX (une extension) n'agit que si elle est achetée ou dans l'abonnement. */
    onirique::license::Guard optoboxLicense { "onirique-optobox" };
    void checkOptobox();

private:
    int optoboxTicks = 0;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (OniriqueVocalBoxAudioProcessor)
};
