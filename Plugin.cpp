#include <JuceHeader.h>
using APF = juce::AudioParameterFloat;
using APC = juce::AudioParameterChoice;

static const char* ids[] = { "tune", "clarity", "comp", "reverb", "delay", "grit",
                             "body", "gate", "double", "phone", "pitch", "volume" };
static const char* names[] = { "Tune", "Klarheit", "Kompression", "Hall", "Echo", "Rauheit",
                               "Tiefen", "Noise Gate", "Dopplung", "Telefon", "Stimmlage", "Pegel" };

// Sofort-Presets (ohne KI), Reihenfolge wie ids, ohne Pegel
struct Preset { const char* name; float v[11]; };
static const Preset presets[] = {
    { "Natur",   { .15f,.50f,.40f,.15f,.00f,.00f,.50f,.20f,.00f,.00f,.50f } },
    { "Trap",    { 1.0f,.65f,.70f,.35f,.35f,.15f,.45f,.35f,.30f,.00f,.50f } },
    { "Pop",     { .55f,.70f,.65f,.35f,.20f,.05f,.50f,.25f,.45f,.00f,.50f } },
    { "Lo-Fi",   { .40f,.30f,.60f,.30f,.25f,.50f,.55f,.20f,.00f,.55f,.50f } },
    { "Telefon", { .20f,.50f,.60f,.00f,.00f,.25f,.50f,.20f,.00f,1.0f,.50f } },
    { "Reset",   { .00f,.50f,.00f,.00f,.00f,.00f,.50f,.00f,.00f,.00f,.50f } },
};

// Stil-Tabelle: Suchwort + Werte 0..1 (Reihenfolge wie oben, -1 = unveraendert)
struct Style { const char* word; float v[6]; };
static const Style styles[] = {
    { "lil peep",      { .65f, .35f, .70f, .45f, .30f, .35f } },
    { "travis",        { 1.0f, .60f, .70f, .45f, .40f, .20f } },
    { "weeknd",        { .60f, .70f, .60f, .50f, .30f, .05f } },
    { "billie",        { .30f, .65f, .80f, .25f, .10f, .00f } },
    { "natuerlich",    { .15f, .50f, .40f, .15f, .00f, .00f } },
    { "autotune",      { 1.0f, -1, -1, -1, -1, -1 } },
    { "klar",          { -1, .80f, -1, -1, -1, -1 } },
    { "dumpf",         { -1, .15f, -1, -1, -1, -1 } },
    { "trocken",       { -1, -1, -1, .00f, .00f, -1 } },
    { "hall",          { -1, -1, -1, .70f, -1, -1 } },
    { "echo",          { -1, -1, -1, -1, .60f, -1 } },
    { "rau",           { -1, -1, -1, -1, -1, .60f } },
};

class Proc : public juce::AudioProcessor
{
public:
    juce::AudioProcessorValueTreeState state { *this, nullptr, "P", layout() };

