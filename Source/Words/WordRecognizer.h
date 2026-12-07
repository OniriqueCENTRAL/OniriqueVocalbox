#pragma once

#include <juce_core/juce_core.h>
#include <functional>
#include <memory>
#include <vector>

/*  MOTS : la reconnaissance des mots de la voix (whisper.cpp, modèle « small » multilingue livré dans le plugin). Tout se
    passe sur l'ordinateur : ni serveur, ni envoi.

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

// le modèle est-il là (livré dans le plugin) et le processeur peut-il le faire tourner ; vide : oui, sinon la raison
juce::String cannotRunReason();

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

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace onirique::words
