#pragma once

#include <JuceHeader.h>
#include "AppFolder.h"
#include "Theme.h"

// Tester notes, straight to the developer: F9 (or Set > Send a note to the developer) writes a
// note, with a picture of the window and the details that help (version, audio interface, CPU,
// memory, the last crash), and posts it to a Discord channel through its webhook. Every note is
// also kept in Airloom's folder ("feedback"), so nothing is lost without internet.
//
// The webhook link isn't in the code (the code is public): it's a one-line file,
// feedback_webhook.txt, beside Airloom.exe - package.ps1 puts it into the installer and the zip
// when Packaging\feedback_webhook.txt exists. No link: notes are only saved.
//
// Sending uses Windows' own curl.exe (Windows 10 and later), on a background thread.
namespace Feedback
{
    constexpr int maxNote = 1500;         // a Discord message holds 2000 characters; the details need the rest
    constexpr double minGapSeconds = 20.0;  // between two sends, so a stuck key can't flood the channel

    inline juce::File folder()   { return AppFolder::get().getChildFile ("feedback"); }

    // The webhook link from feedback_webhook.txt beside Airloom.exe (or in Airloom's folder), or empty.
    inline juce::String webhookUrl()
    {
        for (const auto& f : { juce::File::getSpecialLocation (juce::File::currentExecutableFile).getSiblingFile ("feedback_webhook.txt"),
                               AppFolder::get().getChildFile ("feedback_webhook.txt") })
        {
            const auto url = f.loadFileAsString().trim();
            const bool discord = url.startsWith ("https://discord.com/api/webhooks/") || url.startsWith ("https://discordapp.com/api/webhooks/")
                              || url.startsWith ("https://ptb.discord.com/api/webhooks/") || url.startsWith ("https://canary.discord.com/api/webhooks/");
            if (discord && ! url.containsAnyOf (" \t\r\n\"") && url.length() < 300)
                return url;
        }
        return {};
    }

    // The message: who, what they wrote, then the details in a block. Fits one Discord message.
    inline juce::String compose (const juce::String& note, const juce::String& name, const juce::StringPairArray& details)
    {
        auto text = note.trim().substring (0, maxNote);
        auto who = name.trim().substring (0, 40);
        juce::String lines;
        for (const auto& key : details.getAllKeys())
            if (details[key].isNotEmpty())
                lines << key << ": " << details[key] << "\n";
        juce::String message = "**Airloom note from " + (who.isNotEmpty() ? who : juce::String ("a tester")) + "**\n"
                             + (text.isNotEmpty() ? text : juce::String ("(no text)")) + "\n```\n" + lines + "```";
        if (message.length() > 1990)
            message = message.substring (0, 1980) + "\n```";
        return message;
    }

    // The last lines of the crash log when it's recent (an old crash isn't news).
    inline juce::String crashTail (const juce::File& log)
    {
        if (! log.existsAsFile() || juce::Time::getCurrentTime() - log.getLastModificationTime() > juce::RelativeTime::days (2))
            return {};
        juce::StringArray lines;
        lines.addLines (log.loadFileAsString().trim());
        lines.removeEmptyStrings();
        juce::StringArray tail;
        for (int i = juce::jmax (0, lines.size() - 6); i < lines.size(); ++i)
            tail.add (lines[i].trim());
        return tail.joinIntoString (" | ").getLastCharacters (500);
    }

    // Keeps the note (and its picture) in the feedback folder; returns the note's file.
    inline juce::File saveCopy (const juce::String& text, const juce::MemoryBlock& png)
    {
        folder().createDirectory();
        const auto note = folder().getNonexistentChildFile ("note " + juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H-%M-%S"), ".txt");
        note.replaceWithText (text);
        if (png.getSize() > 0)
            note.withFileExtension ("png").replaceWithData (png.getData(), png.getSize());
        return note;
    }

    // Posts the note (and its picture, if saved beside it) to the webhook. Blocking: call it on a
    // background thread. True if Discord took it.
    inline bool send (const juce::String& url, const juce::String& text, const juce::File& note)
    {
        const juce::File curl (juce::File::getSpecialLocation (juce::File::windowsSystemDirectory).getChildFile ("curl.exe"));
        if (url.isEmpty() || ! curl.existsAsFile())
            return false;

        // The message goes in a file (curl reads a form field from "<file"), so no quoting can break it.
        auto* body = new juce::DynamicObject();
        body->setProperty ("content", text);
        body->setProperty ("username", "Airloom notes");
        const auto payload = note.withFileExtension ("json");
        payload.replaceWithText (juce::JSON::toString (juce::var (body), true));

        juce::StringArray args { curl.getFullPathName(), "-s", "-o", "NUL", "-w", "%{http_code}", "--max-time", "30",
                                 "-F", "payload_json=<" + payload.getFullPathName() };
        if (const auto png = note.withFileExtension ("png"); png.existsAsFile())
            args.addArray ({ "-F", "files[0]=@" + png.getFullPathName() + ";type=image/png" });
        args.add (url);

        juce::ChildProcess process;
        bool ok = false;
        if (process.start (args, juce::ChildProcess::wantStdOut))
        {
            const auto status = process.readAllProcessOutput().trim();
            process.waitForProcessToFinish (35000);
            ok = status.startsWith ("2");
        }
        payload.deleteFile();
        return ok;
    }
}

// The note window: what's wrong or confusing, an optional name, and whether to include a picture.
class FeedbackPanel : public juce::Component
{
public:
    std::function<void (const juce::String& note, const juce::String& name, bool withPicture)> onSend;
    std::function<void()> onCancel;

