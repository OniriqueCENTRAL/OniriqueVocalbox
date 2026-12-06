#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

//==============================================================================
//  LE FILMEUR (builds de test seulement, ONIRIQUE_UI_TEST) : une petite vidéo du plugin « utilisé à la souris », pour les
//  fiches du site. ONIRIQUE_FILM=<scenario.json> : l'interface suit le scénario avec de VRAIS événements souris envoyés à
//  ses propres composants (survol, appui, glisser, relâche, molette), et se dessine elle-même à chaque image (x scale),
//  recadrée au besoin, curseur par-dessus. Les images (JPEG) et leurs instants vont dans le dossier « out » du scénario,
//  avec frames.txt pour ffmpeg (concat, durées réelles) : la vidéo garde le vrai temps de l'audio qui passe.
//
//  ONIRIQUE_FILM_LIVE=1 (mode direct) : rien n'est dessiné par le filmeur ; la vraie fenêtre (rendue par la carte
//  graphique) est enregistrée à 60 images/s par ffmpeg (ddagrab, film-live.ps1). Le filmeur pilote la souris et pose
//  son curseur dans un calque au-dessus de l'interface ; il écrit debut.txt (heure du début du scénario, en ms) pour caler
//  la vidéo, puis fini.txt.
//
//  Scénario : out, seconds, delay (s avant de filmer, 1.5), scale (2), crop [x y w h] (repère de l'interface à sa taille
//  de base), base (largeur de base, pour convertir les coordonnées), keys [ { t, x, y, down 0/1, wheel, ease, shift 0/1,
//  dbl 1, key "delete"|"backspace"|"escape"|"return"|"ctrl+z", type "texte" } ] : shift reste tenu jusqu'à la clé qui
//  le relâche ; dbl fait un double-clic à cet endroit ; key et type vont au composant qui a le clavier.
//==============================================================================
namespace onirique::film
{
class Driver : private juce::Timer, private juce::ComponentListener
{
public:
    Driver (juce::Component& rootComponent, const juce::File& scenario, bool ownedByItself = false) : root (rootComponent), selfOwned (ownedByItself)
    {
        root.addComponentListener (this);
        sc = juce::JSON::parse (scenario);
        out = juce::File (sc["out"].toString());
        out.createDirectory();
        for (auto f : out.findChildFiles (juce::File::findFiles, false, "f*.jpg")) f.deleteFile();
        seconds = (double) sc.getProperty ("seconds", 6.0);
        delay = (double) sc.getProperty ("delay", 1.5);
        scale = (float) (double) sc.getProperty ("scale", 2.0);
        if (auto* ks = sc["keys"].getArray())
            for (auto& k : *ks)
                keys.push_back ({ (double) k["t"], { (float) (double) k["x"], (float) (double) k["y"] }, (int) k.getProperty ("down", -1),
                                  (float) (double) k.getProperty ("wheel", 0.0), (bool) k.getProperty ("ease", true),
                                  (int) k.getProperty ("shift", -1), (bool) k.getProperty ("dbl", false),
                                  k.getProperty ("key", {}).toString(), k.getProperty ("type", {}).toString() });
        int last = 0, lastShift = 0;
        for (auto& k : keys)
        {
            if (k.down < 0) k.down = last;
            last = k.down;
            if (k.shift < 0) k.shift = lastShift;
            lastShift = k.shift;
        }
        start = juce::Time::getMillisecondCounterHiRes();
        live = std::getenv ("ONIRIQUE_FILM_LIVE") != nullptr;
        if (live) { layer.setInterceptsMouseClicks (false, false); root.addAndMakeVisible (layer); layer.setBounds (root.getLocalBounds()); }
        // pas de bulle d'aide dans les vidéos : le curseur s'arrête souvent sur un réglage
        for (auto* c : root.getChildren())
            if (auto* tip = dynamic_cast<juce::TooltipWindow*> (c)) tip->setMillisecondsBeforeTipAppears (100000000);
        startTimerHz (live ? 120 : 60);
    }
    ~Driver() override { stopTimer(); root.removeComponentListener (this); pool.removeAllJobs (false, 5000); }

