#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
using namespace juce;

// slices: hex slice number, '.' = rest. fx: '-' normal, 'r' reverse, '2'-'8' stutter
struct Pattern { const char *name, *slices, *fx; };
static const Pattern patterns[] = {
 {"Straight",     "0123456789abcdef", "----------------"},
 {"Half Loop",    "0123012345674567", "----------------"},
 {"Stutter End",  "0123456789abcccc", "------------2248"},
 {"Ping Pong",    "0011223344332211", "-r-r-r-r-r-r-r-r"},
 {"Trap Rolls",   "0.0.2.224.4.6666", "------3-----2-48"},
 {"Syncopate",    "0..1..2.3..4..5.", "----------------"},
 {"Backwards",    "fedcba9876543210", "rrrrrrrrrrrrrrrr"},
 {"Garage Skip",  "0.12.3.45.67.8.9", "----------------"},
 {"Hook Repeat",  "4567456745674567", "---------------4"},
 {"Glitch Rain",  "09f31c7a2e5b8d46", "2-r-4--3r-2--8-r"},
 {"Offbeat",      ".0.1.2.3.4.5.6.7", "----------------"},
 {"Triplet Dust", "000.333.888.ccc.", "333-333-333-333-"},
 {"Call Answer",  "0123....89ab....", "----------------"},
 {"Reverse Echo", "0.0.4.4.8.8.c.c.", "--r---r---r---r-"},
 {"Machine Gun",  "0000000044444444", "2222444422228888"},
 {"Dembow",       "0..1..2.4..5..6.", "------------2---"},
 {"Scatter",      "7.2a..e1.5.c3..9", "r--2---4--r----3"},
 {"Build Up",     "0000222244446666", "----222244448888"},
 {"Chop Soul",    "0120456489a8cde0", "-------r-------r"},
 {"Sparse Ghost", "0.......8...r...", "--------r-------"}
};

struct Knob { const char *id, *name; float lo, hi, def; };
static const Knob knobs[] = {
 {"stretch","Stretch",0.25f,4,1}, {"pitch","Pitch",-12,12,0}, {"grain","Grain ms",15,150,60},
 {"swing","Swing",0,0.5f,0}, {"glitch","Glitch",0,1,0}, {"glen","Gate Len",0.05f,1,1},
 {"gdepth","Gate Depth",0,1,1}, {"grate","Gate Rate",1,8,1}, {"cutoff","Cutoff",40,20000,20000},
 {"reso","Resonance",0.5f,8,0.7f}, {"drive","Drive",1,10,1}, {"crush","Crush",0,1,0},
 {"dmix","Delay Mix",0,1,0}, {"dtime","Delay 16ths",1,8,3}, {"fback","Feedback",0,0.9f,0.35f},
 {"gain","Output",0,1.5f,0.8f}
};

class Proc : public AudioProcessor {
public:
    AudioProcessorValueTreeState state { *this, nullptr, "S", layout() };
    AudioBuffer<float> sample; double sampleRate = 44100; SpinLock lock;
    std::atomic<int> uiStep { -1 }; std::atomic<float> uiPos { 0 };

    Proc() : AudioProcessor(BusesProperties().withOutput("Out", AudioChannelSet::stereo(), true)) {}

    static AudioProcessorValueTreeState::ParameterLayout layout() {
        AudioProcessorValueTreeState::ParameterLayout l;
        StringArray names; for (auto& p : patterns) names.add(p.name);
        l.add(std::make_unique<AudioParameterChoice>(ParameterID{"preset",1}, "Preset", names, 0));
        l.add(std::make_unique<AudioParameterChoice>(ParameterID{"chops",1}, "Chops", StringArray{"4 chops","8 chops","16 chops"}, 2));
        l.add(std::make_unique<AudioParameterBool>(ParameterID{"reverse",1}, "Reverse", false));
        l.add(std::make_unique<AudioParameterBool>(ParameterID{"play",1}, "Play", false));
        for (auto& k : knobs) {
            NormalisableRange<float> r(k.lo, k.hi);
            if (String(k.id) == "cutoff") r.setSkewForCentre(1000);
            if (String(k.id) == "grate" || String(k.id) == "dtime") r.interval = 1;
            if (String(k.id) == "stretch") r.setSkewForCentre(1);
            l.add(std::make_unique<AudioParameterFloat>(ParameterID{k.id,1}, k.name, r, k.def));
        }
        return l;
    }
    float val(const char* id) const { return state.getRawParameterValue(id)->load(); }

