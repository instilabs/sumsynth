// SPDX-License-Identifier: AGPL-3.0-only
#include "Additive.h"
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
#include <atomic>

namespace {
using namespace juce;
using State = AudioProcessorValueTreeState;
constexpr auto throughId = "through";
const std::array<String, sum::partials>& harmonicIds() {
    static const auto ids = [] {
        std::array<String, sum::partials> values;
        for (int i = 0; i < sum::partials; ++i) values[static_cast<std::size_t>(i)] = "h" + String(i + 1);
        return values;
    }();
    return ids;
}

State::ParameterLayout makeLayout() {
    State::ParameterLayout layout;
    layout.add(std::make_unique<AudioParameterInt>(ParameterID { throughId, 1 }, "Stack through harmonic", 1, sum::partials, 1));
    for (int i = 0; i < sum::partials; ++i)
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID { harmonicIds()[static_cast<std::size_t>(i)], 1 },
            "Harmonic " + String(i + 1), NormalisableRange<float> { -1.0f, 1.0f, 0.0001f }, i == 0 ? 1.f : 0.f));
    return layout;
}

struct Sound final : SynthesiserSound {
    bool appliesToNote(int) override { return true; }
    bool appliesToChannel(int) override { return true; }
};

struct Patch {
    sum::Weights weights {};
    int through = 1;
};

class Voice final : public SynthesiserVoice {
public:
    explicit Voice(std::atomic<int>& referenceNote) : reference(referenceNote) {}
    bool canPlaySound(SynthesiserSound* s) override { return dynamic_cast<Sound*>(s) != nullptr; }
    void set(Patch patch) {
        settings = patch;
        if (isVoiceActive()) update();
    }
    void startNote(int note, float velocity, SynthesiserSound*, int) override {
        const auto rate = getSampleRate();
        if (rate <= 0.0) { clearCurrentNote(); return; }
        reference.store(note, std::memory_order_relaxed);
        hz = sum::frequency(note);
        smooth = static_cast<float>(1.0 - std::exp(-1.0 / (rate * 0.012)));
        oscillator.start(hz, velocity, rate);
        update();
        current = target;
    }
    void stopNote(float, bool allowTail) override {
        if (allowTail) oscillator.release(); else clearCurrentNote();
    }
    void pitchWheelMoved(int) override {}
    void controllerMoved(int, int) override {}
    void renderNextBlock(AudioBuffer<float>& out, int start, int count) override {
        for (int i = 0; i < count; ++i) {
            if (!oscillator.active()) { clearCurrentNote(); break; }
            for (std::size_t h = 0; h < current.size(); ++h) current[h] += smooth * (target[h] - current[h]);
            const auto sample = oscillator.sample(current);
            for (int ch = 0; ch < out.getNumChannels(); ++ch) out.addSample(ch, start + i, sample);
        }
    }
private:
    void update() {
        target = sum::activeWeights(settings.weights, settings.through, hz, getSampleRate());
        const auto gain = sum::headroom(target);
        for (auto& value : target) value *= gain;
    }
    std::atomic<int>& reference;
    Patch settings;
    sum::Oscillator oscillator;
    sum::Weights current {}, target {};
    double hz = 440.0;
    float smooth = 1.f;
};

constexpr int fftOrder = 13;
constexpr int fftSize = 1 << fftOrder;
using Frame = std::array<float, fftSize>;

// Audio thread produces full frames. The editor consumes the newest frame that is
// available. A full queue drops the new frame rather than stalling the callback.
class ScopeQueue {
public:
    void push(const float* samples, int count) {
        while (count > 0) {
            const auto n = std::min(count, fftSize - cursor);
            std::copy_n(samples, n, pending.begin() + cursor);
            cursor += n;
            samples += n;
            count -= n;
            if (cursor == fftSize) {
                const auto write = fifo.write(1);
                if (write.blockSize1 > 0) blocks[static_cast<std::size_t>(write.startIndex1)] = pending;
                cursor = 0;
            }
        }
    }
    bool newest(Frame& frame) {
        const auto read = fifo.read(fifo.getNumReady());
        if (read.blockSize1 + read.blockSize2 == 0) return false;
        const auto last = read.blockSize2 > 0 ? read.startIndex2 + read.blockSize2 - 1
                                             : read.startIndex1 + read.blockSize1 - 1;
        frame = blocks[static_cast<std::size_t>(last)];
        return true;
    }
private:
    AbstractFifo fifo { 4 };
    std::array<Frame, 4> blocks {};
    Frame pending {};
    int cursor = 0;
};

