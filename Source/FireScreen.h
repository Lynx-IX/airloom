#pragma once

#include <JuceHeader.h>

// The Akai Fire's little screen: 128 x 64 dots, each on or off. This draws what Airloom shows on
// it and packs a picture into the message the Fire takes. (The message isn't published by Akai; it
// was worked out by Paul Curtis, https://blog.segger.com/?p=1228.)
class FireScreen
{
public:
    static constexpr int width = 128, height = 64;

    // One thing shown for a moment: a control that was moved, or a sample that was started.
    struct Readout
    {
        juce::String who, title, value, hint;   // "Drums", "Delay mix", "35%", and perhaps "Move up to pick it up"
        float bar = -1.0f;                 // 0 to 1; below 0: no bar
        bool fromMiddle = false;           // the bar grows from its middle (pan, gain)
    };

    // ---- The pages ----

    struct Cell { juce::String name; bool playing = false; };

    // SAMPLES: the eight blocks of pads, where they are on the pads. A group with something playing
    // is filled in. Arrows say there's more above or below.
    static juce::Image samples (const std::vector<Cell>& cells, bool moreAbove, bool moreBelow)
    {
        return draw ([&] (juce::Graphics& g)
        {
            if (cells.empty())
            {
                text (g, "No samples yet", { 0, 20, width, 22 }, 15.0f, juce::Justification::centred);
                return;
            }
            const int cellWidth = moreAbove || moreBelow ? 60 : 63;   // the arrows have a strip of their own
            for (int i = 0; i < juce::jmin (8, (int) cells.size()); ++i)
            {
                const auto& cell = cells[(size_t) i];
                const juce::Rectangle<int> area (i % 2 * (cellWidth + 2), i / 2 * 16, cellWidth, 15);
                if (cell.playing)
                    g.fillRect (area);
                g.setColour (cell.playing ? juce::Colours::black : juce::Colours::white);
                text (g, cell.name, area.reduced (1, 0), 13.0f, juce::Justification::centredLeft, 11.0f);
                g.setColour (juce::Colours::white);
            }
            if (moreAbove) arrow (g, 123, 5, true);
            if (moreBelow) arrow (g, 123, 55, false);
        });
    }

    // NOTE and DRUM: what the pads play, a line about it, and the tempo and scene along the bottom.
    static juce::Image playing (const juce::String& name, const juce::String& detail, const juce::String& left,
                                const juce::String& right, bool recording)
    {
        return draw ([&] (juce::Graphics& g)
        {
            text (g, name, { 0, 0, width, 24 }, 22.0f, juce::Justification::centredLeft, 14.0f);
            text (g, detail, { 0, 25, width, 18 }, 15.0f, juce::Justification::centredLeft);
            g.fillRect (0, 46, width, 1);
            text (g, left, { 0, 49, 58, 15 }, 13.0f, juce::Justification::centredLeft);
            if (recording)
            {
                g.fillRect (92, 49, 36, 15);
                g.setColour (juce::Colours::black);
                text (g, "REC", { 92, 49, 36, 15 }, 13.0f, juce::Justification::centred);
                g.setColour (juce::Colours::white);
            }
            else
                text (g, right, { 60, 49, width - 60, 15 }, 13.0f, juce::Justification::centredRight);
        });
    }

    // PERFORM: what it's on, the repeat being held, and the three knobs.
    static juce::Image perform (const juce::String& on, const juce::String& repeat, float filter, float wash, float duck)
    {
        return draw ([&] (juce::Graphics& g)
        {
            text (g, on, { 0, 0, repeat.isEmpty() ? width : 84, 16 }, 15.0f, juce::Justification::centredLeft);
            if (repeat.isNotEmpty())
            {
                g.fillRect (86, 0, 42, 16);
                g.setColour (juce::Colours::black);
                text (g, repeat, { 86, 0, 42, 16 }, 15.0f, juce::Justification::centred);
                g.setColour (juce::Colours::white);
            }
            const char* names[] = { "Filter", "Wash", "Duck" };
            const float values[] = { (filter + 1.0f) * 0.5f, wash, duck };
            for (int i = 0; i < 3; ++i)
            {
                const int y = 19 + i * 15;
                text (g, names[i], { 0, y, 40, 15 }, 13.0f, juce::Justification::centredLeft);
                bar (g, { 42, y + 3, 86, 9 }, values[i], i == 0);
            }
        });
    }