    void load(const File& f) {
        AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<AudioFormatReader> r(fm.createReaderFor(f));
        if (r == nullptr || r->lengthInSamples < 64) return;
        int n = (int) jmin<int64>(r->lengthInSamples, (int64) (r->sampleRate * 120));
        AudioBuffer<float> b(2, n);
        r->read(&b, 0, n, 0, true, true);
        { const SpinLock::ScopedLockType s(lock); std::swap(sample, b); sampleRate = r->sampleRate; }
        state.state.setProperty("file", f.getFullPathName(), nullptr);
    }

    void prepareToPlay(double sr, int block) override {
        filter.prepare({ sr, (uint32) block, 2 });
        delay.setSize(2, (int) (sr * 8)); delay.clear(); write = 0; freeQ = 0;
    }
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& l) const override {
        return l.getMainOutputChannelSet() == AudioChannelSet::stereo();
    }

    void processBlock(AudioBuffer<float>& out, MidiBuffer&) override {
        ScopedNoDenormals nd; out.clear();
        const double sr = getSampleRate();
        double bpm = 120, ppq = freeQ; bool hostPlaying = false;
        if (auto* ph = getPlayHead())
            if (auto pos = ph->getPosition()) {
                if (auto b = pos->getBpm()) bpm = *b;
                if (auto q = pos->getPpqPosition(); q && pos->getIsPlaying()) { ppq = *q; hostPlaying = true; }
            }
        const bool running = hostPlaying || val("play") > 0.5f;
        const double qInc = bpm / 60.0 / sr, len16 = sr * 15.0 / bpm;
        if (running && ! hostPlaying) freeQ += qInc * out.getNumSamples(); else if (! running) freeQ = 0;

        const Pattern& pat = patterns[(int) val("preset")];
        const int chops = 4 << (int) val("chops");
        const bool rev = val("reverse") > 0.5f;
        const float stretch = val("stretch"), swing = val("swing"), glitch = val("glitch"),
            glen = val("glen"), gdepth = val("gdepth"), drive = val("drive"), crush = val("crush"),
            dmix = val("dmix"), fback = val("fback"), gain = val("gain");
        const int grate = roundToInt(val("grate"));
        const double pitch = std::pow(2.0, val("pitch") / 12.0), G = val("grain") * 0.001 * sr, hop = G * 0.5;
        const int dlen = delay.getNumSamples();
        const int dsamp = jlimit(1, dlen - 1, (int) (len16 * roundToInt(val("dtime"))));
        filter.setCutoffFrequency(jmin(val("cutoff"), (float) sr * 0.45f));
        filter.setResonance(val("reso"));
        const float levels = std::pow(2.0f, 16.0f - 13.0f * crush);

        const SpinLock::ScopedTryLockType sl(lock);
        const bool ready = sl.isLocked() && sample.getNumSamples() > 0;
        if (! running) uiStep = -1;

        for (int i = 0; i < out.getNumSamples(); ++i) {
            float v[2] = { 0, 0 };
            if (running && ready) {
                const double s = (ppq + i * qInc) * 4.0;
                const double pair = std::floor(s / 2.0), p = s - pair * 2.0, edge = 1.0 + swing;
                const bool odd = p >= edge;
                const int64 abs = (int64) pair * 2 + (odd ? 1 : 0);
                const int step = (int) (((abs % 16) + 16) % 16);
                const double frac = odd ? (p - edge) / (2.0 - edge) : p / edge;
                const double dur = len16 * (odd ? 2.0 - edge : edge);
                const char c = pat.slices[step], fx = pat.fx[step];
                uiStep = step;
                if (CharacterFunctions::getHexDigitValue((juce_wchar) c) >= 0) {
                    int slice = CharacterFunctions::getHexDigitValue((juce_wchar) c) % chops;
                    int ratchet = (fx >= '2' && fx <= '8') ? fx - '0' : 1;
                    bool back = rev != (fx == 'r');
                    Random rnd(abs * 7919 + 17);
                    rnd.nextInt();
                    if (rnd.nextFloat() < glitch) {
                        switch (rnd.nextInt(3)) {
                            case 0: ratchet = 2 << rnd.nextInt(3); break;
                            case 1: back = ! back; break;
                            default: slice = rnd.nextInt(chops);
                        }
                    }
                    const double seg = dur / ratchet, t = std::fmod(frac * dur, seg);
                    const double ratio = sampleRate / sr;
                    const double sLen = sample.getNumSamples() / (double) chops;
                    const int k = (int) (t / hop);
                    for (int g = jmax(0, k - 1); g <= k; ++g) {
                        const double local = t - g * hop;
                        float w = 0.5f - 0.5f * (float) std::cos(MathConstants<double>::twoPi * local / G);
                        if (g == 0 && local < hop) w = 1.0f;
                        double off = std::fmod((g * hop / stretch + local * pitch) * ratio, sLen);
                        if (back) off = sLen - 1.0 - off;
                        const double at = jlimit(0.0, sample.getNumSamples() - 2.0, slice * sLen + off);
                        const int a = (int) at; const float m = (float) (at - a);
                        for (int ch = 0; ch < 2; ++ch)
                            v[ch] += w * (sample.getSample(ch, a) * (1 - m) + sample.getSample(ch, a + 1) * m);
                        if (g == k) uiPos = (float) (at / sample.getNumSamples());
                    }
                    const double fade = sr * 0.003, pulse = seg / grate, tp = std::fmod(t, pulse);
                    const float edgeEnv = (float) jlimit(0.0, 1.0, jmin(t, seg - t) / fade);
                    const float gate = (float) jlimit(0.0, 1.0, jmin(tp, pulse * glen - tp) / fade);
                    const float env = edgeEnv * ((glen >= 0.999f && grate == 1) ? 1.0f : 1.0f - gdepth * (1.0f - gate));
                    v[0] *= env; v[1] *= env;
                }
            }
            for (int ch = 0; ch < 2; ++ch) {
                float x = v[ch];
                if (drive > 1.001f) x = std::tanh(x * drive) / std::tanh(drive);
                if (crush > 0.001f) x = std::round(x * levels) / levels;
                x = filter.processSample(ch, x);
                const float d = delay.getSample(ch, (write - dsamp + dlen) % dlen);
                delay.setSample(ch, write, x + d * fback);
                out.setSample(ch, i, (x + d * dmix) * gain);
            }
            write = (write + 1) % dlen;
        }
    }

    void getStateInformation(MemoryBlock& m) override {
        if (auto x = state.copyState().createXml()) copyXmlToBinary(*x, m);
    }
    void setStateInformation(const void* d, int n) override {
        if (auto x = getXmlFromBinary(d, n)) {
            state.replaceState(ValueTree::fromXml(*x));
            const String path = state.state.getProperty("file").toString();
            if (path.isNotEmpty()) load(File(path));
        }
    }
    AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const String getName() const override { return "VoxShard"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 4; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const String getProgramName(int) override { return {}; }
    void changeProgramName(int, const String&) override {}
private:
    dsp::StateVariableTPTFilter<float> filter;
    AudioBuffer<float> delay; int write = 0; double freeQ = 0;
};