    Proc() : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                              .withOutput ("Out", juce::AudioChannelSet::stereo())) {}

    static juce::AudioProcessorValueTreeState::ParameterLayout layout()
    {
        juce::AudioProcessorValueTreeState::ParameterLayout l;
        for (int i = 0; i < 12; ++i)
            l.add (std::make_unique<APF> (juce::ParameterID { ids[i], 1 }, names[i], 0.0f, 1.0f, (i == 1 || i == 6 || i >= 10) ? 0.5f : 0.0f));
        l.add (std::make_unique<APC> (juce::ParameterID { "key", 1 }, "Tonart",
               juce::StringArray { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" }, 0));
        l.add (std::make_unique<APC> (juce::ParameterID { "scale", 1 }, "Skala",
               juce::StringArray { "Dur", "Moll" }, 1));
        return l;
    }

    float get (const char* id) const { return state.getRawParameterValue (id)->load(); }

    void prepareToPlay (double rate, int block) override
    {
        sr = rate;
        juce::dsp::ProcessSpec spec { rate, (juce::uint32) block, 2 };
        lowCut.prepare (spec); shelf.prepare (spec); compressor.prepare (spec); reverb.prepare (spec);
        body.prepare (spec); lowPass.prepare (spec); chorus.prepare (spec);
        env = 0.0f; gateGain = 1.0f;
        compressor.setAttack (5.0f); compressor.setRelease (120.0f);
        shiftBuf.setSize (2, 1 << 15); shiftBuf.clear();
        echoBuf.setSize (2, (int) (rate * 0.33)); echoBuf.clear();
        history.fill (0.0f);
        write = echoPos = count = 0; phase = 0.0f; ratio = target = 1.0f;
    }
    void releaseResources() override {}

    // Grundfrequenz schaetzen (YIN, vereinfacht); 0 = kein klarer Ton
    float detectPitch()
    {
        std::array<float, 4096> x;
        for (int i = 0; i < 4096; ++i) x[(size_t) i] = history[(size_t) ((count + i) & 4095)];
        const int minLag = (int) (sr / 800.0), maxLag = juce::jmin ((int) (sr / 70.0), 3000);
        const int start = 4096 - 1024 - maxLag;
        float sum = 0.0f; int best = 0;
        for (int lag = 1; lag < maxLag; ++lag)
        {
            float d = 0.0f;
            for (int i = start; i < start + 1024; ++i)
            {
                const float e = x[(size_t) i] - x[(size_t) (i + lag)];
                d += e * e;
            }
            sum += d;
            const float norm = sum > 0.0f ? d * (float) lag / sum : 1.0f;
            if (best == 0) { if (lag >= minLag && norm < 0.15f) { best = lag; lowest = norm; } }
            else if (norm < lowest) { best = lag; lowest = norm; }
            else break;
        }
        return best > 0 ? (float) sr / (float) best : 0.0f;
    }

    void updateTarget (float amount)
    {
        const float f = detectPitch();
        target = 1.0f;
        if (f <= 0.0f) return;
        const float note = 69.0f + 12.0f * std::log2 (f / 440.0f);
        const int major[] = { 0,2,4,5,7,9,11 }, minor[] = { 0,2,3,5,7,8,10 };
        const int* scale = get ("scale") < 0.5f ? major : minor;
        const int key = (int) get ("key");
        float nearest = note, dist = 100.0f;
        for (int n = (int) note - 2; n <= (int) note + 3; ++n)
            for (int i = 0; i < 7; ++i)
                if ((n - key + 120) % 12 == scale[i] && std::abs ((float) n - note) < dist)
                    { dist = std::abs ((float) n - note); nearest = (float) n; }
        target = std::pow (2.0f, (nearest - note) * amount / 12.0f);
    }

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        const int n = buffer.getNumSamples(), chans = juce::jmin (2, buffer.getNumChannels());
        const float tune = get ("tune"), clarity = get ("clarity"), comp = get ("comp"),
                    rev = get ("reverb"), echo = get ("delay"), grit = get ("grit");
        const float gate = get ("gate"), doubling = get ("double"), phone = get ("phone");
        const float semi = std::round ((get ("pitch") - 0.5f) * 24.0f);
        const float transpose = std::pow (2.0f, semi / 12.0f);
        const bool shifting = tune > 0.01f || semi != 0.0f;
        const float threshold = juce::Decibels::decibelsToGain (-60.0f + 30.0f * gate);
        if (tune <= 0.01f) ratio = target = 1.0f;
        const float window = (float) sr * 0.03f;
        const float glide = 1.0f - std::exp (-1.0f / ((float) sr * (0.001f + (1.0f - tune) * 0.15f)));
        const int mask = shiftBuf.getNumSamples() - 1;

        for (int s = 0; s < n; ++s)
        {
            float level = 0.0f;
            for (int c = 0; c < chans; ++c) level = juce::jmax (level, std::abs (buffer.getSample (c, s)));
            env = juce::jmax (level, env * 0.999f);
            gateGain += ((gate <= 0.01f || env > threshold ? 1.0f : 0.0f) - gateGain) * 0.003f;
            float mono = 0.0f;
            for (int c = 0; c < chans; ++c)
            {
                buffer.setSample (c, s, buffer.getSample (c, s) * gateGain);
                shiftBuf.setSample (c, write, buffer.getSample (c, s));
                mono += buffer.getSample (c, s) / (float) chans;
            }
            history[(size_t) (count & 4095)] = mono;
            if ((++count & 511) == 0 && tune > 0.01f) updateTarget (tune);

            ratio += (target - ratio) * glide;
            phase += (1.0f - ratio * transpose) / window;
            phase -= std::floor (phase);

            if (shifting)
                for (int c = 0; c < chans; ++c)
                {
                    float out = 0.0f;
                    for (int tap = 0; tap < 2; ++tap)
                    {
                        float p = phase + 0.5f * (float) tap;
                        p -= std::floor (p);
                        const float pos = (float) (write + mask + 1) - (p * window + 2.0f);
                        const int i = (int) pos;
                        const float a = shiftBuf.getSample (c, i & mask), b = shiftBuf.getSample (c, (i + 1) & mask);
                        const float g = std::sin (juce::MathConstants<float>::pi * p);
                        out += (a + (pos - (float) i) * (b - a)) * g * g;
                    }
                    buffer.setSample (c, s, out);
                }
            write = (write + 1) & mask;
        }

        juce::dsp::AudioBlock<float> block (buffer);
        juce::dsp::ProcessContextReplacing<float> ctx (block);
        *shelf.state = juce::dsp::IIR::ArrayCoefficients<float>::makeHighShelf (sr, 4000.0f, 0.7f,
                         juce::Decibels::decibelsToGain ((clarity - 0.5f) * 16.0f));
        using AC = juce::dsp::IIR::ArrayCoefficients<float>;
        *lowCut.state = AC::makeHighPass (sr, 90.0f * std::pow (500.0f / 90.0f, phone));
        *lowPass.state = AC::makeLowPass (sr, juce::jmin ((float) sr * 0.45f, 20000.0f * std::pow (0.15f, phone)));
        *body.state = AC::makeLowShelf (sr, 200.0f, 0.7f,
                        juce::Decibels::decibelsToGain ((get ("body") - 0.5f) * 16.0f));
        lowCut.process (ctx);
        lowPass.process (ctx);
        body.process (ctx);
        shelf.process (ctx);
        compressor.setThreshold (-30.0f * comp);
        compressor.setRatio (1.0f + 5.0f * comp);
        compressor.process (ctx);
        buffer.applyGain (juce::Decibels::decibelsToGain (10.0f * comp));

        chorus.setRate (0.3f); chorus.setDepth (0.15f); chorus.setCentreDelay (20.0f);
        chorus.setFeedback (0.0f); chorus.setMix (doubling * 0.5f);
        chorus.process (ctx);

        const float drive = 1.0f + 6.0f * grit;
        for (int s = 0; s < n; ++s)
        {
            for (int c = 0; c < chans; ++c)
            {
                float x = buffer.getSample (c, s);
                if (grit > 0.01f) x = std::tanh (x * drive) / std::sqrt (drive);
                const float d = echoBuf.getSample (c, echoPos);
                echoBuf.setSample (c, echoPos, x * echo + d * 0.35f);
                buffer.setSample (c, s, x + d * 0.6f);
            }
            echoPos = (echoPos + 1) % echoBuf.getNumSamples();
        }

        reverb.setParameters ({ 0.6f, 0.5f, rev * 0.35f, 0.7f, 1.0f, 0.0f });
        reverb.process (ctx);
        buffer.applyGain (juce::Decibels::decibelsToGain ((get ("volume") - 0.5f) * 24.0f));
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "Stimmlabor"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 3.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock& m) override
    {
        if (auto xml = state.copyState().createXml()) copyXmlToBinary (*xml, m);
    }
    void setStateInformation (const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary (data, size)) state.replaceState (juce::ValueTree::fromXml (*xml));
    }

private:
    using Filter = juce::dsp::ProcessorDuplicator<juce::dsp::IIR::Filter<float>, juce::dsp::IIR::Coefficients<float>>;
    Filter lowCut, shelf, body, lowPass;
    juce::dsp::Chorus<float> chorus;
    float env = 0.0f, gateGain = 1.0f;
    juce::dsp::Compressor<float> compressor;
    juce::dsp::Reverb reverb;
    juce::AudioBuffer<float> shiftBuf, echoBuf;
    std::array<float, 4096> history {};
    double sr = 44100.0;
    int write = 0, echoPos = 0, count = 0;
    float phase = 0.0f, ratio = 1.0f, target = 1.0f, lowest = 1.0f;
};

