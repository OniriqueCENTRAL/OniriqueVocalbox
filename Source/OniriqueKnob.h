#pragma once

#include <juce_graphics/juce_graphics.h>

//==============================================================================
//  Le potard ONIRIQUE de VOCALBOX : « SEGMENTS » (choisi le 06/12/2026, remplace GRADUATIONS).
//
//  - Une couronne de segments comme un VU : éteints en trait pâle, allumés jusqu'à la valeur (depuis le milieu pour un
//    réglage bipolaire), sombres au départ puis de plus en plus vifs vers la valeur ; le dernier luit doucement.
//  - Un capuchon mat (dégradé sombre du haut vers le bas), un puits plus sombre au centre, ombre douce dessous.
//  - Un trait blanc pour la position, au bord du puits. Au survol, une lueur braise très douce autour du capuchon.
//
//      onirique::ui::drawKnob (g, zone, position, angleDebut, angleFin, accent, bipolaire, survolé);
//      onirique::ui::drawKnobSegments / drawKnobCap : les deux moitiés, pour un potard qui dessine le reste lui-même.
//==============================================================================
namespace onirique::ui
{

/** L'étoile à quatre branches d'ONIRIQUE, centrée en `c`, de rayon `r`. */
inline juce::Path knobStar (juce::Point<float> c, float r)
{
    juce::Path p;
    const float w = r * 0.085f;
    p.startNewSubPath (c.x, c.y - r);
    p.quadraticTo (c.x + w, c.y - w, c.x + r, c.y);
    p.quadraticTo (c.x + w, c.y + w, c.x, c.y + r);
    p.quadraticTo (c.x - w, c.y + w, c.x - r, c.y);
    p.quadraticTo (c.x - w, c.y - w, c.x, c.y - r);
    p.closeSubPath();
    return p;
}

/** La couronne de segments autour de `c` (diamètre du potard `d`). `lo`..`hi` : la partie allumée (0 à 1), `from` : le
    départ (0, ou 0,5 pour un bipolaire), `pos` : la valeur. `alpha` : 1, ou moins pour un potard grisé. */
inline void drawKnobSegments (juce::Graphics& g, juce::Point<float> c, float d, float from, float pos, float startAngle,
                              float endAngle, juce::Colour accent, float alpha = 1.0f)
{
    using namespace juce;
    const bool small = d < 48.0f;
    const int n = small ? 12 : 24;
    const float gap = small ? 0.02f : 0.012f, r = d * 0.43f, w = d * (small ? 0.07f : 0.06f);
    const float lo = jmin (from, pos), hi = jmax (from, pos), span = std::abs (pos - from);
    const auto lit = accent.interpolatedWith (Colours::white, 0.22f), blood = accent.withMultipliedBrightness (0.62f);
    for (int i = 0; i < n; ++i)
    {
        const float u0 = (float) i / (float) n + gap, u1 = (float) (i + 1) / (float) n - gap, um = 0.5f * (u0 + u1);
        const bool on = span > 1.0e-3f && um >= lo && um <= hi;
        const float k = on ? std::abs (um - from) / span : 0.0f;   // 0 au départ, 1 à la valeur
        Path seg;
        seg.addCentredArc (c.x, c.y, r, r, 0.0f, startAngle + (endAngle - startAngle) * u0, startAngle + (endAngle - startAngle) * u1, true);
        if (on && k > 0.85f)   // le dernier luit : deux traits plus larges et très doux dessous
            for (int q = 2; q >= 1; --q)
            {
                g.setColour (lit.withAlpha (0.16f * alpha / (float) q));
                g.strokePath (seg, PathStrokeType (w * (1.0f + 0.55f * (float) q), PathStrokeType::curved, PathStrokeType::butt));
            }
        g.setColour ((on ? (k > 0.85f ? lit : k > 0.5f ? accent : blood) : Colour (255, 236, 238).withAlpha (0.07f)).withMultipliedAlpha (alpha));
        g.strokePath (seg, PathStrokeType (w, PathStrokeType::curved, PathStrokeType::butt));
    }
}

/** Le capuchon et le trait de position, autour de `c`. `a` : l'angle de la valeur. `glow` : 0 à 1 (survol). */
inline void drawKnobCap (juce::Graphics& g, juce::Point<float> c, float d, float a, juce::Colour accent, float glow = 0.0f, float alpha = 1.0f)
{
    using namespace juce;
    const float br = d * 0.31f;
    const auto cap = Rectangle<float> (2.0f * br, 2.0f * br).withCentre (c);
    if (glow > 0.01f)
        for (int q = 3; q >= 1; --q)
        {
            g.setColour (accent.withAlpha (0.07f * glow * alpha / (float) q));
            g.fillEllipse (cap.expanded (d * 0.025f * (float) q));
        }
    for (int q = 3; q >= 1; --q)
    {
        g.setColour (Colours::black.withAlpha (0.16f * alpha));
        g.fillEllipse (cap.translated (0.0f, d * 0.025f).expanded (d * 0.01f * (float) q));
    }
    g.setGradientFill (ColourGradient (Colour (0xff1c1517), c.x, cap.getY(), Colour (0xff0d090a), c.x, cap.getBottom(), false));
    g.setOpacity (alpha);
    g.fillEllipse (cap);
    g.setColour (Colour (255, 220, 225).withAlpha (0.10f * alpha));
    g.drawEllipse (cap.reduced (0.5f), jmax (0.8f, d * 0.006f));

    // le puits : un disque plus sombre au centre, liseré à peine visible
    const auto well = Rectangle<float> (d * 0.4f, d * 0.4f).withCentre (c);
    g.setColour (Colour (0xff0a0708).withAlpha (alpha));
    g.fillEllipse (well);
    g.setColour (Colour (255, 220, 225).withAlpha (0.08f * alpha));
    g.drawEllipse (well, jmax (0.6f, d * 0.005f));

    // le trait de position, au bord du puits
    Path ptr;
    ptr.startNewSubPath (c.x + d * 0.21f * std::sin (a), c.y - d * 0.21f * std::cos (a));
    ptr.lineTo (c.x + d * 0.30f * std::sin (a), c.y - d * 0.30f * std::cos (a));
    g.setColour (Colour (0xffF4ECEC).withAlpha (alpha));
    g.strokePath (ptr, PathStrokeType (jmax (1.2f, d * 0.028f), PathStrokeType::curved, PathStrokeType::rounded));
}

/** Dessine le potard dans `area` (un carré y est pris, centré). `position` : 0 à 1. Les angles sont ceux de JUCE
    (radians, 0 en haut, sens des aiguilles d'une montre). */
inline void drawKnob (juce::Graphics& g, juce::Rectangle<float> area, float position, float startAngle, float endAngle,
                      juce::Colour accent, bool bipolar, bool hover)
{
    const float d = juce::jmin (area.getWidth(), area.getHeight());
    if (d < 8.0f) return;
    const auto c = area.getCentre();
    const float pos = juce::jlimit (0.0f, 1.0f, position);
    drawKnobSegments (g, c, d, bipolar ? 0.5f : 0.0f, pos, startAngle, endAngle, accent);
    drawKnobCap (g, c, d, startAngle + (endAngle - startAngle) * pos, accent, hover ? 1.0f : 0.0f);
}

} // namespace onirique::ui