static const Colour ink(0xff17100f), lime(0xffd7ff3f), coral(0xffff5a4f), violet(0xff8b6cff), cream(0xfffff1d6);

class Editor : public AudioProcessorEditor, public FileDragAndDropTarget, private Timer {
public:
    Editor(Proc& pr) : AudioProcessorEditor(pr), p(pr) {
        for (auto* id : { "preset", "chops" }) {
            auto* b = boxes.add(new ComboBox());
            b->addItemList(dynamic_cast<AudioParameterChoice*>(p.state.getParameter(id))->choices, 1);
            addAndMakeVisible(b);
            boxAtt.add(new AudioProcessorValueTreeState::ComboBoxAttachment(p.state, id, *b));
        }
        for (auto* t : { &reverse, &play }) { t->setColour(ToggleButton::textColourId, cream); t->setColour(ToggleButton::tickColourId, lime); addAndMakeVisible(t); }
        revAtt = std::make_unique<AudioProcessorValueTreeState::ButtonAttachment>(p.state, "reverse", reverse);
        playAtt = std::make_unique<AudioProcessorValueTreeState::ButtonAttachment>(p.state, "play", play);
        addAndMakeVisible(open);
        open.onClick = [this] {
            chooser = std::make_unique<FileChooser>("Load vocal", File(), "*.wav;*.aif;*.aiff;*.mp3;*.flac");
            chooser->launchAsync(FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles,
                [this](const FileChooser& c) { if (c.getResult().existsAsFile()) p.load(c.getResult()); });
        };
        int i = 0;
        for (auto& k : knobs) {
            auto* s = sliders.add(new Slider(Slider::RotaryHorizontalVerticalDrag, Slider::TextBoxBelow));
            s->setColour(Slider::rotarySliderFillColourId, i < 5 ? lime : i < 8 ? coral : violet);
            s->setColour(Slider::thumbColourId, cream);
            s->setColour(Slider::textBoxTextColourId, cream);
            addAndMakeVisible(s);
            att.add(new AudioProcessorValueTreeState::SliderAttachment(p.state, k.id, *s));
            s->setNumDecimalPlacesToDisplay(2);
            auto* l = labels.add(new Label({}, k.name));
            l->setJustificationType(Justification::centred);
            l->setColour(Label::textColourId, cream);
            addAndMakeVisible(l); ++i;
        }
        setSize(820, 560); startTimerHz(30);
    }
    bool isInterestedInFileDrag(const StringArray&) override { return true; }
    void filesDropped(const StringArray& f, int, int) override { p.load(File(f[0])); }
    void timerCallback() override { repaint(); }