class Look : public juce::LookAndFeel_V4
{
public:
    const juce::Colour panel { 0xff1c1e26 }, accent { 0xff7cf2c4 };
    Look()
    {
        setColour (juce::TextEditor::backgroundColourId, panel);
        setColour (juce::ComboBox::backgroundColourId, panel);
        setColour (juce::TextButton::buttonColourId, panel);
        setColour (juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
        setColour (juce::ComboBox::outlineColourId, juce::Colours::transparentBlack);
        setColour (juce::TextEditor::focusedOutlineColourId, accent);
    }
    void drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos,
                           float from, float to, juce::Slider&) override
    {
        const auto area = juce::Rectangle<int> (x, y, w, h).toFloat();
        const float r = juce::jmin (area.getWidth(), area.getHeight()) * 0.5f - 6.0f;
        juce::Path back, value;
        back.addCentredArc (area.getCentreX(), area.getCentreY(), r, r, 0.0f, from, to, true);
        value.addCentredArc (area.getCentreX(), area.getCentreY(), r, r, 0.0f, from, from + pos * (to - from), true);
        const juce::PathStrokeType stroke (5.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);
        g.setColour (panel.brighter (0.2f));  g.strokePath (back, stroke);
        g.setColour (accent);                 g.strokePath (value, stroke);
        g.setColour (juce::Colours::white);
        g.setFont (15.0f);
        g.drawText (juce::String (juce::roundToInt (pos * 100.0f)), area, juce::Justification::centred);
    }
};