    explicit FeedbackPanel (bool canSend)
    {
        heading.setText ("Send a note to the developer", juce::dontSendNotification);
        heading.setFont (Theme::heading (17.0f, 0.12f));
        explanation.setText (juce::String ("Something not working, confusing, or not doing what you want? Say what you did and what happened. ")
                                 + (canSend ? "It goes straight to the developer's Discord, with the details below."
                                            : "There's no internet link in this copy, so it's saved in Airloom's folder for you to pass on."),
                             juce::dontSendNotification);
        explanation.setColour (juce::Label::textColourId, Theme::textDim);
        explanation.setMinimumHorizontalScale (1.0f);

        note.setMultiLine (true, true);
        note.setReturnKeyStartsNewLine (true);
        note.setInputRestrictions (Feedback::maxNote);
        note.setTextToShowWhenEmpty ("What happened, or what you wish it did...", Theme::textDim);
        name.setTextToShowWhenEmpty ("Your name (optional)", Theme::textDim);
        name.setInputRestrictions (40);
        details.setText ("Sent with it: Airloom's version, Windows, the audio interface and its settings, CPU and memory, "
                         "the set's name and the last crash if there was one in the last two days. No samples or recordings.",
                         juce::dontSendNotification);
        details.setColour (juce::Label::textColourId, Theme::textDim);
        details.setFont (juce::FontOptions (12.5f));
        picture.setToggleState (true, juce::dontSendNotification);

        for (auto* c : std::initializer_list<juce::Component*> { &heading, &explanation, &note, &name, &picture, &details, &sendButton, &cancelButton })
            addAndMakeVisible (c);
        sendButton.setButtonText (canSend ? "Send" : "Save note");
        sendButton.setColour (juce::TextButton::buttonColourId, Theme::accent);
        sendButton.setColour (juce::TextButton::textColourOffId, Theme::background);
        sendButton.addShortcut (juce::KeyPress (juce::KeyPress::returnKey, juce::ModifierKeys::ctrlModifier, 0));
        sendButton.setTooltip ("Ctrl+Enter");
        sendButton.onClick = [this] { if (onSend) onSend (note.getText(), name.getText(), picture.getToggleState()); };
        cancelButton.onClick = [this] { if (onCancel) onCancel(); };
        setSize (560, 420);
    }

    void focusNote()   { note.grabKeyboardFocus(); }

    void paint (juce::Graphics& g) override   { g.fillAll (Theme::panel); }

    void resized() override
    {
        auto area = getLocalBounds().reduced (22, 18);
        heading.setBounds (area.removeFromTop (28));
        explanation.setBounds (area.removeFromTop (44));
        area.removeFromTop (6);
        auto buttons = area.removeFromBottom (36);
        sendButton.setBounds (buttons.removeFromRight (120));
        buttons.removeFromRight (8);
        cancelButton.setBounds (buttons.removeFromRight (100));
        area.removeFromBottom (8);
        details.setBounds (area.removeFromBottom (34));
        picture.setBounds (area.removeFromBottom (26));
        area.removeFromBottom (4);
        name.setBounds (area.removeFromBottom (30));
        area.removeFromBottom (8);
        note.setBounds (area);
    }

private:
    juce::Label heading, explanation, details;
    juce::TextEditor note, name;
    juce::ToggleButton picture { "Include a picture of the window" };
    juce::TextButton sendButton, cancelButton { "Cancel" };
};
