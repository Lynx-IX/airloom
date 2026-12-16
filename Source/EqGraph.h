#pragma once

#include <JuceHeader.h>
#include "Effects.h"
#include "Theme.h"

// The EQ as a curve: six points to drag (across for frequency, up and down for gain; the wheel over
// a point for its width), with the live sound behind it. The curve is worked out from the filters
// the sound goes through. With Listen on, holding a point plays only its range.
//
// It edits the settings it's given in place and says so through onEdit.
class EqGraph : public juce::Component, private juce::Timer
{
public:
    static constexpr double minHz = 20.0, maxHz = 20000.0, maxDb = 15.0;

    std::function<void()> onEdit;
    std::function<void (int)> onSelect;
    // The chain playing what this EQ is on, if there is one just now. Only compared, never used.
    std::function<const FxChain*()> chain;

    EqGraph (FxSettings& settingsToEdit, juce::Colour accentColour) : settings (settingsToEdit), accent (accentColour)
    {
        level.fill (floorDb);
        startTimerHz (30);
    }

    ~EqGraph() override
    {
        FxTap::listenShape = -1;
        FxTap::chain = nullptr;
    }

    int getSelected() const          { return selected; }
    void setListening (bool on)      { listening = on; updateListen(); }

    void select (int point)
    {
        selected = juce::jlimit (0, numEqPoints - 1, point);
        repaint();
        if (onSelect)
            onSelect (selected);
    }

    juce::Point<float> positionOf (int point) const
    {
        const auto& p = eqPoints[(size_t) point];
        return { xOf (settings.*p.hz), yOf (settings.*p.db) };
    }

    // What the whole EQ does at a frequency, in dB.
    double curveDbAt (double hz) const
    {
        const double rate = FxTap::sampleRate;
        double db = 0.0;
        for (const auto& p : eqPoints)
            if (settings.*p.db != 0.0)
                db += p.design (settings, rate).gainDbAt (hz, rate);
        return db;
    }

    // Takes in what has been played since the last time and redraws the live picture.
    void takeSound()
    {
        std::array<float, 2048> fresh {};
        int got = 0;
        for (int n; (n = FxTap::read (fresh.data(), (int) fresh.size())) > 0; got += n)
        {
            std::move (recent.begin() + n, recent.end(), recent.begin());
            std::copy_n (fresh.begin(), n, recent.end() - n);
        }

        bool showing = false;
        for (auto& l : level)
        {
            l = juce::jmax (floorDb, l - 1.5f);      // falls back about 45 dB a second
            showing = showing || l > floorDb;
        }

        if (got > 0)
        {
            std::fill (work.begin(), work.end(), 0.0f);
            std::copy (recent.begin(), recent.end(), work.begin());
            window.multiplyWithWindowingTable (work.data(), (size_t) fftSize);
            fft.performFrequencyOnlyForwardTransform (work.data(), true);

            // The loudest of the bins each column covers (low down, between two bins).
            const double perBin = FxTap::sampleRate / fftSize;
            for (int c = 0; c < columns; ++c)
            {
                const double from = hzAtProportion ((double) c / columns) / perBin, to = hzAtProportion ((c + 1.0) / columns) / perBin;
                float magnitude = 0.0f;
                if (to - from < 1.0)
                {
                    const int bin = juce::jlimit (0, fftSize / 2 - 1, (int) from);
                    magnitude = juce::jmap (juce::jlimit (0.0f, 1.0f, (float) (from - bin)), work[(size_t) bin], work[(size_t) bin + 1]);
                }
                else
                {
                    for (int b = (int) from; b <= juce::jmin (fftSize / 2, (int) to); ++b)
                        magnitude = juce::jmax (magnitude, work[(size_t) b]);
                }
                // Music falls away towards the top; 3 dB an octave evens it out.
                const double octavesUp = std::log2 (hzAtProportion ((c + 0.5) / columns) / 1000.0);
                const float db = juce::Decibels::gainToDecibels (magnitude * 4.0f / (float) fftSize, -120.0f) + (float) (3.0 * octavesUp);
                level[(size_t) c] = juce::jmax (level[(size_t) c], juce::jlimit (floorDb, 0.0f, db));
            }
        }

        if (got > 0 || showing)
            repaint();
    }

    // The frequency where the live picture is highest (for the self-test).
    double loudestHz() const
    {
        const auto top = std::max_element (level.begin(), level.end()) - level.begin();
        return hzAtProportion (((double) top + 0.5) / columns);
    }