class Editor : public juce::AudioProcessorEditor
{
public:
    explicit Editor (Proc& p) : AudioProcessorEditor (p), proc (p)
    {
        setLookAndFeel (&look);
        for (int i = 0; i < 6; ++i)
        {
            buttons[i].setButtonText (presets[i].name);
            buttons[i].onClick = [this, i]
            {
                for (int k = 0; k < 11; ++k) setValue (ids[k], presets[i].v[k]);
                info.setText (juce::String ("Preset: ") + presets[i].name, juce::dontSendNotification);
            };
            addAndMakeVisible (buttons[i]);
        }
        addAndMakeVisible (input);
        input.setTextToShowWhenEmpty ("z.B. wie Lil Peep, mehr Hall  (Enter)", juce::Colours::grey);
        input.onReturnKey = [this] { apply(); };
        addAndMakeVisible (info);
        for (int i = 0; i < 12; ++i)
        {
            auto& k = knobs[i];
            addAndMakeVisible (k);
            k.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            k.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
            attach[i] = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (p.state, ids[i], k);
            addAndMakeVisible (labels[i]);
            labels[i].setText (names[i], juce::dontSendNotification);
            labels[i].setJustificationType (juce::Justification::centred);
        }
        setupBox (keyBox, "key", keyAttach);
        setupBox (scaleBox, "scale", scaleAttach);
        setSize (720, 450);
    }

    ~Editor() override { setLookAndFeel (nullptr); }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff111218));
        g.setColour (look.accent);
        g.setFont (22.0f);
        g.drawText ("STIMMLABOR", 24, 14, 300, 30, juce::Justification::centredLeft);
        g.setColour (look.panel.withAlpha (0.5f));
        g.fillRoundedRectangle (16.0f, 180.0f, 688.0f, 124.0f, 12.0f);
        g.fillRoundedRectangle (16.0f, 312.0f, 688.0f, 124.0f, 12.0f);
    }

    void resized() override
    {
        keyBox.setBounds (504, 16, 80, 28);
        scaleBox.setBounds (594, 16, 102, 28);
        input.setBounds (24, 58, 672, 38);
        for (int i = 0; i < 6; ++i) buttons[i].setBounds (24 + i * 113, 108, 107, 30);
        info.setBounds (24, 146, 672, 24);
        for (int i = 0; i < 12; ++i)
        {
            const int x = 24 + (i % 6) * 112, y = 186 + (i / 6) * 132;
            knobs[i].setBounds (x, y, 112, 90);
            labels[i].setBounds (x, y + 90, 112, 22);
        }
    }

