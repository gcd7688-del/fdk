#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "../dsp/FeedbackSuppressor.h"

class FeedbackKillerProcessor : public juce::AudioProcessor
{
public:
    FeedbackKillerProcessor();
    ~FeedbackKillerProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

    juce::AudioProcessorValueTreeState apvts;
    fbs::FeedbackSuppressor suppressor;
    std::atomic<bool> resetRequested { false };

private:
    std::atomic<float>* pThreshold = nullptr;
    std::atomic<float>* pDepth     = nullptr;
    std::atomic<float>* pQ         = nullptr;
    std::atomic<float>* pNotches   = nullptr;
    std::atomic<float>* pDetect    = nullptr;
    std::atomic<float>* pRelease   = nullptr;
    std::atomic<float>* pMinLevel  = nullptr;
    std::atomic<float>* pFreeze    = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FeedbackKillerProcessor)
};