    static juce::Image readout (Readout r)
    {
        if (r.value.isEmpty())   // nothing but a name ("Undo"): that's the big line
            std::swap (r.title, r.value);

        return draw ([&] (juce::Graphics& g)
        {
            int y = 0;
            for (const auto& line : { r.who, r.title })
                if (line.isNotEmpty())
                {
                    text (g, line, { 0, y, width, 14 }, 13.0f, juce::Justification::centredLeft);
                    y += 14;
                }
            const bool hasBottom = r.hint.isNotEmpty() || r.bar >= 0.0f;
            text (g, r.value, { 0, y, width, (hasBottom ? 50 : height) - y }, 26.0f, juce::Justification::centredLeft, 14.0f);
            if (r.hint.isNotEmpty())
                text (g, r.hint, { 0, 50, width, 14 }, 13.0f, juce::Justification::centredLeft);
            else if (r.bar >= 0.0f)
                bar (g, { 0, 52, width, 11 }, r.bar, r.fromMiddle);
        });
    }

    static juce::Image blank()   { return draw ([] (juce::Graphics&) {}); }

    // ---- Sending it ----

    static bool isLit (const juce::Image& image, int x, int y)   { return image.getPixelAt (x, y).getBrightness() > 0.5f; }

    // The picture as the Fire takes it (without the F0 and F7). The screen is eight bands of eight
    // rows; laid end to end, every seven columns of a band go in eight bytes, in an order of their own.
    static juce::MemoryBlock pack (const juce::Image& image)
    {
        static const juce::uint8 order[8][7] = {
            { 13, 19, 25, 31, 37, 43, 49 }, {  0, 20, 26, 32, 38, 44, 50 }, {  1,  7, 27, 33, 39, 45, 51 }, {  2,  8, 14, 34, 40, 46, 52 },
            {  3,  9, 15, 21, 41, 47, 53 }, {  4, 10, 16, 22, 28, 48, 54 }, {  5, 11, 17, 23, 29, 35, 55 }, {  6, 12, 18, 24, 30, 36, 42 },
        };
        std::array<juce::uint8, 4 + 1171> payload {};
        payload[1] = 7;            // bands 0 to 7
        payload[3] = 0x7f;         // columns 0 to 127

        const juce::Image::BitmapData pixels (image, juce::Image::BitmapData::readOnly);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                if (pixels.getPixelColour (x, y).getBrightness() > 0.5f)
                {
                    const int along = x + width * (y / 8), bit = order[y % 8][along % 7];
                    payload[(size_t) (4 + along / 7 * 8 + bit / 7)] |= (juce::uint8) (1 << (bit % 7));
                }

        juce::MemoryBlock message;
        const juce::uint8 header[] = { 0x47, 0x7f, 0x43, 0x0e, (juce::uint8) (payload.size() >> 7), (juce::uint8) (payload.size() & 0x7f) };
        message.append (header, sizeof (header));
        message.append (payload.data(), payload.size());
        return message;
    }

private:
    static juce::Image draw (const std::function<void (juce::Graphics&)>& content)
    {
        juce::Image image (juce::Image::RGB, width, height, true, juce::SoftwareImageType());
        juce::Graphics g (image);
        g.fillAll (juce::Colours::black);
        g.setColour (juce::Colours::white);
        content (g);
        return image;
    }

    // Fitted to the space: smaller if it may be, squeezed a little, then cut short.
    static void text (juce::Graphics& g, const juce::String& what, juce::Rectangle<int> area, float size, juce::Justification where, float smallest = 0.0f)
    {
        auto font = juce::Font (juce::FontOptions ("Tahoma", size, juce::Font::bold));
        auto shown = what;
        const auto widthOf = [&font] (const juce::String& s) { return juce::GlyphArrangement::getStringWidth (font, s); };
        while (smallest > 0.0f && font.getHeight() > smallest && widthOf (shown) > (float) area.getWidth())
            font.setHeight (font.getHeight() - 1.0f);
        if (const float w = widthOf (shown); w > (float) area.getWidth())
            font.setHorizontalScale (juce::jmax (0.8f, (float) area.getWidth() / w));
        while (shown.length() > 1 && widthOf (shown) > (float) area.getWidth() + 0.5f)
            shown = shown.dropLastCharacters (1).trimEnd();
        g.setFont (font);
        g.drawText (shown, area, where, false);
    }

    static void bar (juce::Graphics& g, juce::Rectangle<int> area, float value, bool fromMiddle)
    {
        g.drawRect (area, 1);
        const auto inside = area.reduced (2);
        const int at = juce::roundToInt (juce::jlimit (0.0f, 1.0f, value) * (float) inside.getWidth());
        if (! fromMiddle)
        {
            g.fillRect (inside.withWidth (at));
            return;
        }
        const int middle = inside.getWidth() / 2;
        g.fillRect (inside.getX() + middle - 1, area.getY() - 1, 2, area.getHeight() + 2);
        g.fillRect (inside.getX() + juce::jmin (middle, at), inside.getY(), std::abs (at - middle), inside.getHeight());
    }

    static void arrow (juce::Graphics& g, int x, int y, bool up)
    {
        for (int i = 0; i < 3; ++i)
            g.fillRect (x + (up ? 2 - i : i), y + i, 1 + 2 * (up ? i : 2 - i), 1);
    }
};
