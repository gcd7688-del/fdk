#include "PluginProcessor.h"
#include "PluginEditor.h"

FeedbackKillerProcessor::FeedbackKillerProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput  ("Input",  juce::AudioChannelSet::mono(), true)
                          .withOutput ("Output", juce::AudioChannelSet::mono(), true)),
      apvts (*this, nullptr, "PARAMS", createLayout())
{
    pThreshold = apvts.getRawParameterValue ("threshold");
    pDepth     = apvts.getRawParameterValue ("depth");
    pQ         = apvts.getRawParameterValue ("q");
    pNotches   = apvts.getRawParameterValue ("notches");
    pDetect    = apvts.getRawParameterValue ("detect");
    pRelease   = apvts.getRawParameterValue ("release");
    pMinLevel  = apvts.getRawParameterValue ("minlevel");
    pFreeze    = apvts.getRawParameterValue ("freeze");
}

juce::AudioProcessorValueTreeState::ParameterLayout FeedbackKillerProcessor::createLayout()
{
    using namespace juce;
    AudioProcessorValueTreeState::ParameterLayout layout;

    auto dB = [] (float v, int) { return String (v, 1) + " dB"; };

    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "threshold", 1 }, "Threshold",
                    NormalisableRange<float> (6.0f, 30.0f, 0.5f), 14.0f,
                    AudioParameterFloatAttributes().withStringFromValueFunction (dB)));

    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "depth", 1 }, "Max Depth",
                    NormalisableRange<float> (3.0f, 30.0f, 1.0f), 18.0f,
                    AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int) { return "-" + String (v, 0) + " dB"; })));

    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "q", 1 }, "Width (Q)",
                    NormalisableRange<float> (10.0f, 120.0f, 1.0f, 0.5f), 40.0f,
                    AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int) { return "Q " + String (v, 0); })));

    layout.add (std::make_unique<AudioParameterInt> (ParameterID { "notches", 1 }, "Max Notches", 1, fbs::kMaxNotches, 12));

    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "detect", 1 }, "Detect Time",
                    NormalisableRange<float> (50.0f, 500.0f, 1.0f), 150.0f,
                    AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int) { return String (v, 0) + " ms"; })));

    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "release", 1 }, "Release",
                    NormalisableRange<float> (1.0f, 120.0f, 1.0f, 0.5f), 60.0f,
                    AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int) { return v >= 120.0f ? String ("Hold") : String (v, 0) + " s"; })));

    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "minlevel", 1 }, "Min Level",
                    NormalisableRange<float> (-80.0f, -20.0f, 1.0f), -50.0f,
                    AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int) { return String (v, 0) + " dBFS"; })));

    layout.add (std::make_unique<AudioParameterBool> (ParameterID { "freeze", 1 }, "Freeze", false));

    return layout;
}

void FeedbackKillerProcessor::prepareToPlay (double sampleRate, int)
{
    suppressor.prepare (sampleRate, juce::jmax (1, getTotalNumOutputChannels()));
}

bool FeedbackKillerProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet();
    if (out != juce::AudioChannelSet::mono() && out != juce::AudioChannelSet::stereo())
        return false;
    return layouts.getMainInputChannelSet() == out;
}

void FeedbackKillerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    const int numSamples = buffer.getNumSamples();
    for (int ch = getTotalNumInputChannels(); ch < getTotalNumOutputChannels(); ++ch)
        buffer.clear (ch, 0, numSamples);

    if (numSamples <= 0 || buffer.getNumChannels() == 0)
        return;

    if (resetRequested.exchange (false))
        suppressor.reset();

    fbs::Params p;
    p.thresholdDb = pThreshold->load();
    p.maxDepthDb  = pDepth->load();
    p.q           = pQ->load();
    p.maxNotches  = (int) std::lround (pNotches->load());
    p.detectMs    = pDetect->load();
    p.releaseSec  = pRelease->load();
    p.minLevelDb  = pMinLevel->load();
    p.freeze      = pFreeze->load() > 0.5f;
    suppressor.setParams (p);

    float* left  = buffer.getWritePointer (0);
    float* right = buffer.getNumChannels() > 1 ? buffer.getWritePointer (1) : nullptr;
    suppressor.process (left, right, numSamples);
}

juce::AudioProcessorEditor* FeedbackKillerProcessor::createEditor()
{
    return new FeedbackKillerEditor (*this);
}

void FeedbackKillerProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    if (auto xml = state.createXml())
        copyXmlToBinary (*xml, destData);
}

void FeedbackKillerProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
        if (xml->hasTagName (apvts.state.getType()))
            apvts.replaceState (juce::ValueTree::fromXml (*xml));
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new FeedbackKillerProcessor();
}
