#include "WordTrack.h"

namespace onirique::words
{
namespace
{
constexpr int kFramesPerSec = 100;
constexpr int kMinJob = 20 * kFramesPerSec, kMaxJob = 28 * kFramesPerSec;   // un passage : 20 à 28 s, coupé dans un creux
constexpr int kLive = 150;                       // 1,5 s derrière la lecture : encore en cours d'écriture
constexpr int kGap = 50;                         // un blanc de moins d'une demi-seconde ne coupe pas un passage
constexpr uint8_t kVoiced = (uint8_t) ((90.0f - 50.0f) * 255.0f / 90.0f);   // -50 dB

juce::String packBytes (const std::vector<uint8_t>& v)
{
    juce::MemoryOutputStream mo;
    {
        juce::GZIPCompressorOutputStream gz (mo, 9);
        gz.write (v.data(), v.size());
    }
    return mo.getMemoryBlock().toBase64Encoding();
}

std::vector<uint8_t> unpackBytes (const juce::String& s)
{
    juce::MemoryBlock mb;
    if (s.isEmpty() || ! mb.fromBase64Encoding (s)) return {};
    juce::MemoryInputStream mi (mb, false);
    juce::GZIPDecompressorInputStream gz (mi);
    juce::MemoryBlock out;
    gz.readIntoMemoryBlock (out);
    const auto* p = static_cast<const uint8_t*> (out.getData());
    return { p, p + out.getSize() };
}
} // namespace

Track::Track (Capture& c) : capture (c) {}

Track::~Track()
{
    engine->forget (this);   // au retour, le moteur ne nous rappellera plus
}

float Track::busyProgress() const { return engine->progressOf (this); }

void Track::tick (bool playing, bool recognise)
{
    capture.refill();
    syncCapture();

    bool ready = false, ok = false;
    int a = 0, b = 0;
    std::vector<Word> got;
    juce::String err;
    {
        std::lock_guard<std::mutex> l (inboxLock);
        if (inboxReady) { ready = true; ok = inboxOk; a = inboxA; b = inboxB; got = std::move (inbox); err = inboxError; inboxReady = false; }
    }
    if (ready)
    {
        inFlight = false;
        if (ok) merge (a, b, std::move (got));
        else if (err.isNotEmpty()) { const juce::ScopedLock l (lock); lastError = err; errorAt = juce::Time::getMillisecondCounterHiRes(); ++revision; }
    }
    if (! inFlight && recognise && cannotRunReason().isEmpty())
    {
        // le modèle d'abord (téléchargé une fois, en fond) : la voix continue d'être gardée en attendant
        if (engine->modelReady()) schedule (playing);
        else engine->requestModel();
    }
}

void Track::syncCapture()
{
    const int n = capture.blockCount();
    if ((int) seenWrites.size() < n) seenWrites.resize ((size_t) n, 0);
    for (int i = 0; i < n; ++i)
    {
        const auto* blk = capture.block (i);
        if (blk == nullptr) continue;
        const auto w = blk->writes.load (std::memory_order_acquire);
        if (w == seenWrites[(size_t) i] || blk->sec < 0) continue;
        seenWrites[(size_t) i] = w;
        const juce::ScopedLock l (lock);
        const size_t base = (size_t) blk->sec * kFramesPerSec;
        if (env.size() < base + kFramesPerSec) { env.resize (base + kFramesPerSec, 0); flags.resize (base + kFramesPerSec, 0); }
        int heardNow = 0, changed = 0;
        for (int f = 0; f < kFramesPerSec; ++f)
        {
            if (blk->heard[f] == 0) continue;
            ++heardNow;
            const size_t g = base + (size_t) f;
            // la prise a changé à cet endroit (une autre voix, une autre prise) : l'enveloppe ne ressemble plus
            if ((flags[g] & heard) != 0 && std::abs ((int) env[g] - (int) blk->env[f]) > 18) ++changed;
            env[g] = blk->env[f];
            flags[g] |= heard;
        }
        if (changed > std::max (10, heardNow / 4))
            for (int f = 0; f < kFramesPerSec; ++f) flags[base + (size_t) f] &= (uint8_t) ~done;   // à reconnaître de nouveau
        ++revision;
    }
}

void Track::schedule (bool playing)
{
    const juce::ScopedLock l (lock);
    if (! lastError.isEmpty() && juce::Time::getMillisecondCounterHiRes() - errorAt < 30000.0) return;   // pas d'acharnement
    const int nf = (int) flags.size();
    const auto live = capture.lastFrame();
    auto isLive = [&] (int f) { return playing && live >= 0 && (int64_t) f >= live - kLive; };

    // ce qui reste à reconnaître (affiché sur la page)
    int left = 0;
    for (int f = 0; f < nf; ++f) left += (flags[(size_t) f] & (heard | done)) == heard ? 1 : 0;
    pendingSec = left / kFramesPerSec;

    int a = 0;
    while (a < nf && (flags[(size_t) a] & (heard | done)) != heard) ++a;
    if (a >= nf) return;
    if (capture.blockAt (a / kFramesPerSec) == nullptr)
    {
        // entendu dans une séance précédente, mais la voix n'est plus là : elle sera reprise à la prochaine lecture
        for (int f = a; f < std::min (nf, (a / kFramesPerSec + 1) * kFramesPerSec); ++f) flags[(size_t) f] &= (uint8_t) ~heard;
        return;
    }

    int b = a, gap = 0;
    bool stoppedByLive = false;
    while (b < nf && b - a < kMaxJob)
    {
        if (isLive (b)) { stoppedByLive = true; break; }
        const auto fl = flags[(size_t) b];
        if ((fl & done) != 0) break;
        if ((fl & heard) == 0) { if (++gap > kGap) break; }
        else gap = 0;
        ++b;
    }
    b -= gap;   // pas de blanc au bout
    if (b <= a) return;
    if (stoppedByLive && b - a < kMinJob) return;   // la lecture continue ici : on attend d'avoir un vrai passage
    if (b - a >= kMaxJob)
    {
        // coupé dans le creux le plus calme des 8 dernières secondes : jamais au milieu d'un mot
        int best = a + kMinJob;
        for (int f = a + kMinJob; f < b; ++f) if (env[(size_t) f] < env[(size_t) best]) best = f;
        b = best + 1;
    }

    bool voiced = false;
    for (int f = a; f < b && ! voiced; ++f) voiced = (flags[(size_t) f] & heard) != 0 && env[(size_t) f] >= kVoiced;
    if (! voiced)
    {
        for (int f = a; f < b; ++f) flags[(size_t) f] |= done;   // du silence : rien à reconnaître
        ++revision;
        return;
    }

    Job job;
    job.owner = this;
    job.start = (double) a / kFramesPerSec;
    job.audio.assign ((size_t) (b - a) * Capture::kHop, 0.0f);
    for (int f = a; f < b; ++f)
        if (const auto* blk = capture.blockAt (f / kFramesPerSec))
        {
            const int off = (f % kFramesPerSec) * Capture::kHop;
            float* dst = job.audio.data() + (size_t) (f - a) * Capture::kHop;
            for (int s = 0; s < Capture::kHop; ++s) dst[s] = (float) blk->pcm[off + s] * (1.0f / 32767.0f);
        }
    job.done = [this, a, b] (bool ok, std::vector<Word>&& w, const juce::String& e)
    {
        std::lock_guard<std::mutex> g (inboxLock);
        inboxReady = true; inboxOk = ok; inboxA = a; inboxB = b; inbox = std::move (w); inboxError = e;
    };
    inFlight = true;
    engine->submit (std::move (job));
}

void Track::merge (int a, int b, std::vector<Word>&& fresh)
{
    {
        const juce::ScopedLock l (lock);
        const double A = (double) a / kFramesPerSec, B = (double) b / kFramesPerSec;
        auto inside = [A, B] (const Word& w) { const double m = 0.5 * (w.start + w.end); return m >= A && m < B; };
        std::vector<Word> old, keep;
        for (auto& w : words) (inside (w) ? old : keep).push_back (w);
        // la même prise reconnue de nouveau : chaque mot reprend l'effet du mot qui était à sa place
        for (auto& w : fresh)
        {
            if (! inside (w)) continue;
            double best = 0.0;
            for (const auto& o : old)
            {
                if (o.fx == 0) continue;
                const double ov = std::min (w.end, o.end) - std::max (w.start, o.start);
                const double r = ov / std::max (0.01, std::min (w.end - w.start, o.end - o.start));
                if (r > 0.5 && r > best) { best = r; w.fx = o.fx; w.amount = o.amount; }
            }
            keep.push_back (w);
        }
        std::sort (keep.begin(), keep.end(), [] (const Word& x, const Word& y) { return x.start < y.start; });
        words = std::move (keep);
        for (int f = a; f < std::min (b, (int) flags.size()); ++f) flags[(size_t) f] |= done;
        lastError = {};
        ++revision;
    }
    pushMarks();
}

void Track::setFx (const std::vector<int>& indices, int fx, float amount)
{
    {
        const juce::ScopedLock l (lock);
        for (int i : indices)
            if (i >= 0 && i < (int) words.size()) { words[(size_t) i].fx = fx; words[(size_t) i].amount = amount; }
        ++revision;
    }
    pushMarks();
}

void Track::setAmount (const std::vector<int>& indices, float amount)
{
    {
        const juce::ScopedLock l (lock);
        for (int i : indices)
            if (i >= 0 && i < (int) words.size()) words[(size_t) i].amount = juce::jlimit (0.0f, 1.0f, amount);
        ++revision;
    }
    pushMarks();
}

void Track::clearFx()
{
    {
        const juce::ScopedLock l (lock);
        for (auto& w : words) w.fx = 0;
        ++revision;
    }
    pushMarks();
}

void Track::pushMarks()
{
    std::vector<Mark> m;
    {
        const juce::ScopedLock l (lock);
        for (const auto& w : words)
            if (w.fx > 0) m.push_back ({ w.start, w.end, w.fx, w.amount });
    }
    if (onMarks) onMarks (std::move (m));
}

void Track::save (juce::ValueTree& state) const
{
    const juce::ScopedLock l (lock);
    if (auto old = state.getChildWithName ("WORDS"); old.isValid()) state.removeChild (old, nullptr);
    if (words.empty() && flags.empty()) return;
    juce::ValueTree t ("WORDS");
    juce::String lines;
    for (const auto& w : words)
        lines << juce::String (w.start, 3) << "\t" << juce::String (w.end, 3) << "\t" << w.fx << "\t" << juce::String (w.amount, 3) << "\t"
              << w.text.removeCharacters ("\t\r\n") << "\n";
    t.setProperty ("list", lines, nullptr);
    // ce qui a été reconnu : les trames encore à faire ne valent rien sans la voix (elle n'est pas gardée dans le projet)
    std::vector<uint8_t> f (flags.size());
    for (size_t i = 0; i < f.size(); ++i) f[i] = (flags[i] & done) != 0 ? (uint8_t) (heard | done) : 0;
    t.setProperty ("env", packBytes (env), nullptr);
    t.setProperty ("flags", packBytes (f), nullptr);
    state.appendChild (t, nullptr);
}

void Track::load (const juce::ValueTree& state)
{
    {
        const juce::ScopedLock l (lock);
        words.clear();
        env.clear();
        flags.clear();
        const auto t = state.getChildWithName ("WORDS");
        if (t.isValid())
        {
            for (const auto& line : juce::StringArray::fromLines (t["list"].toString()))
            {
                const auto p = juce::StringArray::fromTokens (line, "\t", {});
                if (p.size() < 5) continue;
                Word w;
                w.start = p[0].getDoubleValue(); w.end = p[1].getDoubleValue();
                w.fx = juce::jlimit (0, 64, p[2].getIntValue()); w.amount = juce::jlimit (0.0f, 1.0f, p[3].getFloatValue());
                w.text = p[4];
                if (w.end > w.start) words.push_back (w);
            }
            env = unpackBytes (t["env"].toString());
            flags = unpackBytes (t["flags"].toString());
            flags.resize (env.size(), 0);
        }
        ++revision;
    }
    pushMarks();
}
} // namespace onirique::words
