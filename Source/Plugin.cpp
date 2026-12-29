#include <juce_audio_utils/juce_audio_utils.h>

using APVTS = juce::AudioProcessorValueTreeState;
static const char* knobIds[]   = { "width", "carve", "punch", "low", "inst", "energy" };
static const char* knobNames[] = { "WIDTH", "VOCAL SPACE", "PUNCH", "LOW END", "INSTRUMENTS", "ENERGY" };

static APVTS::ParameterLayout makeLayout()
{
    APVTS::ParameterLayout l;
    auto add = [&l] (const char* id, const char* name, float lo, float hi, float def) {
        l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { id, 1 }, name,
               juce::NormalisableRange<float> (lo, hi, 0.1f), def));
    };
    for (int i = 0; i < 6; ++i) add (knobIds[i], knobNames[i], 0.0f, 100.0f, 0.0f);
    add ("in", "Input dB", -18.0f, 18.0f, 0.0f);
    add ("out", "Output dB", -18.0f, 18.0f, 0.0f);
    add ("ceil", "Ceiling dB", -12.0f, 0.0f, 0.0f);
    l.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "clip", 1 }, "Clipper", false));
    return l;
}

class Editor : public juce::AudioProcessorEditor
{
public:
    Editor (juce::AudioProcessor& p, APVTS& s) : AudioProcessorEditor (p)
    {
        const char* ids[] = { "width", "carve", "punch", "low", "inst", "energy", "in", "out", "ceil" };
        const char* names[] = { "WIDTH", "VOCAL SPACE", "PUNCH", "LOW END", "INSTRUMENTS", "ENERGY",
                                "INPUT dB", "OUTPUT dB", "CEILING dB" };
        for (int i = 0; i < 9; ++i)
        {
            auto& k = knobs[i];
            k.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            k.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 70, 18);
            k.setColour (juce::Slider::rotarySliderFillColourId, juce::Colours::orange);
            addAndMakeVisible (k);
            att[i] = std::make_unique<APVTS::SliderAttachment> (s, ids[i], k);
            labels[i].setText (names[i], juce::dontSendNotification);
            labels[i].setJustificationType (juce::Justification::centred);
            addAndMakeVisible (labels[i]);
        }
        addAndMakeVisible (clip);
        clipAtt = std::make_unique<APVTS::ButtonAttachment> (s, "clip", clip);
        setSize (600, 420);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff17202a));
        g.setColour (juce::Colours::orange);
        g.setFont (juce::FontOptions (24.0f, juce::Font::bold));
        g.drawText ("YOMINBEAT", 20, 10, 300, 36, juce::Justification::centredLeft);
        g.setFont (juce::FontOptions (13.0f));
        g.drawText ("by YOMIN", 190, 14, 100, 30, juce::Justification::centredLeft);
    }

    void resized() override
    {
        clip.setBounds (480, 14, 100, 28);
        for (int i = 0; i < 9; ++i)
        {
            int x = (i % 3) * 200, y = 55 + (i / 3) * 120;
            labels[i].setBounds (x, y, 200, 18);
            knobs[i].setBounds (x + 50, y + 18, 100, 98);
        }
    }

private:
    juce::Slider knobs[9];
    juce::Label labels[9];
    juce::ToggleButton clip { "CLIPPER" };
    std::unique_ptr<APVTS::SliderAttachment> att[9];
    std::unique_ptr<APVTS::ButtonAttachment> clipAtt;
};

class BeatDoctor : public juce::AudioProcessor
{
public:
    BeatDoctor() : AudioProcessor (BusesProperties()
        .withInput ("In", juce::AudioChannelSet::stereo())
        .withOutput ("Out", juce::AudioChannelSet::stereo())) {}

    void prepareToPlay (double rate, int) override
    {
        sr = rate;
        for (auto* f : { &carve, &inst, &lowL, &lowR, &airL, &airR }) f->reset();
        fast = slow = 0.0f;
        fastCoef = (float) std::exp (-1.0 / (0.002 * sr));
        slowCoef = (float) std::exp (-1.0 / (0.050 * sr));
    }
    void releaseResources() override {}

    bool isBusesLayoutSupported (const BusesLayout& l) const override
    {
        return l.getMainInputChannelSet() == juce::AudioChannelSet::stereo()
            && l.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
    }

    void processBlock (juce::AudioBuffer<float>& buf, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        auto get = [this] (const char* id) { return state.getRawParameterValue (id)->load(); };
        auto db = [] (float d) { return juce::Decibels::decibelsToGain (d); };
        using C = juce::IIRCoefficients;

        const float width = get ("width") / 100, punch = get ("punch") / 100, energy = get ("energy") / 100;
        carve.setCoefficients (C::makePeakFilter (sr, 2500.0, 0.8, db (-6.0f * get ("carve") / 100)));
        inst.setCoefficients (C::makePeakFilter (sr, 1800.0, 0.6, db (5.0f * get ("inst") / 100)));
        const auto low = C::makeLowShelf (sr, 100.0, 0.7, db (6.0f * get ("low") / 100));
        const auto air = C::makeHighShelf (sr, 8000.0, 0.7, db (4.0f * energy));
        lowL.setCoefficients (low); lowR.setCoefficients (low);
        airL.setCoefficients (air); airR.setCoefficients (air);

        const float inGain = db (get ("in")), outGain = db (get ("out")), ceiling = db (get ("ceil"));
        const bool clipping = get ("clip") > 0.5f;
        auto* L = buf.getWritePointer (0);
        auto* R = buf.getWritePointer (1);

        for (int i = 0; i < buf.getNumSamples(); ++i)
        {
            float l = L[i] * inGain, r = R[i] * inGain;

            // mid/side: carve room for vocals in the centre, lift the sides
            float m = carve.processSingleSampleRaw (0.5f * (l + r));
            float s = inst.processSingleSampleRaw (0.5f * (l - r)) * (1.0f + width);
            l = airL.processSingleSampleRaw (lowL.processSingleSampleRaw (m + s));
            r = airR.processSingleSampleRaw (lowR.processSingleSampleRaw (m - s));

            // transient boost
            const float level = juce::jmax (std::abs (l), std::abs (r));
            fast = level + fastCoef * (fast - level);
            slow = level + slowCoef * (slow - level);
            const float hit = juce::jlimit (0.0f, 1.0f, fast / (slow + 1.0e-6f) - 1.0f);
            l *= 1.0f + punch * hit;
            r *= 1.0f + punch * hit;

            // gentle saturation
            l += 0.5f * energy * (std::tanh (l) - l);
            r += 0.5f * energy * (std::tanh (r) - r);

            l *= outGain; r *= outGain;
            if (clipping)
            {
                l = juce::jlimit (-ceiling, ceiling, l);
                r = juce::jlimit (-ceiling, ceiling, r);
            }
            L[i] = l; R[i] = r;
        }
    }

    juce::AudioProcessorEditor* createEditor() override { return new Editor (*this, state); }
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "YOMINBEAT"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& d) override
    {
        if (auto xml = state.copyState().createXml()) copyXmlToBinary (*xml, d);
    }
    void setStateInformation (const void* d, int n) override
    {
        if (auto xml = getXmlFromBinary (d, n)) state.replaceState (juce::ValueTree::fromXml (*xml));
    }

private:
    APVTS state { *this, nullptr, "STATE", makeLayout() };
    juce::IIRFilter carve, inst, lowL, lowR, airL, airR;
    double sr = 44100.0;
    float fast = 0, slow = 0, fastCoef = 0, slowCoef = 0;
};

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new BeatDoctor(); }
