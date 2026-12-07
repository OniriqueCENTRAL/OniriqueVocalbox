#include "ModulePanels.h"
#include "Words/WordTrack.h"
#include "DSP/WordFx.h"

using namespace onirique;

/*  La page MOTS : les mots de la prise, reconnus en fond pendant que l'utilisateur mixe (WordTrack), sur une frise qui suit
    la lecture. On choisit des mots (clic, Maj / Ctrl + clic, ou en glissant), puis un effet dans la palette ; la DOSE règle
    l'effet des mots choisis, INTENSITÉ tous les effets à la fois.
    Rien n'attend ici : la page lit une copie de la liste (prise sous le verrou seulement quand elle a changé) et ne redessine
    que ce qui bouge (la tête de lecture, l'état, la palette). */

namespace
{
const juce::Colour& wEmber = onirique::look::ember;
const juce::Colour& wPink = onirique::look::emberPink;
const juce::Colour wMist { 0xfff4ecec }, wGrey { 0xff9a8c8f };
juce::String u8 (const char* s) { return juce::String::fromUTF8 (s); }

// en capitales, accents compris (toUpperCase ne connaît pas toujours les lettres accentuées)
juce::String upperFr (const juce::String& t)
{
    juce::String out;
    for (auto p = t.getCharPointer(); ! p.isEmpty(); ++p)
    {
        juce::juce_wchar c = *p;
        if (c >= 'a' && c <= 'z') c -= 32;
        else if ((c >= 0xe0 && c <= 0xfe && c != 0xf7)) c -= 32;   // à..þ (sauf ÷)
        else if (c == 0xff) c = 0x178;    // ÿ
        else if (c == 0x153) c = 0x152;   // œ
        out += c;
    }
    return out;
}

juce::String clock (double t)
{
    const int s = juce::jmax (0, (int) std::floor (t));
    return juce::String (s / 60) + ":" + juce::String (s % 60).paddedLeft ('0', 2);
}

class WordsPanel final : public ModulePanel
{
public:
    WordsPanel (OniriqueVocalBoxAudioProcessor& p, int c) : ModulePanel (p, c), track (p.wordTrack())
    {
        intensity = &knob (ids::wordsIntensity, u8 ("INTENSITÉ"));
        intensity->setTooltip (u8 ("La force de tous les effets des mots à la fois"));
        setWantsKeyboardFocus (true);
        refresh (true);
       #if ONIRIQUE_UI_TEST
        // essais : ONIRIQUE_UI_WORDSEL=4,5 choisit ces mots (par leur rang)
        for (const auto& t : juce::StringArray::fromTokens (juce::SystemStats::getEnvironmentVariable ("ONIRIQUE_UI_WORDSEL", {}), ",", {}))
            if (const int i = t.getIntValue(); i >= 0 && i < (int) ws.size()) toggleSel (ws[(size_t) i].start);
       #endif
    }

    //==========================================================================
    void tick() override
    {
        ModulePanel::tick();
        refresh (false);

        // la frise suit la lecture, page par page (pas de défilement continu : rien ne bouge sous la souris)
        const double ph = processor.playheadSeconds();
        const bool playing = processor.isHostPlaying();
        if (playing && juce::Time::getMillisecondCounterHiRes() > holdUntil && dragMode == none)
        {
            if (ph < viewStart || ph > viewStart + viewLen * 0.85)
            {
                viewStart = juce::jmax (0.0, ph - viewLen * 0.1);
                layoutDirty = true;
                repaint (box.toNearestInt().expanded (2));
                repaint (over.toNearestInt().expanded (2));
            }
        }
        // la tête de lecture : seulement les deux bandes où elle était et où elle est
        const float x = timeX (ph);
        if (std::abs (x - playX) >= 1.0f || playing != wasPlaying)
        {
            const float u = ui::unitOf (*this);
            auto band = [&] (float px) { return juce::Rectangle<float> (px - 8.0f * u, box.getY(), 16.0f * u, box.getHeight()).getIntersection (box).toNearestInt(); };
            if (playX > -1.0e5f) repaint (band (playX));
            repaint (band (x));
            const float ox = overX (ph);
            repaint (juce::Rectangle<float> (std::min (ox, overPlayX) - 4.0f * u, over.getY(), std::abs (ox - overPlayX) + 8.0f * u, over.getHeight()).getIntersection (over).toNearestInt());
            playX = x; overPlayX = ox; wasPlaying = playing;
        }

        if (flashHint > 0.0 && juce::Time::getMillisecondCounterHiRes() - flashHint > 1500.0) { flashHint = 0.0; repaint (side.toNearestInt().expanded (2)); }
        // l'état du moteur (en fond), la palette qui s'allume
        const auto st = statusText();
        if (st != shownStatus) { shownStatus = st; repaint (head.toNearestInt()); }
        bool moved = false;
        const int target = selectedFx();
        for (int f = 0; f < words::numFx; ++f)
        {
            moved |= ui::approach (lit[f], f == target ? 1.0f : 0.0f, 0.25f);
            moved |= ui::approach (hot[f], f == hoverFx ? 1.0f : 0.0f, 0.3f);
        }
        if (moved) repaint (palette.toNearestInt().expanded (4));
    }

