#include "WordRecognizer.h"
#include "whisper.h"

#include <atomic>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>

#if JUCE_WINDOWS
 #define WIN32_LEAN_AND_MEAN
 #define NOMINMAX
 #include <windows.h>
#endif

namespace onirique::words
{
namespace
{
const char* const kModelName = "ggml-small-q5_1.bin";

// le modèle : Windows, dans le plugin même (ressource lue en place, rien n'est écrit sur le disque) ; Mac, dans
// Contents/Resources ; sinon à côté du binaire
struct ModelBytes { const void* data = nullptr; size_t size = 0; juce::File file; };

ModelBytes findModel()
{
    ModelBytes m;
   #if JUCE_WINDOWS
    auto h = (HMODULE) juce::Process::getCurrentModuleInstanceHandle();
    if (HRSRC res = FindResourceW (h, L"WHISPER_MODEL", MAKEINTRESOURCEW (10)))   // 10 = RT_RCDATA
    {
        const DWORD size = SizeofResource (h, res);
        if (HGLOBAL g = LoadResource (h, res))
            if (const void* bytes = LockResource (g); bytes != nullptr && size > 1000000) { m.data = bytes; m.size = size; return m; }
    }
   #endif
    const auto bin = juce::File::getSpecialLocation (juce::File::currentExecutableFile).getParentDirectory();
    for (const auto& f : { bin.getSiblingFile ("Resources").getChildFile (kModelName), bin.getChildFile (kModelName),
                           bin.getChildFile ("Resources").getChildFile (kModelName),
                           juce::File::getSpecialLocation (juce::File::commonApplicationDataDirectory).getChildFile ("Onirique/models").getChildFile (kModelName) })
        if (f.existsAsFile() && f.getSize() > 1000000) { m.file = f; return m; }
    return m;
}

// l'énergie par trame de 10 ms (RMS)
std::vector<float> frameRms (const std::vector<float>& x)
{
    const int hop = kRate / 100;
    std::vector<float> e ((x.size() + (size_t) hop - 1) / (size_t) hop, 0.0f);
    for (size_t f = 0; f < e.size(); ++f)
    {
        double s = 0.0;
        const size_t a = f * (size_t) hop, b = std::min (x.size(), a + (size_t) hop);
        for (size_t i = a; i < b; ++i) s += (double) x[i] * x[i];
        e[f] = (float) std::sqrt (s / (double) std::max<size_t> (1, b - a));
    }
    return e;
}

// le texte d'un mot : sans espaces ni ponctuation autour (l'apostrophe du milieu reste : « m'a »)
juce::String cleanWord (const juce::String& raw)
{
    auto t = raw.trim();
    int a = 0, b = t.length();
    while (a < b && ! juce::CharacterFunctions::isLetterOrDigit (t[a])) ++a;
    while (b > a && ! juce::CharacterFunctions::isLetterOrDigit (t[b - 1])) --b;
    return t.substring (a, b);
}

struct Run
{
    std::atomic<bool>* cancel = nullptr;
    std::atomic<float>* progress = nullptr;
    juce::Thread* thread = nullptr;
};

// les mots d'un passage (temps dans le passage), sans les silences ni les mots inventés sur un blanc, recalés sur l'énergie
bool recognise (whisper_context* ctx, const std::vector<float>& x, Run& run, std::vector<Word>& out)
{
    out.clear();
    const double len = (double) x.size() / kRate;
    if (x.size() < (size_t) (kRate / 2)) return true;   // moins d'une demi-seconde : rien à reconnaître

    auto p = whisper_full_default_params (WHISPER_SAMPLING_BEAM_SEARCH);
    // peu de cœurs : le DAW garde les siens (le passage suivant attend, rien ne presse)
    p.n_threads = juce::jlimit (2, 4, juce::SystemStats::getNumCpus() / 4);
    p.language = "auto";
    p.translate = false;
    p.print_progress = p.print_realtime = p.print_timestamps = p.print_special = false;
    p.token_timestamps = true;
    p.max_len = 1;
    p.split_on_word = true;
    p.suppress_blank = true;
    p.no_speech_thold = 0.6f;
    p.beam_search.beam_size = 3;
    p.progress_callback = [] (whisper_context*, whisper_state*, int pct, void* user)
    { static_cast<Run*> (user)->progress->store ((float) pct * 0.01f); };
    p.progress_callback_user_data = &run;
    p.abort_callback = [] (void* user)
    {
        auto& r = *static_cast<Run*> (user);
        return r.cancel->load() || r.thread->threadShouldExit();
    };
    p.abort_callback_user_data = &run;

    if (whisper_full (ctx, p, x.data(), (int) x.size()) != 0) return false;

    const auto e = frameRms (x);
    std::vector<float> sorted (e);
    std::sort (sorted.begin(), sorted.end());
    const float loud = sorted.empty() ? 0.0f : sorted[(size_t) ((double) (sorted.size() - 1) * 0.95)];
    const float floorRms = loud * 0.01f;   // -40 dB sous les passages forts : un « mot » plus faible est inventé sur un blanc
    const int nf = (int) e.size();
    auto frameOf = [] (double s) { return (int) std::floor (s * 100.0); };
    auto valley = [&] (double from, double to)   // la trame la plus calme entre deux temps (secondes, dans le passage)
    {
        const int a = juce::jlimit (0, nf - 1, frameOf (from)), b = juce::jlimit (0, nf - 1, frameOf (to));
        int best = a;
        for (int f = a; f <= b; ++f) if (e[(size_t) f] < e[(size_t) best]) best = f;
        return best;
    };

    const int ns = whisper_full_n_segments (ctx);
    for (int i = 0; i < ns; ++i)
    {
        const auto text = cleanWord (juce::String::fromUTF8 (whisper_full_get_segment_text (ctx, i)));
        if (text.isEmpty()) continue;
        double t0 = (double) whisper_full_get_segment_t0 (ctx, i) * 0.01, t1 = (double) whisper_full_get_segment_t1 (ctx, i) * 0.01;
        t0 = juce::jlimit (0.0, len, t0);
        t1 = juce::jlimit (t0, len, t1);
        double s = 0.0;
        const int fa = juce::jlimit (0, nf - 1, frameOf (t0)), fb = juce::jlimit (fa, nf - 1, frameOf (t1));
        for (int f = fa; f <= fb; ++f) s += (double) e[(size_t) f] * e[(size_t) f];
        if ((float) std::sqrt (s / (double) (fb - fa + 1)) < floorRms) continue;
        // calage : le début au creux d'énergie juste avant, la fin au creux juste après (le modèle donne ±0,1 s)
        const int va = valley (t0 - 0.12, t0 + 0.04), vb = valley (t1 - 0.04, t1 + 0.15);
        Word w;
        w.text = text;
        w.start = (double) va * 0.01;
        w.end = std::max (w.start + 0.05, (double) (vb + 1) * 0.01);
        out.push_back (w);
    }
    // pas de chevauchement : un mot finit où le suivant commence
    for (size_t i = 0; i + 1 < out.size(); ++i)
    {
        if (out[i + 1].start < out[i].start + 0.04) out[i + 1].start = out[i].start + 0.04;
        if (out[i].end > out[i + 1].start) out[i].end = out[i + 1].start;
    }
    out.erase (std::remove_if (out.begin(), out.end(), [] (const Word& w) { return w.end - w.start < 0.03; }), out.end());
    return true;
}
} // namespace

juce::String cannotRunReason()
{
   #if JUCE_WINDOWS   // ggml y est compilé pour AVX2 (Mac : code générique, rien à vérifier)
    if (! juce::SystemStats::hasAVX2() || ! juce::SystemStats::hasFMA3())
        return juce::String::fromUTF8 ("Ton processeur est trop ancien pour reconnaître les mots (il lui manque AVX2).");
   #elif JUCE_MAC   // ggml est compilé pour macOS 10.15 (voir CMakeLists) : on ne l'appelle pas avant
    if (juce::SystemStats::getOperatingSystemType() < juce::SystemStats::MacOSX_10_15)
        return juce::String::fromUTF8 ("MOTS demande macOS 10.15 (Catalina) ou plus récent.");
   #endif
    const auto m = findModel();
    if (m.data == nullptr && ! m.file.existsAsFile())
        return juce::String::fromUTF8 ("Le modèle des mots manque dans cette installation : réinstalle VOCALBOX depuis ONIRIQUE CENTRAL.");
    return {};
}

//==============================================================================
struct Engine::Impl : public juce::Thread
{
    Impl() : juce::Thread ("ONIRIQUE MOTS") { startThread (juce::Thread::Priority::low); }
    ~Impl() override
    {
        signalThreadShouldExit();
        cancelCurrent.store (true);
        cv.notify_all();
        stopThread (20000);
        if (ctx != nullptr) whisper_free (ctx);
    }

