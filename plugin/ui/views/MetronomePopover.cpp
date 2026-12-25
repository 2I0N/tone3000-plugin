#include "MetronomePopover.h"

#include <algorithm>
#include <array>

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
  meter_.setMetrics(kCompactPill);
  countIn_.setMetrics(kCompactPill);

  startStop_.setTitle("Start metronome");
  startStop_.setHelpText("Start or stop the metronome click.");
  tap_.setTitle("Tap tempo");
  tap_.setHelpText("Tap repeatedly to set the metronome tempo.");
  meter_.setTitle("Time signature");
  meter_.setHelpText("Cycle through common time signatures.");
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
  meter_.onClick = [this] { cycleMeter(); };
  countIn_.onClick = [this] {
    backend_.setMetronomeCountInBars((backend_.getMetronomeCountInBars() + 1) % 5);
    syncCountIn();
  };

  addAndMakeVisible(tempo_);
  addAndMakeVisible(level_);
  addAndMakeVisible(startStop_);
  addAndMakeVisible(tap_);
  addAndMakeVisible(meter_);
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
  resized();
  if (onRunningChanged) onRunningChanged(running);
}

void MetronomePopover::syncMeter() {
  meter_.setLabel(juce::String(backend_.getMetronomeTimeSignatureNumerator()) + "/" +
                  juce::String(backend_.getMetronomeTimeSignatureDenominator()));
  resized();
}

void MetronomePopover::syncCountIn() {
  const int bars = juce::jlimit(0, 4, backend_.getMetronomeCountInBars());
  const auto label = bars == 0 ? juce::String("COUNT OFF")
                               : "COUNT " + juce::String(bars) + (bars == 1 ? " BAR" : " BARS");
  countIn_.setLabel(label);
  resized();
}

void MetronomePopover::cycleMeter() {
  struct Meter {
    int numerator;
    int denominator;
  };
  static constexpr std::array<Meter, 8> commonMeters{{
      {2, 4}, {3, 4}, {4, 4}, {5, 4}, {6, 8}, {7, 8}, {9, 8}, {12, 8},
  }};

  const int currentNumerator = backend_.getMetronomeTimeSignatureNumerator();
  const int currentDenominator = backend_.getMetronomeTimeSignatureDenominator();
  const auto current = std::find_if(commonMeters.begin(), commonMeters.end(), [&](const Meter& meter) {
    return meter.numerator == currentNumerator && meter.denominator == currentDenominator;
  });
  const auto next = current == commonMeters.end()
                        ? commonMeters.begin()
                        : std::next(current) == commonMeters.end() ? commonMeters.begin()
                                                                    : std::next(current);
  backend_.setMetronomeTimeSignature(next->numerator, next->denominator);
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
  meter_.setBounds(168, 76, 78, 28);
  countIn_.setBounds(254, 76, 88, 28);
}

}  // namespace t3k::ui