    //==========================================================================
    void resized() override
    {
        const float u = ui::unitOf (*this);
        auto r = getLocalBounds().toFloat().reduced (40.0f * u, 30.0f * u);
        head = r.removeFromTop (26.0f * u);
        r.removeFromTop (12.0f * u);
        auto bottom = r.removeFromBottom (157.0f * u);
        r.removeFromBottom (14.0f * u);
        over = r.removeFromBottom (26.0f * u);
        r.removeFromBottom (8.0f * u);
        box = r;

        palette = bottom.removeFromLeft (std::min (bottom.getWidth() * 0.6f, 880.0f * u));
        bottom.removeFromLeft (28.0f * u);
        knobCell = bottom.removeFromRight (140.0f * u);
        bottom.removeFromRight (16.0f * u);
        side = bottom;
        intensity->setBounds (knobCell.toNearestInt());

        const float gap = 8.0f * u, bh = (palette.getHeight() - 2.0f * gap) / 3.0f;
        const float bw = (palette.getWidth() - 5.0f * gap) / 6.0f;
        for (int f = 0; f < words::numFx; ++f)
        {
            const int row = f / 6, col = f % 6;
            fxRect[f] = juce::Rectangle<float> (palette.getX() + (float) col * (bw + gap), palette.getY() + (float) row * (bh + gap), bw, bh).reduced (0.0f, 2.0f * u);
        }
        auto s = side;
        sideHead = s.removeFromTop (22.0f * u);
        s.removeFromTop (6.0f * u);
        amountBar = s.removeFromTop (26.0f * u);
        s.removeFromTop (10.0f * u);
        sideText = s;
        overDirty = layoutDirty = true;
    }

    //==========================================================================
    void paint (juce::Graphics& g) override
    {
        const float u = ui::unitOf (*this);
        const auto r = getLocalBounds().toFloat();
        const float rad = 20.0f * u;
        juce::ColourGradient bg (juce::Colour (0xff160f12), r.getX(), r.getY(), juce::Colour (0xff060506), r.getRight(), r.getBottom(), false);
        bg.addColour (0.55, juce::Colour (0xff0d090b));
        g.setGradientFill (bg);
        g.fillRoundedRectangle (r, rad);
        g.setColour (juce::Colour (255, 220, 225).withAlpha (0.09f));
        g.drawRoundedRectangle (r.reduced (1.0f * u), rad, 1.5f * u);

        paintHead (g, u);
        paintBox (g, u);
        paintOverview (g, u);
        paintPalette (g, u);
        paintSide (g, u);
    }