    void run() override
    {
        static std::once_flag quiet;
        std::call_once (quiet, [] { whisper_log_set ([] (ggml_log_level, const char*, void*) {}, nullptr); });
        auto idleSince = juce::Time::getMillisecondCounterHiRes();
        while (! threadShouldExit())
        {
            Job job;
            {
                std::unique_lock<std::mutex> l (m);
                cv.wait_for (l, std::chrono::seconds (2), [this] { return ! queue.empty() || threadShouldExit(); });
                if (threadShouldExit()) break;
                if (queue.empty())
                {
                    // une minute sans travail : le modèle rend sa mémoire
                    if (ctx != nullptr && juce::Time::getMillisecondCounterHiRes() - idleSince > 60000.0) { whisper_free (ctx); ctx = nullptr; }
                    continue;
                }
                job = std::move (queue.front());
                queue.pop_front();
                current = job.owner;
                currentForgotten = false;
                cancelCurrent.store (false);
                progress.store (0.0f);
            }

            std::vector<Word> words;
            juce::String error = cannotRunReason();
            bool ok = error.isEmpty();
            if (ok && ctx == nullptr)
            {
                const auto model = findModel();
                auto cp = whisper_context_default_params();
                cp.use_gpu = false;
                cp.flash_attn = false;
                ctx = model.data != nullptr ? whisper_init_from_buffer_with_params (const_cast<void*> (model.data), model.size, cp)
                                            : whisper_init_from_file_with_params (model.file.getFullPathName().toRawUTF8(), cp);
                if (ctx == nullptr) { ok = false; error = juce::String::fromUTF8 ("Le modèle des mots n'a pas pu se charger (mémoire pleine ?)."); }
            }
            if (ok)
            {
                Run r { &cancelCurrent, &progress, this };
                ok = recognise (ctx, job.audio, r, words);
                if (! ok && ! cancelCurrent.load() && ! threadShouldExit()) error = juce::String::fromUTF8 ("La reconnaissance des mots a échoué.");
                for (auto& w : words) { w.start += job.start; w.end += job.start; }
            }
            job.audio = {};

            {
                std::lock_guard<std::mutex> d (deliver);
                bool skip;
                { std::lock_guard<std::mutex> l (m); skip = currentForgotten || threadShouldExit(); current = nullptr; progress.store (-1.0f); }
                if (! skip && job.done) job.done (ok, std::move (words), error);
            }
            idleSince = juce::Time::getMillisecondCounterHiRes();
        }
    }

