#include <juce_audio_utils/juce_audio_utils.h>
#include <array>
#include <atomic>

static constexpr int numDrums = 8;
static const char* drumNames[numDrums] = { "Kick", "Snare", "Clap", "Closed Hat", "Open Hat", "Low Tom", "High Tom", "Crash" };
static const int gmNotes[numDrums] = { 36, 38, 39, 42, 46, 45, 50, 49 };

static juce::String pid (const char* what, int i) { return what + juce::String (i); }

struct Voice
{
    bool active = false;
    double t = 0, phase = 0;
    double osc[6] = {};
    float velocity = 1, lp = 0;
};

class EasyDrums : public juce::AudioProcessor
{
public:
    juce::AudioProcessorValueTreeState params;
    std::array<std::atomic<bool>, numDrums> clicked {};

    EasyDrums()
        : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
          params (*this, nullptr, "EasyDrums", layout()) {}

    static juce::AudioProcessorValueTreeState::ParameterLayout layout()
    {
        juce::AudioProcessorValueTreeState::ParameterLayout l;
        for (int i = 0; i < numDrums; ++i)
        {
            juce::String n (drumNames[i]);
            l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { pid ("vol", i), 1 }, n + " Volume",
                       juce::NormalisableRange<float> (0.0f, 1.0f), 0.8f));
            l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { pid ("tune", i), 1 }, n + " Tune",
                       juce::NormalisableRange<float> (-12.0f, 12.0f, 0.1f), 0.0f));
            l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { pid ("decay", i), 1 }, n + " Decay",
                       juce::NormalisableRange<float> (0.3f, 2.0f, 0.01f), 1.0f));
        }
        return l;
    }

    void prepareToPlay (double rate, int) override { sampleRate = rate; for (auto& v : voices) v = {}; }
    void releaseResources() override {}

    void trigger (int i, float velocity)
    {
        if (i == 3) voices[4].active = false;   // closed hat chokes open hat
        voices[i] = {};
        voices[i].active = true;
        voices[i].velocity = velocity;
    }

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override
    {
        juce::ScopedNoDenormals noDenormals;
        buffer.clear();

        for (int i = 0; i < numDrums; ++i)
            if (clicked[i].exchange (false))
                trigger (i, 0.9f);

        float vol[numDrums], pitch[numDrums], decay[numDrums];
        for (int i = 0; i < numDrums; ++i)
        {
            vol[i]   = params.getRawParameterValue (pid ("vol", i))->load();
            pitch[i] = std::pow (2.0f, params.getRawParameterValue (pid ("tune", i))->load() / 12.0f);
            decay[i] = params.getRawParameterValue (pid ("decay", i))->load();
        }

        auto next = midi.cbegin();
        for (int s = 0; s < buffer.getNumSamples(); ++s)
        {
            for (; next != midi.cend() && (*next).samplePosition <= s; ++next)
            {
                auto m = (*next).getMessage();
                if (! m.isNoteOn()) continue;
                for (int i = 0; i < numDrums; ++i)
                    if (m.getNoteNumber() == gmNotes[i] || m.getNoteNumber() == 60 + i)
                        trigger (i, m.getFloatVelocity());
            }

            float mix = 0;
            for (int i = 0; i < numDrums; ++i)
                if (voices[i].active)
                    mix += render (i, voices[i], pitch[i], decay[i]) * vol[i] * voices[i].velocity;

            mix = std::tanh (mix * 0.7f);
            for (int c = 0; c < buffer.getNumChannels(); ++c)
                buffer.setSample (c, s, mix);
        }
        midi.clear();
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "Easy Drums"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 4.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& data) override
    {
        if (auto xml = params.copyState().createXml())
            copyXmlToBinary (*xml, data);
    }

    void setStateInformation (const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary (data, size))
            if (xml->hasTagName (params.state.getType()))
                params.replaceState (juce::ValueTree::fromXml (*xml));
    }

