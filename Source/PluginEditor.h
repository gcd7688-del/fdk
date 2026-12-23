#pragma once

#include "PluginProcessor.h"

// Shows the active notch filters on a log-frequency axis.
class NotchView : public juce::Component, private juce::Timer
{
public:
    explicit NotchView (fbs::FeedbackSuppressor& s);
    void paint (juce::Graphics& g) override;

private:
    void timerCallback() override;
    float xForFreq (float f) const;

    fbs::FeedbackSuppressor& sup;
    std::array<fbs::NotchInfo, fbs::kMaxNotches> info {};
    int count = 0;
};

class FeedbackKillerEditor : public juce::AudioProcessorEditor
{
public:
    explicit FeedbackKillerEditor (FeedbackKillerProcessor&);
    ~FeedbackKillerEditor() override = default;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    struct Knob
    {
        juce::Slider slider;
        juce::Label label;
        std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attachment;
    };

    FeedbackKillerProcessor& proc;
    NotchView view;
    std::array<Knob, 7> knobs;
    juce::ToggleButton freezeButton { "Freeze (lock notches)" };
    juce::TextButton resetButton { "Reset notches" };
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> freezeAttachment;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FeedbackKillerEditor)
};