    /** Une ligne dans le constructeur de l'interface : filme si ONIRIQUE_FILM est posé ; le filmeur part avec l'interface. */
    static void attachIfAsked (juce::Component& c)
    {
        if (auto* f = std::getenv ("ONIRIQUE_FILM")) new Driver (c, juce::File (juce::String (f)), true);
    }

private:
    void componentMovedOrResized (juce::Component&, bool, bool) override { if (live) layer.setBounds (root.getLocalBounds()); }
    void componentBeingDeleted (juce::Component&) override
    {
        stopTimer();
        if (selfOwned) delete this;
    }

    struct Key { double t; juce::Point<float> p; int down; float wheel; bool ease; int shift; bool dbl; juce::String key, type; };

    bool shiftAt (double t) const { int s = 0; for (auto& k : keys) if (k.t <= t + 1e-9) s = k.shift; return s == 1; }

    static juce::KeyPress keyFrom (const juce::String& name)
    {
        const auto n = name.toLowerCase();
        if (n == "delete") return juce::KeyPress (juce::KeyPress::deleteKey);
        if (n == "backspace") return juce::KeyPress (juce::KeyPress::backspaceKey);
        if (n == "escape") return juce::KeyPress (juce::KeyPress::escapeKey);
        if (n == "return") return juce::KeyPress (juce::KeyPress::returnKey);
        if (n.startsWith ("ctrl+")) return juce::KeyPress ((int) n.getLastCharacter(), juce::ModifierKeys::commandModifier, 0);
        return {};
    }

    /** une touche, comme le clavier : au composant qui a le clavier, puis à ses parents tant qu'aucun ne la prend */
    void sendKey (const juce::KeyPress& k, juce::Component* under)
    {
        // la fenêtre filmée n'a pas toujours le clavier : la touche va alors au composant sous la souris
        auto* first = juce::Component::getCurrentlyFocusedComponent();
        if (first == nullptr || ! root.isParentOf (first)) first = under;
        for (auto* c = first; c != nullptr; c = c->getParentComponent())
            if (c->keyPressed (k)) return;
    }

    juce::Point<float> posAt (double t) const
    {
        if (keys.empty()) return { -100, -100 };
        if (t <= keys.front().t) return keys.front().p;
        for (size_t i = 1; i < keys.size(); ++i)
            if (t <= keys[i].t)
            {
                float u = (float) ((t - keys[i - 1].t) / std::max (1e-6, keys[i].t - keys[i - 1].t));
                if (keys[i].ease) u = u * u * (3.0f - 2.0f * u);
                return keys[i - 1].p + (keys[i].p - keys[i - 1].p) * u;
            }
        return keys.back().p;
    }
    bool downAt (double t) const { int d = 0; for (auto& k : keys) if (k.t <= t + 1e-9) d = k.down; return d == 1; }

    juce::MouseEvent event (juce::Component* c, juce::Point<float> rootPos, bool dragged) const
    {
        auto& src = juce::Desktop::getInstance().getMainMouseSource();
        const int mods = (down ? juce::ModifierKeys::leftButtonModifier : 0) | (shift ? juce::ModifierKeys::shiftModifier : 0);
        return juce::MouseEvent (src, c->getLocalPoint (&root, rootPos), juce::ModifierKeys (mods),
                                 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, c, c, juce::Time::getCurrentTime(), c->getLocalPoint (&root, downPos), downTime, 1, dragged);
    }