    void paint (juce::Graphics& g) override
    {
        const auto area = getLocalBounds().toFloat();
        g.setColour (Theme::background);
        g.fillRoundedRectangle (area, 4.0f);

        g.setFont (juce::FontOptions (10.0f));
        for (const int hz : { 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000 })
        {
            const float x = xOf (hz);
            g.setColour (Theme::panelEdge.withAlpha (hz == 100 || hz == 1000 || hz == 10000 ? 0.9f : 0.45f));
            if (hz > 20)
                g.drawVerticalLine ((int) x, area.getY(), area.getBottom() - labelHeight);
            g.setColour (Theme::textDim);
            g.drawText (hz >= 1000 ? juce::String (hz / 1000) + "k" : juce::String (hz),
                        juce::Rectangle<float> (hz == 20 ? x + 3.0f : x - 20.0f, area.getBottom() - labelHeight, 40.0f, labelHeight - 1.0f),
                        hz == 20 ? juce::Justification::centredLeft : juce::Justification::centred);
        }
        for (const int db : { -12, -6, 0, 6, 12 })
        {
            g.setColour (Theme::panelEdge.withAlpha (db == 0 ? 1.0f : 0.45f));
            g.drawHorizontalLine ((int) yOf (db), area.getX(), area.getRight());
            g.setColour (Theme::textDim);
            g.drawText ((db > 0 ? "+" : "") + juce::String (db), juce::Rectangle<float> (area.getRight() - 28.0f, yOf (db) - 13.0f, 25.0f, 12.0f),
                        juce::Justification::centredRight);
        }

        // The sound, as it comes out of the EQ.
        {
            juce::Path sound;
            const float bottom = area.getBottom() - labelHeight;
            sound.startNewSubPath (0.0f, bottom);
            for (int c = 0; c < columns; ++c)
                sound.lineTo (((float) c + 0.5f) * area.getWidth() / (float) columns, juce::jmap (level[(size_t) c], floorDb, 0.0f, bottom, 4.0f));
            sound.lineTo (area.getRight(), bottom);
            sound.closeSubPath();
            g.setColour (Theme::textDim.withAlpha (0.28f));
            g.fillPath (sound);
        }

        const float strength = settings.eqOn ? 1.0f : 0.4f;

        // What the chosen point does alone, then all of them together.
        const double rate = FxTap::sampleRate;
        std::array<FilterCoefficients, numEqPoints> filters;
        for (size_t i = 0; i < filters.size(); ++i)
            filters[i] = eqPoints[i].design (settings, rate);
        juce::Path one, all;
        for (float x = 0.0f; x <= area.getWidth(); x += 2.0f)
        {
            const double hz = hzAtProportion (x / area.getWidth());
            double sum = 0.0;
            for (const auto& f : filters)
                sum += f.gainDbAt (hz, rate);
            const float y1 = yOf (filters[(size_t) selected].gainDbAt (hz, rate)), y2 = yOf (sum);
            if (x <= 0.0f) { one.startNewSubPath (x, y1); all.startNewSubPath (x, y2); }
            else           { one.lineTo (x, y1);          all.lineTo (x, y2); }
        }
        one.lineTo (area.getWidth(), yOf (0.0));
        one.lineTo (0.0f, yOf (0.0));
        one.closeSubPath();
        g.setColour (accent.withAlpha (0.18f * strength));
        g.fillPath (one);
        g.setColour (accent.withAlpha (strength));
        g.strokePath (all, juce::PathStrokeType (2.0f, juce::PathStrokeType::curved));

        for (int step = 0; step < numEqPoints; ++step)
        {
            const int i = (selected + 1 + step) % numEqPoints;   // the chosen one last, on top
            const auto dot = juce::Rectangle<float> (18.0f, 18.0f).withCentre (positionOf (i));
            const bool isChosen = i == selected;
            g.setColour (isChosen ? accent : Theme::raised);
            g.fillEllipse (dot);
            g.setColour (isChosen || i == hovered ? Theme::text : accent.withAlpha (strength));
            g.drawEllipse (dot, 1.5f);
            g.setColour (isChosen ? Theme::background : Theme::text);
            g.setFont (juce::FontOptions (11.0f, juce::Font::bold));
            g.drawText (juce::String (i + 1), dot, juce::Justification::centred);
        }
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        if (const int now = pointAt (e.position); now != hovered)
        {
            hovered = now;
            setMouseCursor (now >= 0 ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::NormalCursor);
            repaint();
        }
    }