class Processor final : public AudioProcessor {
public:
    Processor() : AudioProcessor(BusesProperties().withOutput("Output", AudioChannelSet::stereo(), true)),
        state(*this, nullptr, "SumsynthParameters", makeLayout()), through(state.getRawParameterValue(throughId)) {
        for (std::size_t i = 0; i < parameters.size(); ++i) parameters[i] = state.getRawParameterValue(harmonicIds()[i]);
        for (auto& voice : voices) { voice = new Voice(reference); synth.addVoice(voice); }
        synth.addSound(new Sound());
    }
    const String getName() const override { return "Sumsynth"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.08; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const String getProgramName(int) override { return {}; }
    void changeProgramName(int, const String&) override {}
    void prepareToPlay(double rate, int) override {
        synth.setCurrentPlaybackSampleRate(rate);
        plotRate.store(rate, std::memory_order_relaxed);
    }
    void releaseResources() override { synth.allNotesOff(0, false); }
    bool isBusesLayoutSupported(const BusesLayout& layout) const override {
        const auto out = layout.getMainOutputChannelSet();
        return out == AudioChannelSet::mono() || out == AudioChannelSet::stereo();
    }
    void processBlock(AudioBuffer<float>& buffer, MidiBuffer& midi) override {
        ScopedNoDenormals noDenormals;
        const auto n = buffer.getNumSamples();
        if (n <= 0) return;
        buffer.clear();
        keyboard.processNextMidiBuffer(midi, 0, n, true);
        const auto patch = readPatch();
        for (auto* voice : voices) voice->set(patch);
        synth.renderNextBlock(buffer, midi, 0, n);
        if (buffer.getNumChannels() > 0 && viewing.load(std::memory_order_relaxed)) scope.push(buffer.getReadPointer(0), n);
    }
    void getStateInformation(MemoryBlock& target) override {
        if (const auto xml = state.copyState().createXml()) copyXmlToBinary(*xml, target);
    }
    void setStateInformation(const void* data, int size) override {
        if (const auto xml = getXmlFromBinary(data, size))
            if (xml->hasTagName(state.state.getType())) state.replaceState(ValueTree::fromXml(*xml));
    }
    bool hasEditor() const override { return true; }
    AudioProcessorEditor* createEditor() override;
    Patch readPatch() const {
        Patch patch;
        patch.through = jlimit(1, sum::partials, roundToInt(through->load(std::memory_order_relaxed)));
        for (std::size_t i = 0; i < parameters.size(); ++i) patch.weights[i] = parameters[i]->load(std::memory_order_relaxed);
        return patch;
    }
    void change(const String& id, float value) {
        if (auto* param = state.getParameter(id)) {
            const auto normalized = param->convertTo0to1(value);
            if (exactlyEqual(normalized, param->getValue())) return;
            param->beginChangeGesture();
            param->setValueNotifyingHost(normalized);
            param->endChangeGesture();
        }
    }
    State state;
    MidiKeyboardState keyboard;
    std::atomic<int> reference { 60 };
    std::atomic<double> plotRate { 48000.0 };
    std::atomic<bool> viewing { false };
    ScopeQueue scope;
private:
    std::atomic<float>* const through;
    std::array<std::atomic<float>*, sum::partials> parameters {};
    Synthesiser synth;
    std::array<Voice*, sum::polyphony> voices {};
};

const Colour surface(0xff10121e), panel(0xff191e31), line(0xff353b54),
    ink(0xffeef4fb), muted(0xffa9b9ce), mint(0xff64edca), amber(0xffffcd82);
Font face(float size, bool bold = false) { return Font(FontOptions(size, bold ? Font::bold : Font::plain)); }
void text(Graphics& g, const String& value, Rectangle<int> box, float size, Colour colour = ink,
          bool bold = false, Justification align = Justification::centredLeft) {
    g.setFont(face(size, bold));
    g.setColour(colour);
    g.drawFittedText(value, box, align, 1, 0.85f);
}
void card(Graphics& g, Rectangle<int> box) {
    g.setColour(panel); g.fillRoundedRectangle(box.toFloat(), 13.0f);
    g.setColour(line); g.drawRoundedRectangle(box.toFloat().reduced(0.5f), 13.0f, 1.0f);
}

class Plots final : public Component, private Timer {
public:
    explicit Plots(Processor& p) : processor(p), fft(fftOrder),
        window(fftSize, dsp::WindowingFunction<float>::hann, false) { startTimerHz(30); }
    void paint(Graphics& g) override {
        auto r = getLocalBounds();
        auto left = r.removeFromLeft((r.getWidth() - 12) / 2);
        r.removeFromLeft(12);
        waveform(g, left);
        spectrum(g, r);
    }
private:
    void timerCallback() override {
        if (processor.scope.newest(samples)) {
            std::copy(samples.begin(), samples.end(), analysis.begin());
            std::fill(analysis.begin() + fftSize, analysis.end(), 0.f);
            window.multiplyWithWindowingTable(analysis.data(), fftSize);
            fft.performFrequencyOnlyForwardTransform(analysis.data(), true);
            hasSignal = std::any_of(samples.begin(), samples.end(), [](float s) { return std::abs(s) > 0.0001f; });
        }
        repaint();
    }
    void waveform(Graphics& g, Rectangle<int> area) {
        card(g, area);
        auto frame = area.reduced(15, 9);
        auto top = frame.removeFromTop(25);
        auto chip = top.removeFromRight(92);
        text(g, "Waveform", top, 18.f, ink, true);
        text(g, "MODEL SUM", chip, 11.f, amber, true, Justification::centredRight);
        const auto midi = processor.reference.load(std::memory_order_relaxed);
        const auto rate = processor.plotRate.load(std::memory_order_relaxed);
        const auto hz = sum::frequency(midi);
        const auto patch = processor.readPatch();
        const auto active = sum::activeWeights(patch.weights, patch.through, hz, rate);
        const auto noteName = MidiMessage::getMidiNoteName(midi, true, true, 4);
        text(g, noteName + " reference / " + String(hz, 1) + " Hz / two cycles", frame.removeFromTop(19), 12.f, muted);
        auto live = frame.removeFromBottom(53);
        frame.removeFromBottom(8);
        auto chart = frame.reduced(2, 5).toFloat();
        if (chart.isEmpty()) return;
        std::array<float, 769> values {};
        auto peak = 1.45f;
        for (std::size_t i = 0; i < values.size(); ++i) {
            values[i] = sum::wave(active, 2.0 * sum::tau * static_cast<double>(i) / (values.size() - 1));
            peak = std::max(peak, std::abs(values[i]) * 1.075f);
        }
        const auto pointY = [&](float level) { return chart.getCentreY() - level * chart.getHeight() * 0.5f / peak; };
        g.setColour(line);
        for (float level : { -1.f, 0.f, 1.f })
            g.drawHorizontalLine(roundToInt(pointY(level)), chart.getX(), chart.getRight());
        for (float fraction : { 0.f, 0.25f, 0.5f, 0.75f, 1.f })
            g.drawVerticalLine(roundToInt(chart.getX() + fraction * chart.getWidth()), chart.getY(), chart.getBottom());
        Path curve;
        curve.startNewSubPath(chart.getX(), pointY(values[0]));
        for (std::size_t i = 1; i < values.size(); ++i)
            curve.lineTo(chart.getX() + chart.getWidth() * static_cast<float>(i) / (values.size() - 1), pointY(values[i]));
        g.setColour(amber);
        g.strokePath(curve, PathStrokeType(2.f));
        text(g, "OUTPUT WAVE / last 12 ms", live.removeFromTop(16), 10.f, mint, true);
        auto raw = live.reduced(1, 2).toFloat();
        g.setColour(surface);
        g.fillRoundedRectangle(raw, 4.f);
        g.setColour(line);
        g.drawHorizontalLine(roundToInt(raw.getCentreY()), raw.getX(), raw.getRight());
        const int count = jlimit(2, fftSize, roundToInt(rate * 0.012));
        Path output;
        for (int i = 0; i < count; ++i) {
            const auto x = raw.getX() + raw.getWidth() * static_cast<float>(i) / (count - 1);
            const auto s = samples[static_cast<std::size_t>(fftSize - count + i)];
            const auto y = raw.getCentreY() - jlimit(-1.f, 1.f, s * 3.f) * (raw.getHeight() / 2.f - 1.f);
            if (i == 0) output.startNewSubPath(x, y); else output.lineTo(x, y);
        }
        g.setColour(mint);
        g.strokePath(output, PathStrokeType(1.3f));
    }
    void spectrum(Graphics& g, Rectangle<int> area) {
        card(g, area);
        auto frame = area.reduced(15, 9);
        auto top = frame.removeFromTop(25);
        auto chip = top.removeFromRight(92);
        text(g, "Spectrum", top, 18.f, ink, true);
        text(g, "LIVE FFT", chip, 11.f, mint, true, Justification::centredRight);
        text(g, hasSignal ? "Peaks show the frequencies in the audio output" : "Play a note to see its frequencies here", frame.removeFromTop(19), 12.f, muted);
        auto labels = frame.removeFromBottom(19);
        text(g, "Frequency (Hz) / output level (dBFS)", labels, 10.f, muted);
        auto graph = frame.reduced(1, 4);
        graph.removeFromLeft(31); graph.removeFromRight(15); graph.removeFromBottom(16);
        const auto plot = graph.toFloat();
        const auto rate = processor.plotRate.load(std::memory_order_relaxed);
        const auto highHz = std::min(20000.0, rate / 2.0);
        if (highHz <= 20.0 || graph.isEmpty()) return;
        const auto span = std::log(highHz / 20.0);
        const auto toX = [&](double f) { return plot.getX() + plot.getWidth() * static_cast<float>(std::log(f / 20.0) / span); };
        const auto toY = [&](float db) { return jmap(jlimit(-84.f, 0.f, db), -84.f, 0.f, plot.getBottom(), plot.getY()); };
        for (const auto db : { 0, -20, -40, -60, -80 }) {
            const auto y = roundToInt(toY(static_cast<float>(db)));
            g.setColour(line); g.drawHorizontalLine(y, plot.getX(), plot.getRight());
            text(g, String(db), { graph.getX() - 31, y - 7, 26, 14 }, 10.f, muted, false, Justification::centredRight);
        }
        for (const auto f : { 20, 100, 500, 1000, 5000, 10000, 20000 }) {
            if (f > highHz) continue;
            const auto x = roundToInt(toX(f));
            g.setColour(line); g.drawVerticalLine(x, plot.getY(), plot.getBottom());
            text(g, f >= 1000 ? String(f / 1000) + "k" : String(f), { x - 14, graph.getBottom() + 1, 28, 14 }, 10.f, muted, false, Justification::centred);
        }
        if (!hasSignal) return;
        Graphics::ScopedSaveState saved(g);
        g.reduceClipRegion(graph.expanded(1));
        Path live;
        auto previousBin = 0.0;
        for (int x = 0; x < graph.getWidth(); ++x) {
            const auto f = 20.0 * std::exp(span * static_cast<double>(x) / std::max(1, graph.getWidth() - 1));
            const auto bin = f * fftSize / rate;
            const auto lo = jlimit(0, fftSize / 2 - 1, static_cast<int>(bin));
            auto magnitude = jmap(static_cast<float>(bin - lo), analysis[static_cast<std::size_t>(lo)], analysis[static_cast<std::size_t>(lo + 1)]);
            // Peak-hold within each pixel so narrow upper harmonics are not skipped.
            if (x > 0)
                for (int i = static_cast<int>(std::ceil(previousBin)); i <= lo; ++i)
                    magnitude = std::max(magnitude, analysis[static_cast<std::size_t>(i)]);
            previousBin = bin;
            const auto y = toY(Decibels::gainToDecibels(magnitude * (4.f / (fftSize - 1)), -84.f));
            if (x == 0) live.startNewSubPath(plot.getX(), y); else live.lineTo(plot.getX() + static_cast<float>(x), y);
        }
        g.setColour(mint); g.strokePath(live, PathStrokeType(1.55f));
    }
    Processor& processor;
    dsp::FFT fft;
    dsp::WindowingFunction<float> window;
    Frame samples {};
    std::array<float, 2 * fftSize> analysis {};
    bool hasSignal = false;
};

class HarmonicLook final : public LookAndFeel_V4 {
    void drawLinearSlider(Graphics& g, int x, int y, int w, int h, float value, float, float,
                          Slider::SliderStyle, Slider& slider) override {
        const auto midX = static_cast<float>(x) + w * 0.5f;
        const auto middle = static_cast<float>(y) + h * 0.5f;
        const auto width = static_cast<float>(jlimit(7, 19, w - 8));
        const auto inside = slider.getProperties()["inStack"].equals(var(true));
        const auto colour = inside ? (value > middle ? Colour(0xffc2a2ff) : amber) : muted.withAlpha(0.35f);
        g.setColour(surface);
        g.fillRoundedRectangle(midX - width / 2, static_cast<float>(y), width, static_cast<float>(h), 3.f);
        g.setColour(colour);
        if (std::abs(value - middle) > 1.5f)
            g.fillRoundedRectangle(midX - width / 2, std::min(value, middle), width, std::abs(value - middle), 3.f);
        g.setColour(slider.isMouseOverOrDragging() || slider.hasKeyboardFocus(true) ? ink : line.brighter(0.4f));
        g.drawHorizontalLine(roundToInt(middle), midX - width / 2, midX + width / 2);
        if (slider.isMouseOverOrDragging() || slider.hasKeyboardFocus(true))
            g.drawRoundedRectangle(midX - width / 2, static_cast<float>(y), width, static_cast<float>(h), 3.f, 1.0f);
    }
};
class Editor final : public AudioProcessorEditor, private Timer {
public:
    explicit Editor(Processor& p) : AudioProcessorEditor(p), processor(p), plots(p),
        keyboard(p.keyboard, MidiKeyboardComponent::horizontalKeyboard) {
        setLookAndFeel(&look);
        look.setColour(TextButton::buttonColourId, surface.brighter(0.12f));
        look.setColour(TextButton::buttonOnColourId, Colour(0xff4a3763));
        look.setColour(TextButton::textColourOffId, ink);
        look.setColour(TextButton::textColourOnId, ink);
        const std::array<const char*, 4> labels { "Sine", "Square", "Saw", "Triangle" };
        for (std::size_t i = 0; i < recipes.size(); ++i) {
            auto& b = recipes[i];
            b.setButtonText(labels[i]);
            b.setTooltip("Load the recipe and start with only its fundamental.");
            b.onClick = [this, i] { loadRecipe(static_cast<sum::Recipe>(i)); };
            addAndMakeVisible(b);
        }
        minus.onClick = [this] {
            const auto patch = processor.readPatch();
            int h = patch.through - 1;
            while (h > 1 && std::abs(patch.weights[static_cast<std::size_t>(h - 1)]) < 0.00005f) --h;
            changeThrough(h);
        };
        plus.onClick = [this] {
            const auto patch = processor.readPatch();
            const int h = next(patch, recipeFor(patch.weights));
            if (h <= patch.through) return;
            if (std::abs(patch.weights[static_cast<std::size_t>(h - 1)]) < 0.00005f)
                processor.change(harmonicIds()[static_cast<std::size_t>(h - 1)], 1.f / static_cast<float>(h));
            changeThrough(h);
        };
        all.onClick = [this] { changeThrough(last()); };
        for (auto* button : { &minus, &plus, &all }) addAndMakeVisible(button);
        minus.setTooltip("Take the highest included harmonic out of the sum.");
        plus.setTooltip("Add the next nonzero recipe harmonic. Empty custom stacks start the next harmonic at 1/n.");
        all.setTooltip("Include all the harmonics in this stack.");
        keyboard.setAvailableRange(48, 84);
        keyboard.setLowestVisibleKey(48);
        keyboard.setOctaveForMiddleC(4);
        keyboard.setScrollButtonsVisible(false);
        keyboard.setColour(MidiKeyboardComponent::keyDownOverlayColourId, mint.withAlpha(0.8f));
        keyboard.setColour(MidiKeyboardComponent::mouseOverKeyOverlayColourId, mint.withAlpha(0.42f));
        keyboard.setTitle("Play a note with the on-screen keyboard");
        addAndMakeVisible(keyboard);
        addAndMakeVisible(plots);
        for (std::size_t i = 0; i < bars.size(); ++i) {
            auto& bar = bars[i];
            bar.setSliderStyle(Slider::LinearVertical);
            bar.setTextBoxStyle(Slider::NoTextBox, false, 0, 0);
            bar.setDoubleClickReturnValue(true, 0.0);
            bar.setScrollWheelEnabled(false);
            bar.setTitle("Harmonic " + String(i + 1));
            bar.setTooltip("Harmonic " + String(i + 1) + ": drag to edit the signed level. Double-click for zero.");
            bar.setLookAndFeel(&barLook);
            bar.setWantsKeyboardFocus(true);
            bar.onDragStart = [this, i] {
                const int h = static_cast<int>(i + 1);
                if (processor.readPatch().through < h) changeThrough(h);
            };
            bindings[i] = std::make_unique<State::SliderAttachment>(p.state, harmonicIds()[i], bar);
            addAndMakeVisible(bar);
        }
        setResizable(true, true);
        setResizeLimits(900, 640, 1440, 1040);
        setSize(1040, 740);
        startTimerHz(24);
        timerCallback();
        p.viewing.store(true, std::memory_order_relaxed);
    }
    ~Editor() override {
        stopTimer();
        processor.viewing.store(false, std::memory_order_relaxed);
        for (auto& bar : bars) bar.setLookAndFeel(nullptr);
        setLookAndFeel(nullptr);
    }
    void resized() override {
        auto inner = getLocalBounds().reduced(23, 16);
        header = inner.removeFromTop(76);
        inner.removeFromTop(9);
        auto keys = inner.removeFromBottom(81);
        keyLabel = keys.removeFromTop(21);
        keyboard.setBounds(keys);
        keyboard.setKeyWidth(static_cast<float>(keys.getWidth()) / 22.0f);
        inner.removeFromBottom(11);
        stack = inner.removeFromTop(getHeight() < 700 ? 204 : 226);
        inner.removeFromTop(11);
        plots.setBounds(inner);
        auto panelBounds = stack.reduced(15, 10);
        auto toolbar = panelBounds.removeFromTop(31);
        title = toolbar.removeFromLeft(137);
        for (auto& recipe : recipes) {
            recipe.setBounds(toolbar.removeFromLeft(76).reduced(2, 1));
            toolbar.removeFromLeft(4);
        }
        plus.setBounds(toolbar.removeFromRight(94).reduced(2, 1));
        minus.setBounds(toolbar.removeFromRight(85).reduced(2, 1));
        all.setBounds(toolbar.removeFromRight(56).reduced(2, 1));
        panelBounds.removeFromTop(3);
        lesson = panelBounds.removeFromTop(23);
        inspector = panelBounds.removeFromBottom(20);
        panelBounds.removeFromTop(4);
        graph = panelBounds;
        graph.removeFromLeft(30);
        labelsBounds = graph.removeFromBottom(18);
        for (std::size_t i = 0; i < bars.size(); ++i) {
            const auto left = graph.getX() + graph.getWidth() * static_cast<int>(i) / sum::partials;
            const auto right = graph.getX() + graph.getWidth() * static_cast<int>(i + 1) / sum::partials;
            bars[i].setBounds(left, graph.getY(), right - left, graph.getHeight());
        }
    }
    void paint(Graphics& g) override {
        g.fillAll(surface);
        auto h = header;
        text(g, "FREQUENCY LAB  /  02", h.removeFromTop(16), 11.f, mint, true);
        auto row = h.removeFromTop(40);
        text(g, "sumsynth", row.removeFromLeft(250), 36.f, ink, true);
        text(g, "SINES  +  SINES  =  SOUND", row, 12.f, amber, true, Justification::centredRight);
        text(g, "Build a sound one harmonic at a time. Hear it and see what each addition changes.", h, 14.f, muted);
        card(g, stack);
        text(g, "Harmonic stack", title, 17.f, ink, true);
        text(g, lessonText(), lesson, 13.f, muted);
        const auto labelX = graph.getX() - 32;
        for (auto [value, y] : std::array<std::pair<const char*, int>, 3> {{ { "+1", graph.getY() + 5 },
                { "0", graph.getCentreY() }, { "-1", graph.getBottom() - 5 } }})
            text(g, value, { labelX, y - 8, 26, 16 }, 10.f, muted, false, Justification::centredRight);
        g.setColour(line);
        g.drawHorizontalLine(graph.getCentreY(), static_cast<float>(graph.getX()), static_cast<float>(graph.getRight()));
        const auto patch = processor.readPatch();
        const auto through = patch.through;
        auto count = 0;
        int selected = -1;
        for (std::size_t i = 0; i < bars.size(); ++i) {
            const bool included = static_cast<int>(i) < through;
            if (included && std::abs(patch.weights[i]) > 0.00005f) ++count;
            text(g, String(i + 1), bars[i].getBounds().withY(labelsBounds.getY()).withHeight(labelsBounds.getHeight()),
                10.f, included ? ink : muted, included, Justification::centred);
            if (bars[i].isMouseOverOrDragging() || bars[i].hasKeyboardFocus(false)) selected = static_cast<int>(i);
        }
        const auto referenceHz = sum::frequency(processor.reference.load(std::memory_order_relaxed));
        const auto rate = processor.plotRate.load(std::memory_order_relaxed);
        if (selected >= 0) {
            const auto hz = referenceHz * (selected + 1);
            const auto level = patch.weights[static_cast<std::size_t>(selected)];
            const String status = selected >= through ? " / not in stack yet"
                : sum::nyquistGain(hz, rate) < 1.f ? " / reduced or muted near sample-rate limit" : "";
            text(g, "H" + String(selected + 1) + " / " + String(hz, 1) + " Hz / level " + String(level, 3) + status,
                inspector, 11.f, amber, true);
        } else {
            const auto status = String(count) + (count == 1 ? " harmonic" : " harmonics") + " in the sum / drag a bar to edit";
            text(g, status, inspector, 11.f, amber, true);
        }
        text(g, "PLAY  /  Click the keys or use a MIDI controller", keyLabel, 11.f, muted, true);
    }
private:
    static int recipeFor(const sum::Weights& weights) {
        for (int i = 0; i < 4; ++i) {
            const auto model = sum::recipeWeights(static_cast<sum::Recipe>(i));
            if (std::equal(weights.begin(), weights.end(), model.begin(),
                [](float a, float b) { return std::abs(a - b) < 0.00008f; })) return i;
        }
        return -1;
    }
    static int next(const Patch& patch, int recipe) {
        if ((recipe == 1 || recipe == 3) && patch.through >= sum::partials - 1) return patch.through;
        return sum::nextHarmonic(patch.weights, patch.through);
    }
    int last() const {
        const auto patch = processor.readPatch();
        for (int i = sum::partials; i > patch.through; --i)
            if (std::abs(patch.weights[static_cast<std::size_t>(i - 1)]) > 0.00005f) return i;
        return patch.through;
    }
    void changeThrough(int h) { processor.change(throughId, static_cast<float>(jlimit(1, sum::partials, h))); }
    void loadRecipe(sum::Recipe recipe) {
        const auto bank = sum::recipeWeights(recipe);
        changeThrough(1);
        for (std::size_t i = 0; i < bank.size(); ++i) processor.change(harmonicIds()[i], bank[i]);
        timerCallback();
    }
    String lessonText() const {
        switch (selection) {
            case 0: return "One sine at the fundamental. Add a harmonic and compare the new shape.";
            case 1: return "Odd harmonics at 1/n. Add a few, then all: the edge ripple narrows, but the overshoot remains (Gibbs).";
            case 2: return "Every harmonic at 1/n. Add more to sharpen the falling ramp's reset.";
            case 3: return "Odd harmonics at 1/n squared, alternating sign. Negative bars flip a sine's phase by 180 deg.";
            default: return "Custom stack. Bar height is level; below zero flips phase. Faint bars are outside the current stack.";
        }
    }
    void timerCallback() override {
        const auto patch = processor.readPatch();
        selection = recipeFor(patch.weights);
        for (std::size_t i = 0; i < recipes.size(); ++i)
            recipes[i].setToggleState(selection == static_cast<int>(i), dontSendNotification);
        minus.setEnabled(patch.through > 1);
        plus.setEnabled(next(patch, selection) > patch.through);
        all.setEnabled(last() > patch.through);
        for (std::size_t i = 0; i < bars.size(); ++i) {
            const auto active = static_cast<int>(i) < patch.through;
            if (bars[i].getProperties().set("inStack", active)) bars[i].repaint();
        }
        repaint(stack);
    }
    Processor& processor;
    LookAndFeel_V4 look;
    HarmonicLook barLook;
    TooltipWindow tooltips { this, 550 };
    Plots plots;
    MidiKeyboardComponent keyboard;
    std::array<TextButton, 4> recipes;
    TextButton minus { "Remove" }, plus { "Add next" }, all { "All" };
    std::array<Slider, sum::partials> bars;
    std::array<std::unique_ptr<State::SliderAttachment>, sum::partials> bindings;
    int selection = -1;
    Rectangle<int> header, keyLabel, stack, title, lesson, inspector, graph, labelsBounds;
};

AudioProcessorEditor* Processor::createEditor() { return new Editor(*this); }
} // namespace

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
