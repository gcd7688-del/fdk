#include "PluginEditor.h"

namespace
{
    const juce::Colour bg     { 0xff15181c };
    const juce::Colour panel  { 0xff1f242a };
    const juce::Colour grid   { 0xff343b44 };
    const juce::Colour accent { 0xffff6a3d };
    const juce::Colour textC  { 0xffd8dde3 };

    constexpr float kMinF = 50.0f, kMaxF = 20000.0f, kMaxShownDb = 30.0f;
}

//============================================================================== NotchView
NotchView::NotchView (fbs::FeedbackSuppressor& s) : sup (s)
{
    startTimerHz (15);
}

void NotchView::timerCallback()
{
    count = sup.getNotches (info.data(), (int) info.size());
    repaint();
}

float NotchView::xForFreq (float f) const
{
    const auto w = (float) getWidth();
    return w * std::log (f / kMinF) / std::log (kMaxF / kMinF);
}

void NotchView::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat();
    g.setColour (panel);
    g.fillRoundedRectangle (r, 6.0f);

    const float h = r.getHeight() - 16.0f;   // leave room for the frequency labels
    g.setFont (juce::FontOptions (11.0f));

    // depth grid
    for (float d = 6.0f; d <= kMaxShownDb; d += 6.0f)
    {
        const float y = h * d / kMaxShownDb;
        g.setColour (grid);
        g.drawHorizontalLine ((int) y, 0.0f, r.getWidth());
        g.setColour (textC.withAlpha (0.5f));
        g.drawText ("-" + juce::String ((int) d), 4, (int) y - 12, 30, 12, juce::Justification::left);
    }

    // frequency grid
    const float freqs[] = { 100, 200, 500, 1000, 2000, 5000, 10000 };
    const char* names[] = { "100", "200", "500", "1k", "2k", "5k", "10k" };
    for (int i = 0; i < 7; ++i)
    {
        const float x = xForFreq (freqs[i]);
        g.setColour (grid);
        g.drawVerticalLine ((int) x, 0.0f, h);
        g.setColour (textC.withAlpha (0.6f));
        g.drawText (names[i], (int) x - 20, (int) h + 2, 40, 14, juce::Justification::centred);
    }

    // notches
    for (int i = 0; i < count; ++i)
    {
        const float x = xForFreq (info[(size_t) i].freq);
        const float y = h * juce::jmin (info[(size_t) i].depth, kMaxShownDb) / kMaxShownDb;
        g.setColour (accent.withAlpha (0.85f));
        g.fillRect (x - 2.0f, 0.0f, 4.0f, y);
        g.fillEllipse (x - 4.0f, y - 4.0f, 8.0f, 8.0f);

        const auto f = info[(size_t) i].freq;
        const auto label = f >= 1000.0f ? juce::String (f / 1000.0f, 2) + "k" : juce::String ((int) std::round (f));
        g.setColour (textC);
        g.drawText (label, (int) x - 24, (int) juce::jmin (y + 4.0f, h - 14.0f), 48, 12, juce::Justification::centred);
    }

    g.setColour (textC.withAlpha (0.8f));
    g.drawText ("Active notches: " + juce::String (count), (int) r.getWidth() - 150, 4, 144, 14, juce::Justification::right);
}

//============================================================================== Editor
FeedbackKillerEditor::FeedbackKillerEditor (FeedbackKillerProcessor& p)
    : AudioProcessorEditor (&p), proc (p), view (p.suppressor)
{
    const char* ids[]   = { "threshold", "depth", "q", "notches", "detect", "release", "minlevel" };
    const char* names[] = { "Threshold", "Max Depth", "Width", "Max Notches", "Detect", "Release", "Min Level" };

    addAndMakeVisible (view);

    for (size_t i = 0; i < knobs.size(); ++i)
    {
        auto& k = knobs[i];
        k.slider.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
        k.slider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 84, 18);
        k.slider.setColour (juce::Slider::rotarySliderFillColourId, accent);
        k.slider.setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        addAndMakeVisible (k.slider);

        k.label.setText (names[i], juce::dontSendNotification);
        k.label.setJustificationType (juce::Justification::centred);
        k.label.setColour (juce::Label::textColourId, textC);
        addAndMakeVisible (k.label);

        k.attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (proc.apvts, ids[i], k.slider);
    }

    freezeButton.setColour (juce::ToggleButton::textColourId, textC);
    freezeButton.setColour (juce::ToggleButton::tickColourId, accent);
    addAndMakeVisible (freezeButton);
    freezeAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (proc.apvts, "freeze", freezeButton);

    resetButton.onClick = [this] { proc.resetRequested.store (true); };
    addAndMakeVisible (resetButton);

    setSize (780, 430);
}

void FeedbackKillerEditor::paint (juce::Graphics& g)
{
    g.fillAll (bg);
    g.setColour (textC);
    g.setFont (juce::FontOptions (20.0f, juce::Font::bold));
    g.drawText ("FEEDBACK KILLER", 14, 8, 300, 26, juce::Justification::left);
    g.setColour (textC.withAlpha (0.55f));
    g.setFont (juce::FontOptions (12.0f));
    g.drawText ("adaptive notch feedback suppressor  |  zero latency", 230, 12, 400, 20, juce::Justification::left);
}

void FeedbackKillerEditor::resized()
{
    auto area = getLocalBounds().reduced (12);
    area.removeFromTop (30);

    view.setBounds (area.removeFromTop (200));
    area.removeFromTop (10);

    auto buttons = area.removeFromBottom (30);
    freezeButton.setBounds (buttons.removeFromLeft (220));
    resetButton.setBounds (buttons.removeFromRight (140));

    const int w = area.getWidth() / (int) knobs.size();
    for (auto& k : knobs)
    {
        auto col = area.removeFromLeft (w);
        k.label.setBounds (col.removeFromTop (18));
        k.slider.setBounds (col.reduced (4, 0));
    }
}