    void mouseExit (const juce::MouseEvent&) override   { hovered = -1; repaint(); }

    void mouseDown (const juce::MouseEvent& e) override
    {
        held = pointAt (e.position);
        if (held < 0)
            return;
        grabbedAt = positionOf (held) - e.position;
        select (held);
        updateListen();
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (held < 0 || ! e.mouseWasDraggedSinceMouseDown())
            return;
        const auto& p = eqPoints[(size_t) held];
        const auto at = e.position + grabbedAt;
        settings.*p.hz = std::round (hzAtProportion (juce::jlimit (0.0, 1.0, (double) at.x / juce::jmax (1, getWidth()))));
        settings.*p.db = std::round (juce::jlimit (-maxDb, maxDb, dbAt (at.y)) * 10.0) / 10.0;
        edited();
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        held = -1;
        updateListen();
    }

    // Back to where it starts, flat.
    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        const int i = pointAt (e.position);
        if (i < 0)
            return;
        const auto& p = eqPoints[(size_t) i];
        const FxSettings fresh;
        settings.*p.db = fresh.*p.db;
        settings.*p.hz = fresh.*p.hz;
        if (p.width != nullptr)
            settings.*p.width = fresh.*p.width;
        edited();
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override
    {
        const int i = held >= 0 ? held : pointAt (e.position);
        if (i < 0)
        {
            Component::mouseWheelMove (e, wheel);
            return;
        }
        if (i != selected)
            select (i);
        const auto& p = eqPoints[(size_t) i];
        if (p.width == nullptr)
            return;                   // the shelves have no width
        const double by = (wheel.isReversed ? -wheel.deltaY : wheel.deltaY) * 1.5;
        settings.*p.width = juce::jlimit (0.1, 4.0, std::round (settings.*p.width * std::exp2 (by) * 100.0) / 100.0);
        edited();
    }

private:
    static constexpr int fftOrder = 12, fftSize = 1 << fftOrder, columns = 180;
    static constexpr float floorDb = -78.0f, labelHeight = 14.0f;

    static double hzAtProportion (double p)   { return minHz * std::pow (maxHz / minHz, p); }
    float xOf (double hz) const               { return (float) (std::log (hz / minHz) / std::log (maxHz / minHz)) * (float) getWidth(); }
    // 18 dB each way, above the frequency labels.
    float plotHeight() const                  { return (float) getHeight() - labelHeight; }
    float yOf (double db) const               { return plotHeight() * (0.5f - (float) db / 36.0f); }
    double dbAt (float y) const               { return (0.5 - (double) y / juce::jmax (1.0f, plotHeight())) * 36.0; }

    int pointAt (juce::Point<float> at) const
    {
        if (positionOf (selected).getDistanceFrom (at) < 10.0f)
            return selected;          // on top of any it covers
        int best = -1;
        float nearest = 16.0f;
        for (int i = 0; i < numEqPoints; ++i)
            if (const float d = positionOf (i).getDistanceFrom (at); d < nearest)
            {
                nearest = d;
                best = i;
            }
        return best;
    }

    void edited()
    {
        updateListen();
        repaint();
        if (onEdit)
            onEdit();
    }

    void updateListen()
    {
        if (! listening || held < 0)
        {
            FxTap::listenShape = -1;
            return;
        }
        const auto& p = eqPoints[(size_t) held];
        FxTap::listenHz = settings.*p.hz;
        FxTap::listenQ = p.qOf (settings);
        FxTap::listenShape = (int) (p.shape == FilterShape::lowShelf ? FilterShape::lowPass
                                  : p.shape == FilterShape::highShelf ? FilterShape::highPass : FilterShape::bandPass);
    }

    void timerCallback() override
    {
        FxTap::chain = isShowing() && chain ? chain() : nullptr;
        takeSound();
    }

    FxSettings& settings;
    juce::Colour accent;
    int selected = 2, hovered = -1, held = -1;
    bool listening = false;
    juce::Point<float> grabbedAt;

    juce::dsp::FFT fft { fftOrder };
    juce::dsp::WindowingFunction<float> window { (size_t) fftSize, juce::dsp::WindowingFunction<float>::hann, false };
    std::vector<float> recent = std::vector<float> ((size_t) fftSize, 0.0f);
    std::vector<float> work = std::vector<float> ((size_t) fftSize * 2, 0.0f);
    std::array<float, (size_t) columns> level {};
};