private:
    double sampleRate = 44100;
    std::array<Voice, numDrums> voices;
    juce::Random random;

    float render (int i, Voice& v, float pitch, float decay)
    {
        const double t = v.t, dt = 1.0 / sampleRate;
        v.t += dt;

        auto env   = [&] (double seconds) { return (float) std::exp (-t / (seconds * decay)); };
        auto sine  = [&] (double hz) { v.phase += hz * pitch * dt; return (float) std::sin (juce::MathConstants<double>::twoPi * v.phase); };
        auto noise = [&] { return random.nextFloat() * 2.0f - 1.0f; };
        auto highpass = [&] (float x, double hz)
        {
            v.lp += (float) (1.0 - std::exp (-juce::MathConstants<double>::twoPi * hz * dt)) * (x - v.lp);
            return x - v.lp;
        };
        auto metal = [&]
        {
            static const double hz[6] = { 205.3, 304.4, 369.6, 522.7, 540.0, 800.0 };
            float sum = 0;
            for (int k = 0; k < 6; ++k)
            {
                v.osc[k] = std::fmod (v.osc[k] + hz[k] * pitch * dt, 1.0);
                sum += v.osc[k] < 0.5 ? 1.0f : -1.0f;
            }
            return sum / 6.0f;
        };

        double length = 0.3;   // time constant of the longest part
        float out = 0;

        switch (i)
        {
            case 0: length = 0.18; out = sine (50.0 * (1.0 + 3.0 * std::exp (-t * 30.0))) * env (length) * 1.3f; break;
            case 1: length = 0.12; out = sine (185.0) * env (0.07) * 0.7f + highpass (noise(), 1500.0 * pitch) * env (length) * 0.7f; break;
            case 2:
            {
                length = 0.12;
                float burst = t < 0.03 ? (float) std::exp (-std::fmod (t, 0.01) * 400.0) : env (length) * std::exp (0.03f / (0.12f * decay));
                out = highpass (noise(), 900.0 * pitch) * burst * 0.8f;
                break;
            }
            case 3: length = 0.04; out = highpass (metal() + noise() * 0.4f, 7000.0) * env (length); break;
            case 4: length = 0.25; out = highpass (metal() + noise() * 0.4f, 7000.0) * env (length); break;
            case 5: length = 0.22; out = sine (95.0 * (1.0 + 0.5 * std::exp (-t * 20.0))) * env (length); break;
            case 6: length = 0.18; out = sine (160.0 * (1.0 + 0.5 * std::exp (-t * 20.0))) * env (length); break;
            default: length = 0.7; out = highpass (metal() * 0.6f + noise() * 0.6f, 4000.0 * pitch) * env (length) * 0.7f; break;
        }

        if (t > length * decay * 8.0) v.active = false;
        return out;
    }
};

class Editor : public juce::AudioProcessorEditor
{
public:
    explicit Editor (EasyDrums& p) : AudioProcessorEditor (p)
    {
        for (int i = 0; i < numDrums; ++i)
        {
            auto colour = juce::Colour::fromHSV (i / (float) numDrums, 0.55f, 0.9f, 1.0f);
            auto& pad = pads[i];
            pad.setButtonText (drumNames[i]);
            pad.setColour (juce::TextButton::buttonColourId, colour);
            pad.setColour (juce::TextButton::textColourOffId, juce::Colours::black);
            pad.setTriggeredOnMouseDown (true);
            pad.onClick = [&p, i] { p.clicked[i] = true; };
            addAndMakeVisible (pad);

            const char* ids[3] = { "vol", "tune", "decay" };
            const char* labels[3] = { "Volume", "Tune", "Decay" };
            for (int k = 0; k < 3; ++k)
            {
                auto& knob = knobs[i][k];
                knob.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
                knob.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
                knob.setPopupDisplayEnabled (true, false, this);
                knob.setColour (juce::Slider::rotarySliderFillColourId, colour);
                addAndMakeVisible (knob);
                attachments.add (new juce::AudioProcessorValueTreeState::SliderAttachment (p.params, pid (ids[k], i), knob));
                knob.setDoubleClickReturnValue (true, k == 0 ? 0.8 : k == 1 ? 0.0 : 1.0);

                auto* label = captions.add (new juce::Label ({}, labels[k]));
                label->setJustificationType (juce::Justification::centred);
                addAndMakeVisible (label);
            }
        }
        setSize (760, 390);
    }

    void paint (juce::Graphics& g) override { g.fillAll (juce::Colour (0xff23262d)); }

    void resized() override
    {
        auto area = getLocalBounds().reduced (8);
        const int width = area.getWidth() / numDrums;
        for (int i = 0; i < numDrums; ++i)
        {
            auto column = area.removeFromLeft (width).reduced (3, 0);
            pads[i].setBounds (column.removeFromTop (100));
            for (int k = 0; k < 3; ++k)
            {
                knobs[i][k].setBounds (column.removeFromTop (70));
                captions[i * 3 + k]->setBounds (column.removeFromTop (20));
            }
        }
    }

private:
    juce::TextButton pads[numDrums];
    juce::Slider knobs[numDrums][3];
    juce::OwnedArray<juce::Label> captions;
    juce::OwnedArray<juce::AudioProcessorValueTreeState::SliderAttachment> attachments;
};

juce::AudioProcessorEditor* EasyDrums::createEditor() { return new Editor (*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new EasyDrums(); }