private:
    using BoxAttach = juce::AudioProcessorValueTreeState::ComboBoxAttachment;
    void setupBox (juce::ComboBox& box, const char* id, std::unique_ptr<BoxAttach>& a)
    {
        addAndMakeVisible (box);
        box.addItemList (dynamic_cast<APC*> (proc.state.getParameter (id))->choices, 1);
        a = std::make_unique<BoxAttach> (proc.state, id, box);
    }

    // KI fragen (eigener Thread, damit die Oberflaeche nicht einfriert)
    static juce::var askAI (const juce::String& wish, const juce::String& key)
    {
        const juce::String rules = "You set a vocal effect chain. The user names an artist (any country, "
            "including German rap and pop such as Cro or Apache 207) or a sound. "
            "Reply with JSON only: {\"tune\":x,\"clarity\":x,\"comp\":x,\"reverb\":x,\"delay\":x,\"grit\":x,\"body\":x,\"gate\":x,\"double\":x,\"phone\":x,\"pitch\":x}, "
            "each 0 to 1. tune: pitch correction strength. clarity: 0.5 is neutral treble. body: 0.5 is neutral bass. double: vocal doubling. phone: telephone filter. "
            "pitch: transposition, keep 0.5 unless the user asks for a higher or deeper voice. "
            "If the user only asks for a change, start from the current values they are given.";
        const auto body = "{\"system_instruction\":{\"parts\":[{\"text\":" + juce::JSON::toString (juce::var (rules))
                        + "}]},\"contents\":[{\"parts\":[{\"text\":" + juce::JSON::toString (juce::var (wish)) + "}]}]}";

        int status = 0;
        auto stream = juce::URL ("https://generativelanguage.googleapis.com/v1beta/models/gemini-3.8-flash:generateContent")
            .withPOSTData (body)
            .createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress)
                .withExtraHeaders ("x-goog-api-key: " + key + "\r\ncontent-type: application/json")
                .withConnectionTimeoutMs (60000)
                .withStatusCode (&status));
        if (stream == nullptr || status != 200) return juce::var (status);

        const auto reply = juce::JSON::parse (stream->readEntireStreamAsString());
        if (auto* parts = reply["candidates"][0]["content"]["parts"].getArray())
        {
            juce::String t;
            for (auto& part : *parts) t << part["text"].toString();
            return juce::JSON::parse (t.substring (t.indexOfChar ('{'), t.lastIndexOfChar ('}') + 1));
        }
        return juce::var (status);
    }

    void setValue (const char* id, float v)
    {
        auto* param = proc.state.getParameter (id);
        param->beginChangeGesture();
        param->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, v));
        param->endChangeGesture();
    }

    void apply()
    {
        const auto keyFile = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                                 .getChildFile ("Stimmlabor/key.txt");
        const auto key = keyFile.loadFileAsString().trim();
        if (key.isEmpty()) { applyKeywords(); return; }

        auto wish = input.getText() + "\nCurrent values:";
        for (auto* id : ids) wish << " " << id << "=" << juce::String (proc.get (id), 2);

        info.setText ("KI denkt nach...", juce::dontSendNotification);
        input.setEnabled (false);
        juce::Component::SafePointer<Editor> safe (this);
        juce::Thread::launch ([safe, wish, key]
        {
            const auto result = askAI (wish, key);
            juce::MessageManager::callAsync ([safe, result]
            {
                if (safe == nullptr) return;
                safe->input.setEnabled (true);
                int applied = 0;
                for (auto* id : ids)
                    if (result.hasProperty (id)) { safe->setValue (id, (float) result[id]); ++applied; }
                safe->info.setText (applied > 0 ? juce::String ("Eingestellt")
                                                : "KI-Fehler, Code " + result.toString(), juce::dontSendNotification);
            });
        });
    }

    void applyKeywords()
    {
        // ganze Woerter vergleichen, damit "rau" nicht in "Frau" trifft
        const auto text = " " + input.getText().toLowerCase().replace (juce::String::fromUTF8 ("\xc3\xbc"), "ue").replaceCharacters (",.!?", "    ") + " ";
        juce::StringArray found;
        for (auto& st : styles)
            if (text.contains (" " + juce::String (st.word) + " ") || (juce::String (st.word).length() > 5 && text.contains (st.word)))
            {
                found.add (st.word);
                for (int i = 0; i < 6; ++i)
                    if (st.v[i] >= 0.0f)
                        setValue (ids[i], st.v[i]);
            }
        info.setText (found.isEmpty() ? "Kein API-Key: nur Stichwoerter" : "Eingestellt: " + found.joinIntoString (", "),
                      juce::dontSendNotification);
    }

    Look look;
    juce::TextButton buttons[6];
    Proc& proc;
    juce::TextEditor input;
    juce::Label info, labels[12];
    juce::Slider knobs[12];
    juce::ComboBox keyBox, scaleBox;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attach[12];
    std::unique_ptr<BoxAttach> keyAttach, scaleAttach;
};

juce::AudioProcessorEditor* Proc::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Proc(); }