    void paint(Graphics& g) override {
        g.fillAll(ink);
        g.setColour(coral); g.setFont(FontOptions(26.0f, Font::bold));
        g.drawText("VOXSHARD", 16, 8, 200, 34, Justification::left);
        Rectangle<int> w(16, 52, 788, 150);
        g.setColour(cream.withAlpha(0.07f)); g.fillRoundedRectangle(w.toFloat(), 10);
        {
            const SpinLock::ScopedLockType sl(p.lock);
            const int n = p.sample.getNumSamples();
            if (n == 0) { g.setColour(cream); g.setFont(FontOptions(18.0f)); g.drawText("Drop a vocal here", w, Justification::centred); }
            else for (int x = 0; x < w.getWidth(); ++x) {
                const int a = (int) ((int64) x * n / w.getWidth());
                const float m = p.sample.getMagnitude(a, jmax(1, jmin(n / w.getWidth(), n - a))) * 70;
                g.setColour(violet.interpolatedWith(coral, x / (float) w.getWidth()));
                g.drawVerticalLine(w.getX() + x, w.getCentreY() - m, w.getCentreY() + m + 1);
            }
        }
        const int chops = 4 << (int) p.val("chops");
        g.setColour(cream.withAlpha(0.3f));
        for (int c = 1; c < chops; ++c) g.drawVerticalLine(w.getX() + c * w.getWidth() / chops, 52.0f, 202.0f);
        const int now = p.uiStep;
        if (now >= 0) { g.setColour(lime); g.fillRect(w.getX() + (int) (p.uiPos * w.getWidth()), 52, 3, 150); }
        const Pattern& pat = patterns[(int) p.val("preset")];
        for (int s = 0; s < 16; ++s) {
            Rectangle<int> r(16 + s * 49 + (s / 4) * 2, 212, 46, 36);
            const char f = pat.fx[s];
            const bool hit = CharacterFunctions::getHexDigitValue((juce_wchar) pat.slices[s]) >= 0;
            g.setColour(s == now ? lime : ! hit ? cream.withAlpha(0.08f) : f == 'r' ? violet : f != '-' ? coral : cream.withAlpha(0.35f));
            g.fillRoundedRectangle(r.toFloat(), 6);
            g.setColour(ink);
            if (hit && f != '-') g.drawText(String::charToString((juce_wchar) f), r, Justification::centred);
        }
    }
    void resized() override {
        open.setBounds(220, 12, 100, 28); boxes[0]->setBounds(330, 12, 180, 28);
        boxes[1]->setBounds(520, 12, 100, 28); reverse.setBounds(630, 12, 95, 28); play.setBounds(730, 12, 80, 28);
        for (int i = 0; i < sliders.size(); ++i) {
            const int x = 16 + (i % 8) * 99, y = 260 + (i / 8) * 145;
            labels[i]->setBounds(x, y, 95, 20); sliders[i]->setBounds(x, y + 22, 95, 110);
        }
    }
private:
    Proc& p;
    OwnedArray<Slider> sliders; OwnedArray<Label> labels; OwnedArray<ComboBox> boxes;
    OwnedArray<AudioProcessorValueTreeState::SliderAttachment> att;
    OwnedArray<AudioProcessorValueTreeState::ComboBoxAttachment> boxAtt;
    ToggleButton reverse { "Reverse" }, play { "Play" };
    std::unique_ptr<AudioProcessorValueTreeState::ButtonAttachment> revAtt, playAtt;
    TextButton open { "Load vocal" };
    std::unique_ptr<FileChooser> chooser;
};

AudioProcessorEditor* Proc::createEditor() { return new Editor(*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Proc(); }
