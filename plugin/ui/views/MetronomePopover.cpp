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
  options.steps = 271;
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

class MetronomePopover::ChoiceButton : public Clickable {
public:
  ChoiceButton(juce::String label, juce::String title, juce::String helpText)
      : Clickable(label), label_(std::move(label)) {
    setTitle(title);
    setHelpText(helpText);
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
  }

  void setSelected(bool selected) {
    if (selected_ != selected) {
      selected_ = selected;
      repaint();
    }
    setDescription(selected_ ? "Selected" : "Not selected");
  }

  void paintButton(juce::Graphics& g, bool highlighted, bool down) override {
    const auto bounds = getLocalBounds().toFloat();
    auto fill = selected_ ? theme::kHighlight : theme::kSurface;
    if (highlighted || down) fill = fill.brighter(0.08f);
    paint::fill(g, bounds, 5.0f, fill);
    paint::border(g, bounds, 5.0f, selected_ ? theme::kMuted : theme::kBorder);
    paint::text(g, label_, getLocalBounds(), Fonts::sans(12, selected_),
                selected_ ? theme::kWhite : theme::kGray,
                juce::Justification::centred);
  }

private:
  juce::String label_;
  bool selected_ = false;
};

MetronomePopover::MetronomePopover(Backend& backend)
    : backend_(backend), tempo_(tempoOptions()), level_(levelOptions()) {
  setTitle("Metronome controls");

  startStop_.setMetrics(kCompactPill);
  tap_.setMetrics(kCompactPill);
  startStop_.setTitle("Start metronome");
  startStop_.setHelpText("Start or stop the metronome click.");
  tap_.setTitle("Tap tempo");
  tap_.setHelpText("Tap repeatedly to set the metronome tempo.");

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

  for (int beats = 1; beats <= 16; ++beats) {
    auto choice = std::make_unique<ChoiceButton>(
        juce::String(beats), "Beats per bar: " + juce::String(beats),
        "Set the time-signature numerator to " + juce::String(beats) + ".");
    choice->onClick = [this, beats] {
      backend_.setMetronomeTimeSignature(
          beats, backend_.getMetronomeTimeSignatureDenominator());
      syncMeter();
    };
    addAndMakeVisible(*choice);
    beatChoices_.push_back(std::move(choice));
  }

  static constexpr std::array<int, 5> denominators{{1, 2, 4, 8, 16}};
  for (const int denominator : denominators) {
    auto choice = std::make_unique<ChoiceButton>(
        "1/" + juce::String(denominator),
        "Note value: 1/" + juce::String(denominator),
        "Set the time-signature denominator to " + juce::String(denominator) + ".");
    choice->onClick = [this, denominator] {
      backend_.setMetronomeTimeSignature(
          backend_.getMetronomeTimeSignatureNumerator(), denominator);
      syncMeter();
    };
    addAndMakeVisible(*choice);
    denominatorChoices_.push_back(std::move(choice));
  }

  for (int bars = 0; bars <= 4; ++bars) {
    const auto label = bars == 0 ? juce::String("OFF") : juce::String(bars) + " BAR";
    auto choice = std::make_unique<ChoiceButton>(
        label, bars == 0 ? "Count-in off" : "Count-in: " + juce::String(bars) + " bars",
        bars == 0 ? "Start the metronome without a count-in."
                  : "Play a " + juce::String(bars) + "-bar count-in before the main pattern.");
    choice->onClick = [this, bars] {
      backend_.setMetronomeCountInBars(bars);
      syncCountIn();
    };
    addAndMakeVisible(*choice);
    countInChoices_.push_back(std::move(choice));
  }

  addAndMakeVisible(tempo_);
  addAndMakeVisible(level_);
  addAndMakeVisible(startStop_);
  addAndMakeVisible(tap_);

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
  const int numerator = backend_.getMetronomeTimeSignatureNumerator();
  for (size_t i = 0; i < beatChoices_.size(); ++i)
    beatChoices_[i]->setSelected(static_cast<int>(i + 1) == numerator);

  const int denominator = backend_.getMetronomeTimeSignatureDenominator();
  static constexpr std::array<int, 5> denominators{{1, 2, 4, 8, 16}};
  for (size_t i = 0; i < denominatorChoices_.size(); ++i)
    denominatorChoices_[i]->setSelected(denominators[i] == denominator);
}