    void submit (Job&& j)
    {
        { std::lock_guard<std::mutex> l (m); queue.push_back (std::move (j)); }
        cv.notify_all();
    }

    void forget (const void* owner)
    {
        std::lock_guard<std::mutex> d (deliver);   // attend une livraison en cours
        std::lock_guard<std::mutex> l (m);
        queue.erase (std::remove_if (queue.begin(), queue.end(), [owner] (const Job& j) { return j.owner == owner; }), queue.end());
        if (current == owner) { currentForgotten = true; cancelCurrent.store (true); }
    }

    float progressOf (const void* owner) const
    {
        std::lock_guard<std::mutex> l (m);
        return current == owner ? progress.load() : -1.0f;
    }

    mutable std::mutex m;
    std::mutex deliver;
    std::condition_variable cv;
    std::deque<Job> queue;
    const void* current = nullptr;
    bool currentForgotten = false;
    std::atomic<bool> cancelCurrent { false };
    std::atomic<float> progress { -1.0f };
    whisper_context* ctx = nullptr;
};

Engine::Engine() : impl (std::make_unique<Impl>()) {}
Engine::~Engine() = default;
void Engine::submit (Job&& j) { impl->submit (std::move (j)); }
void Engine::forget (const void* owner) { impl->forget (owner); }
float Engine::progressOf (const void* owner) const { return impl->progressOf (owner); }
} // namespace onirique::words