    //==========================================================================
    void mouseDown (const juce::MouseEvent& e) override
    {
        grabKeyboardFocus();
        const auto p = e.position;
        dragMode = none;
        if (box.contains (p))
        {
            ensureLayout();
            const int hit = chipAt (p);
            const bool add = e.mods.isShiftDown() || e.mods.isCommandDown() || e.mods.isCtrlDown();
            if (hit >= 0)
            {
                const double key = ws[(size_t) hit].start;
                if (add) toggleSel (key);
                else if (! isSel (hit) || sel.size() > 1) sel = { key };
                else sel.clear();
                repaint (box.toNearestInt().expanded (2));
                repaint (side.toNearestInt().expanded (2));
                return;
            }
            dragMode = range;
            rangeA = rangeB = xTime (p.x);
            rangeBase = add ? sel : std::vector<double>();
            if (! add) sel.clear();
            repaint (box.toNearestInt().expanded (2));
            repaint (side.toNearestInt().expanded (2));
            return;
        }
        if (over.contains (p)) { dragMode = overview; moveViewTo (p.x); return; }
        for (int f = 0; f < words::numFx; ++f)
            if (fxRect[f].contains (p)) { applyFx (f); return; }
        if (amountBar.expanded (0.0f, 6.0f * ui::unitOf (*this)).contains (p) && canDose()) { dragMode = amount; setDose (p.x); return; }
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (dragMode == range)
        {
            rangeB = xTime (e.position.x);
            const double a = std::min (rangeA, rangeB), b = std::max (rangeA, rangeB);
            sel = rangeBase;
            for (const auto& w : ws)
                if (w.end > a && w.start < b && ! std::binary_search (sel.begin(), sel.end(), w.start)) sel.insert (std::upper_bound (sel.begin(), sel.end(), w.start), w.start);
            // près d'un bord : la frise avance avec la souris
            const float u = ui::unitOf (*this);
            if (e.position.x > box.getRight() - 30.0f * u) scrollBy (viewLen * 0.02);
            else if (e.position.x < box.getX() + 30.0f * u) scrollBy (-viewLen * 0.02);
            repaint (box.toNearestInt().expanded (2));
            repaint (side.toNearestInt().expanded (2));
        }
        else if (dragMode == overview) moveViewTo (e.position.x);
        else if (dragMode == amount) setDose (e.position.x);
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        if (dragMode == range) repaint (box.toNearestInt().expanded (2));
        dragMode = none;
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        int f = -1;
        for (int i = 0; i < words::numFx; ++i) if (fxRect[i].contains (e.position)) f = i;
        int w = -1;
        if (box.contains (e.position)) { ensureLayout(); w = chipAt (e.position); }
        if (f != hoverFx) { hoverFx = f; repaint (side.toNearestInt().expanded (2)); }
        if (w != hoverWord) { hoverWord = w; repaint (box.toNearestInt().expanded (2)); }
        const bool hand = f >= 0 || w >= 0 || over.contains (e.position) || (amountBar.contains (e.position) && canDose());
        setMouseCursor (hand ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
    }

    void mouseExit (const juce::MouseEvent&) override
    {
        if (hoverFx >= 0) { hoverFx = -1; repaint (side.toNearestInt().expanded (2)); }
        if (hoverWord >= 0) { hoverWord = -1; repaint (box.toNearestInt().expanded (2)); }
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& d) override
    {
        if (! box.contains (e.position) && ! over.contains (e.position)) return;
        if (e.mods.isCommandDown() || e.mods.isCtrlDown())
        {
            // zoom autour de la souris
            const double at = xTime (e.position.x);
            const double k = std::pow (0.8, (double) d.deltaY * 4.0);
            const double len = juce::jlimit (4.0, 180.0, viewLen * k);
            const double frac = (at - viewStart) / viewLen;
            viewLen = len;
            viewStart = juce::jmax (0.0, at - frac * len);
        }
        else
        {
            const float delta = std::abs (d.deltaX) > std::abs (d.deltaY) ? -d.deltaX : -d.deltaY;
            scrollBy ((double) delta * viewLen * 0.5);
        }
        holdUntil = juce::Time::getMillisecondCounterHiRes() + 5000.0;
        layoutDirty = true;
        repaint (box.toNearestInt().expanded (2));
        repaint (over.toNearestInt().expanded (2));
    }

    bool keyPressed (const juce::KeyPress& k) override
    {
        if (k == juce::KeyPress::deleteKey || k == juce::KeyPress::backspaceKey) { if (! sel.empty()) { setFxOnSelection (words::none); return true; } return false; }
        if (k == juce::KeyPress::escapeKey) { sel.clear(); repaint(); return true; }
        if (k == juce::KeyPress ('a', juce::ModifierKeys::commandModifier, 0))
        {
            sel.clear();
            for (const auto& w : ws) sel.push_back (w.start);
            std::sort (sel.begin(), sel.end());
            repaint();
            return true;
        }
        return false;
    }

private:
    enum DragMode { none, range, overview, amount };

    words::Track& track;
    const juce::String cantRun = words::cannotRunReason();   // une fois : sur Mac, c'est une recherche de fichier
    StarKnob* intensity = nullptr;

    // la copie de la liste (fil de l'interface)
    int rev = -1;
    std::vector<words::Word> ws;
    juce::StringArray shown;   // les mots en capitales (préparés une fois par changement)
    std::vector<uint8_t> env, flags;
    double total = 30.0;   // la longueur montrée par l'aperçu (secondes)

    // les mots choisis : par leur début (la liste peut changer sous la sélection quand un passage est reconnu de nouveau)
    std::vector<double> sel, rangeBase;
    double rangeA = 0.0, rangeB = 0.0;

    double viewStart = 0.0, viewLen = 10.0, holdUntil = 0.0;
    DragMode dragMode = none;
    int hoverFx = -1, hoverWord = -1;
    float lit[words::numFx] {}, hot[words::numFx] {};
    float playX = -1.0e6f, overPlayX = 0.0f;
    bool wasPlaying = false;
    juce::String shownStatus;

    juce::Rectangle<float> head, box, over, palette, side, knobCell, sideHead, amountBar, sideText;
    juce::Rectangle<float> fxRect[words::numFx];

    // les pastilles des mots (calculées pour la vue)
    struct Chip { int idx; juce::Rectangle<float> r; };
    std::vector<Chip> chips;
    bool layoutDirty = true, overDirty = true;
    double laidStart = -1.0, laidLen = -1.0;
    std::vector<float> overCol;
    std::vector<uint8_t> overState;

    //==========================================================================
    void refresh (bool force)
    {
        int r;
        { const juce::ScopedLock l (track.lock); r = track.revision; }
        if (! force && r == rev) return;
        {
            const juce::ScopedLock l (track.lock);
            rev = track.revision;
            ws = track.words;
            env = track.env;
            flags = track.flags;
        }
        shown.clearQuick();
        for (const auto& w : ws) shown.add (upperFr (w.text));
        double end = (double) env.size() / 100.0;
        if (! ws.empty()) end = std::max (end, ws.back().end);
        total = std::max (30.0, end + 2.0);
        // les mots choisis qui n'existent plus sont oubliés
        sel.erase (std::remove_if (sel.begin(), sel.end(), [this] (double s) { return indexOf (s) < 0; }), sel.end());
        layoutDirty = overDirty = true;
        repaint (box.toNearestInt().expanded (2));
        repaint (over.toNearestInt().expanded (2));
        repaint (side.toNearestInt().expanded (2));
    }

    int indexOf (double start) const
    {
        auto it = std::lower_bound (ws.begin(), ws.end(), start - 1.0e-6, [] (const words::Word& w, double t) { return w.start < t; });
        if (it != ws.end() && std::abs (it->start - start) < 1.0e-6) return (int) (it - ws.begin());
        return -1;
    }
    bool isSel (int i) const { return i >= 0 && i < (int) ws.size() && std::binary_search (sel.begin(), sel.end(), ws[(size_t) i].start); }
    void toggleSel (double key)
    {
        auto it = std::lower_bound (sel.begin(), sel.end(), key);
        if (it != sel.end() && *it == key) sel.erase (it);
        else sel.insert (it, key);
    }
    std::vector<int> selIndices() const
    {
        std::vector<int> out;
        for (double s : sel) { const int i = indexOf (s); if (i >= 0) out.push_back (i); }
        return out;
    }
    // l'effet commun aux mots choisis (-1 : aucun mot, ou des effets différents)
    int selectedFx() const
    {
        int f = -1;
        for (int i : selIndices())
        {
            if (f < 0) f = ws[(size_t) i].fx;
            else if (f != ws[(size_t) i].fx) return -1;
        }
        return f;
    }
    bool canDose() const
    {
        for (int i : selIndices()) if (ws[(size_t) i].fx != words::none) return true;
        return false;
    }

    void applyFx (int f)
    {
        if (sel.empty()) { flashHint = juce::Time::getMillisecondCounterHiRes(); repaint (side.toNearestInt().expanded (2)); return; }
        // un clic sur l'effet que les mots ont déjà : il est retiré
        setFxOnSelection (f != words::none && selectedFx() == f ? words::none : f);
    }
    void setFxOnSelection (int f)
    {
        const auto idx = selIndices();
        if (idx.empty()) return;
        track.setFx (idx, f, words::fxInfo (f).amount);
        refresh (true);
    }
    float selectedDose() const
    {
        float s = 0.0f; int n = 0;
        for (int i : selIndices()) if (ws[(size_t) i].fx != words::none) { s += ws[(size_t) i].amount; ++n; }
        return n > 0 ? s / (float) n : 0.0f;
    }
    void setDose (float x)
    {
        const float v = juce::jlimit (0.0f, 1.0f, (x - amountBar.getX()) / std::max (1.0f, amountBar.getWidth()));
        std::vector<int> idx;
        for (int i : selIndices()) if (ws[(size_t) i].fx != words::none) idx.push_back (i);
        if (idx.empty()) return;
        track.setAmount (idx, v);
        refresh (true);
    }
    double flashHint = 0.0;

    // la frise : temps <-> x
    juce::Rectangle<float> inner() const { const float u = ui::unitOf (*this); return box.reduced (16.0f * u, 10.0f * u); }
    float timeX (double t) const { const auto in = inner(); return in.getX() + (float) ((t - viewStart) / viewLen) * in.getWidth(); }
    double xTime (float x) const { const auto in = inner(); return viewStart + (double) ((x - in.getX()) / std::max (1.0f, in.getWidth())) * viewLen; }
    float overX (double t) const { return over.getX() + 4.0f + (float) (t / total) * (over.getWidth() - 8.0f); }
    void scrollBy (double dt)
    {
        viewStart = juce::jlimit (0.0, std::max (0.0, total - viewLen * 0.5), viewStart + dt);
        holdUntil = juce::Time::getMillisecondCounterHiRes() + 5000.0;
        layoutDirty = true;
        repaint (box.toNearestInt().expanded (2));
        repaint (over.toNearestInt().expanded (2));
    }
    void moveViewTo (float x)
    {
        const double t = (double) ((x - over.getX() - 4.0f) / std::max (1.0f, over.getWidth() - 8.0f)) * total;
        viewStart = juce::jmax (0.0, t - viewLen * 0.5);
        holdUntil = juce::Time::getMillisecondCounterHiRes() + 5000.0;
        layoutDirty = true;
        repaint (box.toNearestInt().expanded (2));
        repaint (over.toNearestInt().expanded (2));
    }

    juce::Font wordFont (float u) const { return ui::css (ui::Face::body, 13.0f * u, 0.02f); }
    juce::Font tagFont (float u) const { return ui::css (ui::Face::mono, 8.0f * u, 0.12f); }

    // les pastilles sur trois lignes : chaque mot prend la première ligne libre à sa place
    void ensureLayout()
    {
        if (! layoutDirty && laidStart == viewStart && laidLen == viewLen) return;
        layoutDirty = false; laidStart = viewStart; laidLen = viewLen;
        chips.clear();
        const float u = ui::unitOf (*this);
        const auto in = inner();
        constexpr int lanes = 4;
        const float laneH = std::min (42.0f * u, (in.getHeight() - 22.0f * u) / (float) lanes);
        const float top = in.getY() + 20.0f * u + (in.getHeight() - 20.0f * u - (float) lanes * laneH) * 0.5f;
        float right[lanes] { -1.0e9f, -1.0e9f, -1.0e9f, -1.0e9f };
        const auto font = wordFont (u), tag = tagFont (u);
        for (int i = 0; i < (int) ws.size(); ++i)
        {
            const auto& w = ws[(size_t) i];
            if (w.end < viewStart - 2.0 || w.start > viewStart + viewLen + 0.5) continue;
            const float x0 = timeX (w.start), x1 = timeX (w.end);
            const float label = std::max (ui::textWidth (font, shown[i]), w.fx != words::none ? ui::textWidth (tag, u8 (words::fxInfo (w.fx).name)) : 0.0f);
            const float width = std::max (x1 - x0, label + 16.0f * u);
            int lane = -1;
            for (int l = 0; l < lanes && lane < 0; ++l) if (right[l] + 3.0f * u <= x0) lane = l;
            if (lane < 0) lane = (int) (std::min_element (right, right + lanes) - right);
            right[lane] = x0 + width;
            chips.push_back ({ i, juce::Rectangle<float> (x0, top + (float) lane * laneH, width, laneH - 6.0f * u) });
        }
    }
    int chipAt (juce::Point<float> p) const
    {
        for (auto it = chips.rbegin(); it != chips.rend(); ++it) if (it->r.contains (p)) return it->idx;
        return -1;
    }

    //==========================================================================
    juce::String statusText() const
    {
        if (cantRun.isNotEmpty()) return cantRun;
        const auto ms = track.modelStatus();
        if (ms.state == words::ModelStatus::failed) return ms.error;
        if (ms.state != words::ModelStatus::ready)
        {
            juce::String s = u8 ("TÉLÉCHARGEMENT DU MODÈLE DES MOTS, UNE SEULE FOIS");
            if (ms.progress >= 0.0f) s << u8 (" · ") << juce::roundToInt (ms.progress * 100.0f) << " %";
            return s;
        }
        const auto err = track.error();
        if (err.isNotEmpty()) return err;
        if (value (ids::wordsOn) < 0.5f && ! ws.empty()) return u8 ("MODULE ÉTEINT · LES EFFETS DES MOTS NE JOUENT PAS");
        if (env.empty()) return u8 ("LANCE LA LECTURE : VOCALBOX ÉCOUTE TA VOIX EN FOND");
        juce::String s = juce::String ((int) ws.size()) + ((int) ws.size() > 1 ? " MOTS" : " MOT");
        if (track.busy())
            s << u8 (" · RECONNAISSANCE EN FOND") << (track.pendingSeconds() > 0 ? u8 (" · ") + juce::String (track.pendingSeconds()) + u8 (" S DE VOIX À LIRE") : juce::String());
        else if (track.pendingSeconds() > 0)
            s << u8 (" · LA SUITE ARRIVE PENDANT LA LECTURE");
        else
            s << u8 (" · TOUT EST PRÊT");
        return s;
    }

    void paintHead (juce::Graphics& g, float u)
    {
        // le titre est déjà sur le cadre du module : ici, ce qu'on fait et où en est le moteur
        g.setColour (wGrey);
        g.setFont (ui::css (ui::Face::mono, 10.0f * u, 0.16f));
        g.drawText (u8 ("LES MOTS DE TA PRISE, RECONNUS EN FOND · CHOISIS-LES, DONNE-LEUR UN EFFET"), head, juce::Justification::centredLeft, false);
        // l'état, à droite, avec un point qui bat pendant la reconnaissance
        const auto ms = track.modelStatus();
        const bool bad = cantRun.isNotEmpty() || track.error().isNotEmpty() || ms.state == words::ModelStatus::failed;
        const bool working = track.busy() || ms.state == words::ModelStatus::downloading;
        g.setFont (ui::css (ui::Face::mono, 10.0f * u, 0.12f));
        const float tw = ui::textWidth (g.getCurrentFont(), shownStatus);
        auto st = head.withTrimmedLeft (head.getWidth() - tw - 4.0f * u);
        g.setColour (bad ? wPink : wMist.withAlpha (0.75f));
        g.drawText (shownStatus, st, juce::Justification::centredRight, false);
        const auto dot = juce::Rectangle<float> (st.getX() - 14.0f * u, head.getCentreY() - 3.5f * u, 7.0f * u, 7.0f * u);
        g.setColour (bad ? wPink : working ? wEmber : wMist.withAlpha (env.empty() ? 0.25f : 0.6f));
        g.fillEllipse (dot);
        if (working) ui::softGlowEllipse (g, dot, wEmber.withAlpha (0.7f), 8.0f * u);
        // cinq lignes de portée en braise sous le titre
        for (int i = 0; i < 5; ++i)
        {
            juce::ColourGradient band (wEmber.withAlpha (0.0f), head.getX(), 0.0f, wEmber.withAlpha (0.0f), head.getRight(), 0.0f, false);
            band.addColour (0.25, wEmber.withAlpha (i == 2 ? 0.7f : 0.18f));
            g.setGradientFill (band);
            g.fillRect (head.getX(), head.getBottom() + (2.0f + 3.0f * (float) i) * u, head.getWidth(), 0.8f * u);
        }
    }

    void paintBox (juce::Graphics& g, float u)
    {
        const auto s = box;
        g.setColour (juce::Colours::black.withAlpha (0.42f));
        g.fillRoundedRectangle (s, 16.0f * u);
        g.setColour (juce::Colour (255, 220, 225).withAlpha (0.08f));
        g.drawRoundedRectangle (s.reduced (0.5f), 16.0f * u, 1.0f * u);
        juce::Graphics::ScopedSaveState save (g);
        juce::Path clip; clip.addRoundedRectangle (s, 16.0f * u);
        g.reduceClipRegion (clip);
        const auto in = inner();
        const auto clipB = g.getClipBounds().toFloat();

        if (env.empty() && ws.empty())
        {
            g.setColour (wMist.withAlpha (0.8f));
            g.setFont (ui::css (ui::Face::display, 18.0f * u, 0.3f));
            g.drawText ("APPUIE SUR LECTURE", s.withTrimmedBottom (s.getHeight() * 0.5f - 4.0f * u).withTrimmedTop (s.getHeight() * 0.3f), juce::Justification::centredBottom, false);
            g.setColour (wGrey);
            g.setFont (ui::css (ui::Face::mono, 10.0f * u, 0.14f));
            g.drawText (u8 ("VOCALBOX ÉCOUTE TA PRISE EN FOND PENDANT QUE TU MIXES · LES MOTS ARRIVENT ICI, TU N'AS RIEN À ATTENDRE"),
                        s.withTrimmedTop (s.getHeight() * 0.5f + 8.0f * u).withHeight (20.0f * u), juce::Justification::centredTop, false);
            paintPlayhead (g, u);
            return;
        }

        // la règle des secondes
        const double steps[] { 1, 2, 5, 10, 15, 30, 60, 120 };
        double step = 120.0;
        for (double st : steps) if ((double) in.getWidth() * st / viewLen >= 70.0 * u) { step = st; break; }
        g.setFont (ui::css (ui::Face::mono, 9.0f * u, 0.08f));
        for (double t = std::floor (viewStart / step) * step; t <= viewStart + viewLen; t += step)
        {
            const float x = timeX (t);
            if (x < in.getX() - 1.0f) continue;
            g.setColour (juce::Colours::white.withAlpha (0.05f));
            g.fillRect (x, in.getY() + 14.0f * u, 1.0f * u, in.getBottom() - in.getY() - 14.0f * u);
            g.setColour (wGrey.withAlpha (0.8f));
            g.drawText (clock (t), juce::Rectangle<float> (x + 3.0f * u, in.getY(), 50.0f * u, 12.0f * u), juce::Justification::centredLeft, false);
        }

        // la voix : une barre par pixel (le plus fort des trames qu'il couvre) ; grise reconnue, braise en attente
        const float midY = in.getY() + 20.0f * u + (in.getHeight() - 20.0f * u) * 0.5f, halfH = (in.getHeight() - 20.0f * u) * 0.46f;
        const int x0 = (int) std::max (in.getX(), clipB.getX()), x1 = (int) std::min (in.getRight(), clipB.getRight());
        const double framesPerPx = viewLen * 100.0 / std::max (1.0f, in.getWidth());
        for (int x = x0; x < x1; x += 2)
        {
            const double t0 = xTime ((float) x);
            int a = (int) std::floor (t0 * 100.0), b = (int) std::ceil ((t0 * 100.0) + framesPerPx * 2.0);
            a = juce::jmax (0, a); b = juce::jmin ((int) env.size(), b);
            int peak = 0; bool pending = false, heard = false;
            for (int f = a; f < b; ++f)
            {
                if ((flags[(size_t) f] & words::Track::heard) == 0) continue;
                heard = true;
                peak = std::max (peak, (int) env[(size_t) f]);
                pending |= (flags[(size_t) f] & words::Track::done) == 0;
            }
            if (! heard) continue;
            const float lvl = juce::jlimit (0.0f, 1.0f, ((float) peak / 255.0f - 0.35f) / 0.65f);
            const float h = std::max (1.0f * u, lvl * halfH);
            g.setColour (pending ? wEmber.withAlpha (0.28f) : wMist.withAlpha (0.10f));
            g.fillRect ((float) x, midY - h, 1.4f * u, 2.0f * h);
        }

        // la plage qu'on glisse
        if (dragMode == range)
        {
            const float a = timeX (std::min (rangeA, rangeB)), b = timeX (std::max (rangeA, rangeB));
            g.setColour (wMist.withAlpha (0.06f));
            g.fillRect (a, in.getY(), b - a, in.getHeight());
            g.setColour (wMist.withAlpha (0.25f));
            g.fillRect (a, in.getY(), 1.0f * u, in.getHeight());
            g.fillRect (b - 1.0f * u, in.getY(), 1.0f * u, in.getHeight());
        }

        // les mots
        ensureLayout();
        const auto font = wordFont (u);
        const auto tag = tagFont (u);
        for (const auto& c : chips)
        {
            if (! c.r.intersects (clipB)) continue;
            const auto& w = ws[(size_t) c.idx];
            const bool on = isSel (c.idx), fx = w.fx != words::none, hov = c.idx == hoverWord;
            const float cr = 8.0f * u;
            if (on) ui::softGlowRect (g, c.r, cr, wEmber.withAlpha (0.45f), 10.0f * u);
            if (fx)
            {
                const float a = 0.35f + 0.45f * w.amount;
                g.setGradientFill (juce::ColourGradient (wEmber.withAlpha (a), c.r.getX(), c.r.getY(), wPink.withAlpha (a * 0.8f), c.r.getRight(), c.r.getBottom(), false));
            }
            else g.setColour (juce::Colours::white.withAlpha (hov ? 0.10f : 0.055f));
            g.fillRoundedRectangle (c.r, cr);
            g.setColour (on ? wMist.withAlpha (0.95f) : juce::Colour (255, 220, 225).withAlpha (hov ? 0.3f : 0.12f));
            g.drawRoundedRectangle (c.r.reduced (0.5f * u), cr, (on ? 1.6f : 1.0f) * u);
            auto tr = c.r.reduced (8.0f * u, 2.0f * u);
            g.setFont (font);
            g.setColour (fx ? juce::Colours::white : wMist.withAlpha (0.85f));
            if (fx)
            {
                g.drawText (shown[c.idx], tr.withTrimmedBottom (tr.getHeight() * 0.42f), juce::Justification::centredLeft, false);
                g.setFont (tag);
                g.setColour (juce::Colours::white.withAlpha (0.75f));
                g.drawText (u8 (words::fxInfo (w.fx).name), tr.withTrimmedTop (tr.getHeight() * 0.58f), juce::Justification::centredLeft, false);
            }
            else g.drawText (shown[c.idx], tr, juce::Justification::centredLeft, false);
        }
        paintPlayhead (g, u);
    }

    void paintPlayhead (juce::Graphics& g, float u)
    {
        const auto in = inner();
        const float x = timeX (processor.playheadSeconds());
        if (x < box.getX() || x > box.getRight()) return;
        const bool playing = processor.isHostPlaying();
        g.setColour (wEmber.withAlpha (playing ? 0.9f : 0.45f));
        g.fillRect (x - 0.75f * u, box.getY() + 4.0f * u, 1.5f * u, box.getHeight() - 8.0f * u);
        juce::Path tri;
        tri.addTriangle (x - 5.0f * u, box.getY() + 4.0f * u, x + 5.0f * u, box.getY() + 4.0f * u, x, box.getY() + 11.0f * u);
        g.fillPath (tri);
        juce::ignoreUnused (in);
    }

    void paintOverview (juce::Graphics& g, float u)
    {
        const auto s = over;
        g.setColour (juce::Colours::black.withAlpha (0.35f));
        g.fillRoundedRectangle (s, 8.0f * u);
        g.setColour (juce::Colour (255, 220, 225).withAlpha (0.07f));
        g.drawRoundedRectangle (s.reduced (0.5f), 8.0f * u, 1.0f * u);
        const int n = std::max (1, (int) (s.getWidth() - 8.0f));
        if (overDirty || (int) overCol.size() != n)
        {
            overDirty = false;
            overCol.assign ((size_t) n, 0.0f);
            overState.assign ((size_t) n, 0);
            for (int f = 0; f < (int) env.size(); ++f)
            {
                if ((flags[(size_t) f] & words::Track::heard) == 0) continue;
                const int c = juce::jlimit (0, n - 1, (int) ((double) f / 100.0 / total * n));
                overCol[(size_t) c] = std::max (overCol[(size_t) c], juce::jlimit (0.0f, 1.0f, ((float) env[(size_t) f] / 255.0f - 0.35f) / 0.65f));
                overState[(size_t) c] |= (flags[(size_t) f] & words::Track::done) != 0 ? 2 : 1;
            }
        }
        const float midY = s.getCentreY(), half = s.getHeight() * 0.36f;
        for (int c = 0; c < n; ++c)
        {
            if (overState[(size_t) c] == 0) continue;
            const float h = std::max (0.6f * u, overCol[(size_t) c] * half);
            g.setColour ((overState[(size_t) c] & 1) != 0 ? wEmber.withAlpha (0.35f) : wMist.withAlpha (0.16f));
            g.fillRect (s.getX() + 4.0f + (float) c, midY - h, 1.0f, 2.0f * h);
        }
        // les mots avec effet : un trait de braise
        g.setColour (wEmber);
        for (const auto& w : ws)
            if (w.fx != words::none) g.fillRect (overX (w.start), s.getY() + 3.0f * u, std::max (1.5f * u, overX (w.end) - overX (w.start)), 3.0f * u);
        // la fenêtre de la frise
        const float a = overX (viewStart), b = overX (viewStart + viewLen);
        const auto win = juce::Rectangle<float> (a, s.getY() + 1.0f, std::max (6.0f * u, b - a), s.getHeight() - 2.0f).getIntersection (s);
        g.setColour (wMist.withAlpha (0.07f));
        g.fillRoundedRectangle (win, 6.0f * u);
        g.setColour (wMist.withAlpha (0.35f));
        g.drawRoundedRectangle (win.reduced (0.5f), 6.0f * u, 1.0f * u);
        const float px = overX (processor.playheadSeconds());
        g.setColour (wEmber.withAlpha (0.85f));
        g.fillRect (px - 0.5f * u, s.getY() + 2.0f, 1.0f * u, s.getHeight() - 4.0f);
    }

    void paintPalette (juce::Graphics& g, float u)
    {
        const bool none = sel.empty();
        g.setFont (ui::css (ui::Face::mono, 10.0f * u, 0.12f));
        for (int f = 0; f < words::numFx; ++f)
        {
            const auto r = fxRect[f];
            if (lit[f] < 0.99f)
            {
                g.setColour (juce::Colour (255, 220, 225).withAlpha (0.07f * (1.0f - lit[f])));
                g.drawRoundedRectangle (r.reduced (0.5f * u), r.getHeight() * 0.5f, 1.0f * u);
            }
            ui::drawSeg (g, r, lit[f], hot[f], u);
            g.setColour ((lit[f] > 0.5f ? juce::Colours::white : wMist).withAlpha (none ? 0.45f : 0.9f));
            g.drawText (u8 (words::fxInfo (f).name), r, juce::Justification::centred, false);
        }
    }

    void paintSide (juce::Graphics& g, float u)
    {
        const auto idx = selIndices();
        const bool dose = canDose();
        g.setFont (ui::css (ui::Face::mono, 10.0f * u, 0.16f));
        g.setColour (wMist.withAlpha (0.85f));
        juce::String title = idx.empty() ? u8 ("AUCUN MOT CHOISI")
                                         : juce::String ((int) idx.size()) + ((int) idx.size() > 1 ? u8 (" MOTS CHOISIS") : u8 (" MOT CHOISI"));
        g.drawText (title, sideHead, juce::Justification::centredLeft, false);
        const float d = selectedDose();
        if (dose)
        {
            g.setColour (wGrey);
            g.drawText ("DOSE " + juce::String (juce::roundToInt (d * 100.0f)) + " %", sideHead, juce::Justification::centredRight, false);
        }
        // la dose : une barre de verre qui se remplit de braise
        const auto b = amountBar;
        g.setColour (juce::Colours::black.withAlpha (0.4f));
        g.fillRoundedRectangle (b, b.getHeight() * 0.5f);
        g.setColour (juce::Colour (255, 220, 225).withAlpha (0.09f));
        g.drawRoundedRectangle (b.reduced (0.5f), b.getHeight() * 0.5f, 1.0f * u);
        if (! dose)
        {
            g.setColour (wGrey.withAlpha (0.5f));
            g.setFont (ui::css (ui::Face::mono, 9.0f * u, 0.16f));
            g.drawText (u8 ("DOSE · POSE D'ABORD UN EFFET"), b, juce::Justification::centred, false);
        }
        else
        {
            const auto fill = b.reduced (3.0f * u).withWidth (std::max (b.getHeight() - 6.0f * u, (b.getWidth() - 6.0f * u) * d));
            g.setGradientFill (juce::ColourGradient (wEmber.withAlpha (0.5f), fill.getX(), 0.0f, wEmber, fill.getRight(), 0.0f, false));
            g.fillRoundedRectangle (fill, fill.getHeight() * 0.5f);
            ui::softGlowEllipse (g, juce::Rectangle<float> (fill.getRight() - fill.getHeight(), fill.getY(), fill.getHeight(), fill.getHeight()), wEmber.withAlpha (0.6f), 6.0f * u);
        }
        // l'explication : l'effet survolé, celui des mots choisis, ou ce qu'il faut faire
        juce::String text;
        if (hoverFx >= 0) text = u8 (words::fxInfo (hoverFx).name) + " : " + u8 (words::fxInfo (hoverFx).desc);
        else if (idx.empty()) text = u8 ("Clique sur un mot (Maj + clic pour en ajouter) ou glisse sur la frise pour en prendre plusieurs, puis choisis un effet. Suppr retire l'effet.");
        else if (const int f = selectedFx(); f > 0) text = u8 (words::fxInfo (f).name) + " : " + u8 (words::fxInfo (f).desc) + u8 (". Reclique sur l'effet pour le retirer.");
        else text = u8 ("Choisis un effet dans la palette : il s'applique aux mots choisis.");
        const bool flash = juce::Time::getMillisecondCounterHiRes() - flashHint < 1500.0 && idx.empty();
        g.setColour (flash ? wEmber : wGrey);
        g.setFont (ui::css (ui::Face::body, 12.0f * u, 0.01f));
        g.drawFittedText (text, sideText.toNearestInt(), juce::Justification::topLeft, 4, 1.0f);
    }
};
} // namespace

std::unique_ptr<ModulePanel> createWordsPanel (OniriqueVocalBoxAudioProcessor& p, int code)
{
    return std::make_unique<WordsPanel> (p, code);
}