void MetronomePopover::syncCountIn() {
  const int bars = juce::jlimit(0, 4, backend_.getMetronomeCountInBars());
  for (size_t i = 0; i < countInChoices_.size(); ++i)
    countInChoices_[i]->setSelected(static_cast<int>(i) == bars);
}

void MetronomePopover::paint(juce::Graphics& g) {
  const auto bounds = getLocalBounds().toFloat();
  paint::fill(g, bounds, theme::kPanelCorner, theme::kPanelBg);
  paint::border(g, bounds, theme::kPanelCorner, theme::kBorder);

  const auto heading = juce::Rectangle<float>(16, 8, static_cast<float>(getWidth() - 32), 17);
  paint::capText(g, "METRONOME", heading, Fonts::mono(11, true), 11.0f, theme::kMuted);
  paint::hairlineH(g, 14.0f, static_cast<float>(getWidth() - 14), 115.0f, theme::kBorder);

  paint::capText(g, "BEATS PER BAR",
                 juce::Rectangle<float>(16, 120, static_cast<float>(getWidth() - 32), 14),
                 Fonts::mono(10, true), 10.0f, theme::kMuted);
  paint::capText(g, "NOTE VALUE",
                 juce::Rectangle<float>(16, 190, static_cast<float>(getWidth() - 32), 14),
                 Fonts::mono(10, true), 10.0f, theme::kMuted);
  paint::capText(g, "COUNT-IN",
                 juce::Rectangle<float>(16, 239, static_cast<float>(getWidth() - 32), 14),
                 Fonts::mono(10, true), 10.0f, theme::kMuted);
}

void MetronomePopover::resized() {
  tempo_.setBounds(14, 25, 72, Knob::heightFor(56));
  level_.setBounds(94, 40, 58, Knob::heightFor(40));
  startStop_.setBounds(182, 45, 82, 28);
  tap_.setBounds(276, 45, 100, 28);

  constexpr int beatWidth = 34;
  constexpr int beatHeight = 22;
  constexpr int beatGapX = 6;
  constexpr int beatGapY = 4;
  const int beatRowWidth = 8 * beatWidth + 7 * beatGapX;
  const int beatStartX = (kWidth - beatRowWidth) / 2;
  for (size_t i = 0; i < beatChoices_.size(); ++i) {
    const int row = static_cast<int>(i / 8);
    const int column = static_cast<int>(i % 8);
    beatChoices_[i]->setBounds(beatStartX + column * (beatWidth + beatGapX),
                              138 + row * (beatHeight + beatGapY),
                              beatWidth, beatHeight);
  }

  constexpr int choiceWidth = 54;
  constexpr int choiceHeight = 24;
  constexpr int choiceGap = 8;
  const int choiceRowWidth = 5 * choiceWidth + 4 * choiceGap;
  const int choiceStartX = (kWidth - choiceRowWidth) / 2;
  for (size_t i = 0; i < denominatorChoices_.size(); ++i)
    denominatorChoices_[i]->setBounds(
        choiceStartX + static_cast<int>(i) * (choiceWidth + choiceGap),
        207, choiceWidth, choiceHeight);

  for (size_t i = 0; i < countInChoices_.size(); ++i)
    countInChoices_[i]->setBounds(
        choiceStartX + static_cast<int>(i) * (choiceWidth + choiceGap),
        256, choiceWidth, choiceHeight);
}

}  // namespace t3k::ui