    void timerCallback() override
    {
        const double now = (juce::Time::getMillisecondCounterHiRes() - start) / 1000.0 - delay;
        if (now < 0.0) return;
        if (live && ! begun)
        {
            begun = true;
            out.getChildFile ("debut.txt").replaceWithText (juce::String (juce::Time::currentTimeMillis()));
        }
        if (now > seconds) { if (live) { stopTimer(); out.getChildFile ("fini.txt").replaceWithText ("direct"); } else finish(); return; }
        // les coordonnées du scénario sont dans le repère de base : on les ramène à la taille de l'interface
        const float k = sc.hasProperty ("base") ? (float) root.getWidth() / (float) (double) sc["base"] : 1.0f;
        const auto p = posAt (now) * k;
        const bool wantDown = downAt (now);
        shift = shiftAt (now);
        auto* under = root.getComponentAt (p.toInt());
        if (under == &root) under = nullptr;
        if (! down && under != hover)
        {
            if (hover != nullptr) hover->mouseExit (event (hover, p, false));
            hover = under;
            if (hover != nullptr) hover->mouseEnter (event (hover, p, false));
        }
        if (wantDown && ! down && under != nullptr)
        {
            down = true; pressedOn = under; downPos = p; downTime = juce::Time::getCurrentTime();
            pressedOn->mouseDown (event (pressedOn, p, false));
        }
        else if (down && wantDown && pressedOn != nullptr) pressedOn->mouseDrag (event (pressedOn, p, true));
        else if (down && ! wantDown)
        {
            if (pressedOn != nullptr)
            {
                pressedOn->mouseUp (event (pressedOn, p, p.getDistanceFrom (downPos) > 2.0f));
                // un bouton JUCE vérifie la vraie souris au relâché : le clic est déclenché ici
                if (auto* b = dynamic_cast<juce::Button*> (pressedOn)) if (b->getLocalBounds().contains (b->getLocalPoint (&root, p).toInt())) b->triggerClick();
            }
            down = false; pressedOn = nullptr;
        }
        else if (! down && hover != nullptr) hover->mouseMove (event (hover, p, false));
        while (wheelIdx < keys.size() && keys[wheelIdx].t <= now)
        {
            const auto& k = keys[wheelIdx];
            if (k.wheel != 0.0f && under != nullptr) { juce::MouseWheelDetails w {}; w.deltaY = k.wheel; under->mouseWheelMove (event (under, p, false), w); }
            if (k.dbl && under != nullptr) under->mouseDoubleClick (event (under, p, false));
            if (k.type.isNotEmpty())
            {
                // le champ qui a le clavier, sinon (la fenêtre filmée n'a pas toujours le clavier) celui sous la souris
                auto* ed = dynamic_cast<juce::TextEditor*> (juce::Component::getCurrentlyFocusedComponent());
                if (ed == nullptr || ! root.isParentOf (ed))
                {
                    ed = nullptr;
                    for (auto* c = under; c != nullptr && ed == nullptr; c = c->getParentComponent()) ed = dynamic_cast<juce::TextEditor*> (c);
                }
                if (ed != nullptr) { ed->selectAll(); ed->insertTextAtCaret (k.type); }
            }
            if (k.key.isNotEmpty()) sendKey (keyFrom (k.key), under);
            ++wheelIdx;
        }
        press += ((down ? 1.0f : 0.0f) - press) * (live ? 0.22f : 0.4f);

        if (live)
        {
            // le curseur, dans son calque, toujours au-dessus (l'interface peut remonter ses propres fenêtres)
            if (root.getChildComponent (root.getNumChildComponents() - 1) != &layer) layer.toFront (false);
            layer.set (p, k, press);
            return;
        }

        // l'image
        juce::Rectangle<float> area (0, 0, (float) root.getWidth(), (float) root.getHeight());
        const auto crop = sc["crop"];
        if (crop.isArray()) area = { (float) (double) crop[0] * k, (float) (double) crop[1] * k, (float) (double) crop[2] * k, (float) (double) crop[3] * k };
        const float s = scale / k;
        const int W = (int) std::lround (area.getWidth() * s) & ~1, H = (int) std::lround (area.getHeight() * s) & ~1;
        juce::Image img (juce::Image::RGB, W, H, true, juce::SoftwareImageType());
        {
            juce::Graphics g (img);
            g.addTransform (juce::AffineTransform::translation (-area.getX(), -area.getY()).scaled (s));
            root.paintEntireComponent (g, true);
            cursor (g, p, k, press);
        }
        const auto f = out.getChildFile (juce::String::formatted ("f%05d.jpg", (int) times.size()));
        pool.addJob ([f, img]
        {
            f.deleteFile();
            if (auto os = f.createOutputStream()) { juce::JPEGImageFormat jpg; jpg.setQuality (0.93f); jpg.writeImageToStream (img, *os); }
        });
        times.push_back (now);
    }

