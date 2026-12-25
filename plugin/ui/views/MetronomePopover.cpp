#include "MetronomePopover.h"

#include <algorithm>
#include <array>
#include <iterator>

#include "core/Fonts.h"
#include "core/KnobScale.h"
#include "core/Paint.h"
#include "core/Theme.h"

namespace t3k::ui {

namespace {

const KnobScale& tempoScale() {
  static const auto scale = scales::linear(30.0, 300.0, "BPM", 0);
  return scale;
}

Knob::Options tempoOptions() {
  Knob::Options options;
  options.label = "TEMPO";
  options.size = 56;
  options.min = 0.0f;
  options.max = 1.0f;
  options.scale = &tempoScale();
  options.defaultValue = static_cast<float>((120.0 - 30.0) / (300.0 - 30.0));
  options.steps = 271;  // one BPM per detent
  return options;
}

Knob::Options levelOptions() {
  Knob::Options options;
  options.label = "LEVEL";
  options.size = 40;
  options.min = 0.0f;
  options.max = 1.0f;
  options.scale = &scales::percent();
  options.defaultValue = 1.0f;
  return options;
}

float normalisedTempo(double bpm) {
  return static_cast<float>(juce::jlimit(0.0, 1.0, (bpm - 30.0) / 270.0));
}

constexpr PillButton::Metrics kCompactPill{8, 5, 11.0f, 6};

}  // namespace

MetronomePopover::MetronomePopover(Backend& backend)
    : backend_(backend), tempo_(tempoOptions()), level_(levelOptions()) {
  setTitle("Metronome controls");

  startStop_.setMetrics(kCompactPill);
  tap_.setMetrics(kCompactPill);
  numerator_.setMetrics(kCompactPill);
  denominator_.setMetrics(kCompactPill);
  countIn_.setMetrics(kCompactPill);

  startStop_.setTitle("Start metronome");
  startStop_.setHelpText("Start or stop the metronome click.");
  tap_.setTitle("Tap tempo");
  tap_.setHelpText("Tap repeatedly to set the metronome tempo.");
  numerator_.setTitle("Beats per bar");
  numerator_.setHelpText("Cycle through one to sixteen beats per bar.");
  denominator_.setTitle("Beat note value");
  denominator_.setHelpText("Cycle through whole, half, quarter, eighth and sixteenth notes.");
  countIn_.setTitle("Count-in");
  countIn_.setHelpText("Cycle through zero to four count-in bars.");

  tempo_.onChange = [this](float value) {
    backend_.setMetronomeTempo(tempoScale().toDisplay(value));
  };
  level_.onChange = [this](float value) { backend_.setMetronomeLevel(value); };

  startStop_.onClick = [this] {
    if (backend_.isMetronomeRunning())
      backend_.stopMetronome();
    else
      backend_.startMetronome();
    syncRunning();
  };
  tap_.onClick = [this] {
    backend_.tapMetronomeTempo();
    tempo_.setValue(normalisedTempo(backend_.getMetronomeTempo()));
  };
  numerator_.onClick = [this] { cycleNumerator(); };
  denominator_.onClick = [this] { cycleDenominator(); };
  countIn_.onClick = [this] {
    backend_.setMetronomeCountInBars((backend_.getMetronomeCountInBars() + 1) % 5);
    syncCountIn();
  };

  addAndMakeVisible(tempo_);
  addAndMakeVisible(level_);
  addAndMakeVisible(startStop_);
  addAndMakeVisible(tap_);
  addAndMakeVisible(numerator_);
  addAndMakeVisible(denominator_);
  addAndMakeVisible(countIn_);

  setSize(kWidth, kHeight);
  refresh();
}

MetronomePopover::~MetronomePopover() { close(); }

void MetronomePopover::refresh() {
  tempo_.setValue(normalisedTempo(backend_.getMetronomeTempo()));
  level_.setValue(juce::jlimit(0.0f, 1.0f, backend_.getMetronomeLevel()));
  syncMeter();
  syncCountIn();
  syncRunning();
}

void MetronomePopover::syncRunning() {
  const bool running = backend_.isMetronomeRunning();
  startStop_.setLabel(running ? "STOP" : "START");
  startStop_.setTitle(running ? "Stop metronome" : "Start metronome");
  startStop_.setHelpText(running ? "Stop the metronome click." : "Start the metronome click.");
  resized();
  if (onRunningChanged) onRunningChanged(running);
}

void MetronomePopover::syncMeter() {
  numerator_.setLabel("BEATS " + juce::String(backend_.getMetronomeTimeSignatureNumerator()));
  denominator_.setLabel("NOTE 1/" + juce::String(backend_.getMetronomeTimeSignatureDenominator()));
  resized();
}

void MetronomePopover::syncCountIn() {
  const int bars = juce::jlimit(0, 4, backend_.getMetronomeCountInBars());
  const auto label = bars == 0 ? juce::String("COUNT OFF")
                               : "COUNT " + juce::String(bars) + (bars == 1 ? " BAR" : " BARS");
  countIn_.setLabel(label);
  resized();
}

void MetronomePopover::cycleNumerator() {
  const int nextNumerator = backend_.getMetronomeTimeSignatureNumerator() % 16 + 1;
  backend_.setMetronomeTimeSignature(nextNumerator, backend_.getMetronomeTimeSignatureDenominator());
  syncMeter();
}

void MetronomePopover::cycleDenominator() {
  static constexpr std::array<int, 5> denominators{{1, 2, 4, 8, 16}};
  const int current = backend_.getMetronomeTimeSignatureDenominator();
  const auto at = std::find(denominators.begin(), denominators.end(), current);
  const auto next = at == denominators.end() || std::next(at) == denominators.end()
                        ? denominators.begin()
                        : std::next(at);
  backend_.setMetronomeTimeSignature(backend_.getMetronomeTimeSignatureNumerator(), *next);
  syncMeter();
}

void MetronomePopover::paint(juce::Graphics& g) {
  const auto bounds = getLocalBounds().toFloat();
  paint::fill(g, bounds, theme::kPanelCorner, theme::kPanelBg);
  paint::border(g, bounds, theme::kPanelCorner, theme::kBorder);
  auto heading = getLocalBounds().reduced(16, 8).removeFromTop(17).toFloat();
  paint::capText(g, "METRONOME", heading, Fonts::mono(11, true), 11.0f, theme::kMuted);
}

void MetronomePopover::resized() {
  tempo_.setBounds(14, 33, 72, Knob::heightFor(56));
  level_.setBounds(96, 42, 56, Knob::heightFor(40));

  startStop_.setBounds(168, 38, 78, 28);
  tap_.setBounds(254, 38, 88, 28);
  numerator_.setBounds(168, 76, 78, 28);
  denominator_.setBounds(254, 76, 88, 28);
  countIn_.setBounds(168, 114, 174, 28);
}

}  // namespace t3k::ui
