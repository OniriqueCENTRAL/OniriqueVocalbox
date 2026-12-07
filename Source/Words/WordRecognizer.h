#pragma once

#include <juce_core/juce_core.h>
#include <functional>
#include <memory>
#include <vector>

/*  MOTS : la reconnaissance des mots de la voix (whisper.cpp, modèle « small » multilingue). Tout se passe sur l'ordinateur :
    la voix n'est envoyée nulle part. Le modèle (190 Mo) n'est pas dans le plugin : il est téléchargé une seule fois, au premier
    module MOTS, vérifié, et gardé pour toutes les versions.

    UN SEUL moteur pour tout le DAW (toutes les VOCALBOX ouvertes) : un fil de basse priorité qui traite un passage à la fois,
    avec peu de cœurs, pour que le son et l'interface ne sentent rien. Le modèle est chargé au premier passage et libéré
    après une minute sans travail. */
namespace onirique::words
{
constexpr int kRate = 16000;   // la cadence que lit le modèle

// un mot reconnu, ses temps sur la ligne de temps du DAW (secondes), son effet (0 : aucun) et son intensité (0..1)
struct Word
{
    double start = 0.0, end = 0.0;
    juce::String text;
    int fx = 0;
    float amount = 0.7f;
};

// cet ordinateur peut-il faire tourner la reconnaissance (processeur, système) ; vide : oui, sinon la raison
juce::String cannotRunReason();
// où le modèle est rangé une fois téléchargé
juce::File modelFile();

struct ModelStatus
{
    enum State { missing = 0, downloading, ready, failed };
    State state = missing;
    float progress = -1.0f;   // 0..1 pendant le téléchargement, -1 inconnu
    juce::String error;
};

// un passage à reconnaître (16 kHz, mono), où il commence sur la ligne de temps ; done est appelé SUR LE FIL DU MOTEUR
struct Job
{
    const void* owner = nullptr;
    double start = 0.0;
    std::vector<float> audio;
    std::function<void (bool ok, std::vector<Word>&&, const juce::String& error)> done;
};

class Engine
{
public:
    Engine();
    ~Engine();
    void submit (Job&&);
    // le propriétaire s'en va : ses passages en attente sont oubliés, celui en cours est interrompu ; au retour, plus aucun
    // done ne sera appelé pour lui
    void forget (const void* owner);
    // la part du passage en cours (0..1) pour ce propriétaire, -1 s'il n'a rien en cours
    float progressOf (const void* owner) const;
    // le modèle : son état, et son téléchargement (une fois, en fond ; sans effet s'il est là ou déjà en route)
    ModelStatus modelStatus() const;
    bool modelReady() const noexcept;
    void requestModel();

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace onirique::words