    static void cursor (juce::Graphics& g, juce::Point<float> p, float s, float pressed)
    {
        juce::Path a;
        a.startNewSubPath (0, 0); a.lineTo (0, 17); a.lineTo (4.2f, 13.2f); a.lineTo (7.2f, 20.0f); a.lineTo (10.0f, 18.8f);
        a.lineTo (7.1f, 12.2f); a.lineTo (12.6f, 12.2f); a.closeSubPath();
        a = a.createPathWithRoundedCorners (0.6f);
        a.applyTransform (juce::AffineTransform::scale (s * (1.0f - 0.08f * pressed)).translated (p));
        if (pressed > 0.02f)
        {
            const auto ring = juce::Rectangle<float> (30 * s, 30 * s).withCentre (p);
            g.setColour (juce::Colours::white.withAlpha (0.16f * pressed)); g.fillEllipse (ring);
            g.setColour (juce::Colours::white.withAlpha (0.5f * pressed)); g.drawEllipse (ring, 1.4f * s);
        }
        juce::DropShadow (juce::Colours::black.withAlpha (0.55f), (int) (5 * s), { 0, (int) (2 * s) }).drawForPath (g, a);
        g.setColour (juce::Colours::white); g.fillPath (a);
        g.setColour (juce::Colours::black); g.strokePath (a, juce::PathStrokeType (1.1f * s, juce::PathStrokeType::curved));
    }

    void finish()
    {
        stopTimer();
        while (pool.getNumJobs() > 0) juce::Thread::sleep (20);
        // ffmpeg -f concat -i frames.txt : chaque image dure jusqu'à la suivante (le vrai temps)
        juce::String list;
        for (size_t i = 0; i < times.size(); ++i)
        {
            const double d = i + 1 < times.size() ? times[i + 1] - times[i] : 1.0 / 30.0;
            list << "file 'f" << juce::String::formatted ("%05d", (int) i) << ".jpg'\nduration " << juce::String (d, 4) << "\n";
        }
        if (! times.empty()) list << "file 'f" << juce::String::formatted ("%05d", (int) times.size() - 1) << ".jpg'\n";
        out.getChildFile ("frames.txt").replaceWithText (list);
        out.getChildFile ("fini.txt").replaceWithText (juce::String ((int) times.size()) + " " + juce::String (root.getWidth()) + "x" + juce::String (root.getHeight()));
    }

    /** le calque du curseur (mode direct) : ne prend aucun clic, ne redessine que l'endroit du curseur */
    struct Layer : juce::Component
    {
        juce::Point<float> p { -100.0f, -100.0f };
        float s = 1.0f, pressed = 0.0f;
        juce::Rectangle<int> area() const { return juce::Rectangle<float> (60 * s, 60 * s).withCentre (p + juce::Point<float> (6 * s, 9 * s)).getSmallestIntegerContainer(); }
        void set (juce::Point<float> np, float ns, float pr)
        {
            if (np == p && ns == s && std::abs (pr - pressed) < 0.002f) return;
            repaint (area()); p = np; s = ns; pressed = pr; repaint (area());
        }
        void paint (juce::Graphics& g) override { Driver::cursor (g, p, s, pressed); }
    } layer;
    bool live = false, begun = false;

    juce::Component& root;
    juce::var sc;
    juce::File out;
    double seconds = 6.0, delay = 1.5, start = 0.0;
    float scale = 2.0f, press = 0.0f;
    std::vector<Key> keys;
    std::vector<double> times;
    juce::Component* hover = nullptr;
    juce::Component* pressedOn = nullptr;
    juce::Point<float> downPos;
    juce::Time downTime;
    bool down = false, shift = false;
    size_t wheelIdx = 0;
    juce::ThreadPool pool { 4 };
    bool selfOwned = false;
};
} // namespace onirique::film
