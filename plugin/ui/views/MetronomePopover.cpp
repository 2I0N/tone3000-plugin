#include "MetronomePopover.h"

#include <array>
#include <utility>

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
  options.size = 48;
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
  options.size = 36;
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
constexpr std::array<int, 5> kBeatUnits{{1, 2, 4, 8, 16}};
constexpr std::array<const char*, 4> kSoundNames{{"Classic", "Woodblock", "Digital", "Soft"}};

juce::String soundName(int sound) {
  return kSoundNames[static_cast<size_t>(juce::jlimit(0, 3, sound))];
}

juce::String countInName(int bars) {
  const int value = juce::jlimit(0, 4, bars);
  if (value == 0) return "Off";
  return juce::String(value) + (value == 1 ? " bar" : " bars");
}

}  // namespace

// An option is deliberately a quiet text row, not another outlined card.
// The current value gets a restrained fill; hover alone gets a lighter wash.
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
    if (selected_)
      paint::fill(g, bounds, 5.0f, theme::kHighlight);
    else if (highlighted || down)
      paint::fill(g, bounds, 5.0f, theme::kSurfaceRaised);

    if (selected_) {
      paint::fill(g, {bounds.getX() + 5.0f, bounds.getY() + 6.0f, 2.0f,
                      juce::jmax(0.0f, bounds.getHeight() - 12.0f)},
                  1.0f, theme::kWhite.withAlpha(0.75f));
    }

    paint::text(g, label_, getLocalBounds().reduced(8, 0),
                Fonts::sans(13, selected_),
                selected_ ? theme::kWhite : theme::kMuted,
                juce::Justification::centred);
  }

private:
  juce::String label_;
  bool selected_ = false;
};

// One understated selector shows its name and current value. It only gains a
// surface on hover, so the main view reads as one instrument rather than a
// row of four boxed settings.
class MetronomePopover::SelectorButton : public Clickable {
public:
  SelectorButton(juce::String label, juce::String title, juce::String helpText)
      : Clickable(label), label_(std::move(label)) {
    setTitle(title);
    setHelpText(helpText);
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
  }

  void setValue(juce::String value) {
    if (value_ == value) return;
    value_ = std::move(value);
    repaint();
    setDescription(label_ + ": " + value_);
  }

  void paintButton(juce::Graphics& g, bool highlighted, bool down) override {
    const auto bounds = getLocalBounds().toFloat();
    if (highlighted || down)
      paint::fill(g, bounds, 6.0f, theme::kSurfaceRaised);

    const auto area = getLocalBounds().reduced(8, 3);
    paint::text(g, label_, area.withHeight(14), Fonts::sans(10), theme::kGray);
    paint::text(g, value_, area.withY(area.getY() + 16).withHeight(22),
                Fonts::sans(14, true), theme::kWhite);

    juce::Path chevron;
    const float x = bounds.getRight() - 10.0f;
    const float y = bounds.getCentreY() + 1.0f;
    chevron.startNewSubPath(x - 2.5f, y - 1.5f);
    chevron.lineTo(x, y + 1.0f);
    chevron.lineTo(x + 2.5f, y - 1.5f);
    g.setColour(theme::kGray);
    g.strokePath(chevron, juce::PathStrokeType(1.0f));
  }

private:
  juce::String label_;
  juce::String value_;
};

MetronomePopover::MetronomePopover(Backend& backend)
    : backend_(backend), tempo_(tempoOptions()), level_(levelOptions()) {
  setTitle("Metronome controls");

  startStop_.setMetrics(kCompactPill);
  tap_.setMetrics(kCompactPill);
  back_.setMetrics(kCompactPill);
  startStop_.setTitle("Start metronome");
  startStop_.setHelpText("Start or stop the metronome click.");
  tap_.setTitle("Tap tempo");
  tap_.setHelpText("Tap repeatedly to set the metronome tempo.");
  back_.setTitle("Back to metronome controls");
  back_.setHelpText("Return to the main metronome controls.");

  tempo_.onChange = [this](float value) {
    backend_.setMetronomeTempo(tempoScale().toDisplay(value));
    // The large BPM readout is painted by this parent, not by the knob.
    // Child repainting does not invalidate the parent's separate readout.
    repaint({88, 8, 180, 78});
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
    repaint({88, 8, 180, 78});
  };
  back_.onClick = [this] { closeMenu(); };

  meterButton_ = std::make_unique<SelectorButton>(
      "TIME SIGNATURE", "Time signature", "Choose the time-signature numerator and denominator.");
  meterButton_->onClick = [this] { openMenu(Menu::meter); };
  countInButton_ = std::make_unique<SelectorButton>(
      "COUNT-IN", "Count-in", "Choose how many bars are counted before the metronome starts.");
  countInButton_->onClick = [this] { openMenu(Menu::countIn); };
  soundButton_ = std::make_unique<SelectorButton>(
      "SOUND", "Metronome sound", "Choose the sound used for metronome clicks.");
  soundButton_->onClick = [this] { openMenu(Menu::sound); };

  for (int numerator = 1; numerator <= 16; ++numerator) {
    auto choice = std::make_unique<ChoiceButton>(
        juce::String(numerator), "Numerator: " + juce::String(numerator),
        "Set the time-signature numerator to " + juce::String(numerator) + ".");
    choice->onClick = [this, numerator] {
      backend_.setMetronomeTimeSignature(
          numerator, backend_.getMetronomeTimeSignatureDenominator());
      closeMenu();
    };
    addAndMakeVisible(*choice);
    choice->setVisible(false);
    beatChoices_.push_back(std::move(choice));
  }

  for (const int denominator : kBeatUnits) {
    const auto label = juce::String(denominator);
    auto choice = std::make_unique<ChoiceButton>(
        label, "Denominator: " + label,
        "Set the time-signature denominator to " + label + ".");
    choice->onClick = [this, denominator] {
      backend_.setMetronomeTimeSignature(
          backend_.getMetronomeTimeSignatureNumerator(), denominator);
      closeMenu();
    };
    addAndMakeVisible(*choice);
    choice->setVisible(false);
    beatUnitChoices_.push_back(std::move(choice));
  }

  for (int bars = 0; bars <= 4; ++bars) {
    const auto label = countInName(bars);
    auto choice = std::make_unique<ChoiceButton>(
        label, "Count-in: " + label,
        bars == 0 ? "Start immediately without a count-in."
                  : "Play " + label + " before the main pattern.");
    choice->onClick = [this, bars] {
      backend_.setMetronomeCountInBars(bars);
      closeMenu();
    };
    addAndMakeVisible(*choice);
    choice->setVisible(false);
    countInChoices_.push_back(std::move(choice));
  }

  for (int sound = 0; sound < static_cast<int>(kSoundNames.size()); ++sound) {
    const auto label = soundName(sound);
    auto choice = std::make_unique<ChoiceButton>(
        label, "Metronome sound: " + label,
        "Use the " + label.toLowerCase() + " metronome sound.");
    choice->onClick = [this, sound] {
      backend_.setMetronomeSound(sound);
      closeMenu();
    };
    addAndMakeVisible(*choice);
    choice->setVisible(false);
    soundChoices_.push_back(std::move(choice));
  }

  addAndMakeVisible(tempo_);
  addAndMakeVisible(level_);
  addAndMakeVisible(startStop_);
  addAndMakeVisible(tap_);
  addAndMakeVisible(back_);
  addAndMakeVisible(*meterButton_);
  addAndMakeVisible(*countInButton_);
  addAndMakeVisible(*soundButton_);
  back_.setVisible(false);

  setSize(kWidth, kHeight);
  syncMain();
  syncRunning();
}

MetronomePopover::~MetronomePopover() { close(); }

void MetronomePopover::refresh() {
  closeMenu();
  syncMain();
  syncRunning();
}

void MetronomePopover::syncMain() {
  tempo_.setValue(normalisedTempo(backend_.getMetronomeTempo()));
  level_.setValue(juce::jlimit(0.0f, 1.0f, backend_.getMetronomeLevel()));

  const int numerator = backend_.getMetronomeTimeSignatureNumerator();
  const int denominator = backend_.getMetronomeTimeSignatureDenominator();
  meterButton_->setValue(juce::String(numerator) + "/" + juce::String(denominator));
  countInButton_->setValue(countInName(backend_.getMetronomeCountInBars()));
  soundButton_->setValue(soundName(backend_.getMetronomeSound()));
  syncChoices();
}

void MetronomePopover::syncChoices() {
  const int numerator = backend_.getMetronomeTimeSignatureNumerator();
  for (size_t i = 0; i < beatChoices_.size(); ++i)
    beatChoices_[i]->setSelected(static_cast<int>(i + 1) == numerator);

  const int denominator = backend_.getMetronomeTimeSignatureDenominator();
  for (size_t i = 0; i < beatUnitChoices_.size(); ++i)
    beatUnitChoices_[i]->setSelected(kBeatUnits[i] == denominator);

  const int countIn = juce::jlimit(0, 4, backend_.getMetronomeCountInBars());
  for (size_t i = 0; i < countInChoices_.size(); ++i)
    countInChoices_[i]->setSelected(static_cast<int>(i) == countIn);

  const int sound = juce::jlimit(0, static_cast<int>(soundChoices_.size()) - 1,
                                 backend_.getMetronomeSound());
  for (size_t i = 0; i < soundChoices_.size(); ++i)
    soundChoices_[i]->setSelected(static_cast<int>(i) == sound);
}

void MetronomePopover::syncRunning() {
  const bool running = backend_.isMetronomeRunning();
  startStop_.setLabel(running ? "STOP" : "START");

  // PillButton::setLabel() refits to its text. Reapply the shared transport
  // geometry after changing START ↔ STOP so it never jumps in width/height.
  resized();

  startStop_.setTitle(running ? "Stop metronome" : "Start metronome");
  startStop_.setHelpText(running ? "Stop the metronome click." : "Start the metronome click.");
  if (onRunningChanged) onRunningChanged(running);
}

void MetronomePopover::setMainControlsVisible(bool visible) {
  tempo_.setVisible(visible);
  level_.setVisible(visible);
  startStop_.setVisible(visible);
  tap_.setVisible(visible);
  meterButton_->setVisible(visible);
  countInButton_->setVisible(visible);
  soundButton_->setVisible(visible);
}

void MetronomePopover::openMenu(Menu menu) {
  activeMenu_ = menu;
  setMainControlsVisible(false);
  back_.setVisible(true);

  for (auto& choice : beatChoices_) choice->setVisible(menu == Menu::meter);
  for (auto& choice : beatUnitChoices_) choice->setVisible(menu == Menu::meter);
  for (auto& choice : countInChoices_) choice->setVisible(menu == Menu::countIn);
  for (auto& choice : soundChoices_) choice->setVisible(menu == Menu::sound);

  syncChoices();
  resized();
  repaint();
}

void MetronomePopover::closeMenu() {
  activeMenu_ = Menu::none;
  for (auto& choice : beatChoices_) choice->setVisible(false);
  for (auto& choice : beatUnitChoices_) choice->setVisible(false);
  for (auto& choice : countInChoices_) choice->setVisible(false);
  for (auto& choice : soundChoices_) choice->setVisible(false);
  back_.setVisible(false);
  setMainControlsVisible(true);
  syncMain();
  resized();
  repaint();
}

void MetronomePopover::paint(juce::Graphics& g) {
  const auto bounds = getLocalBounds().toFloat();
  paint::fill(g, bounds, theme::kPanelCorner, theme::kBlack);
  paint::border(g, bounds, theme::kPanelCorner, theme::kBorder);

  if (activeMenu_ != Menu::none) {
    juce::String heading;
    switch (activeMenu_) {
      case Menu::meter: heading = "Time signature"; break;
      case Menu::countIn: heading = "Count-in"; break;
      case Menu::sound: heading = "Click sound"; break;
      case Menu::none: break;
    }
    paint::text(g, heading, juce::Rectangle<int>(16, 8, 220, 26),
                Fonts::sans(15, true), theme::kWhite);
    paint::hairlineH(g, 14.0f, static_cast<float>(getWidth() - 14), 40.0f,
                     theme::kBorder);

    if (activeMenu_ == Menu::meter) {
      paint::text(g, "NUMERATOR", juce::Rectangle<int>(16, 48, 180, 16),
                  Fonts::sans(10, true), theme::kGray);
      paint::text(g, "DENOMINATOR", juce::Rectangle<int>(220, 48, 120, 16),
                  Fonts::sans(10, true), theme::kGray);
      g.setColour(theme::kBorder);
      g.fillRect(207.0f, 48.0f, 1.0f, 158.0f);
    }
    return;
  }

  const auto tempoText = juce::String(juce::roundToInt(backend_.getMetronomeTempo()));
  paint::text(g, tempoText, juce::Rectangle<int>(92, 10, 168, 60),
              Fonts::sans(52, true), theme::kWhite, juce::Justification::centred);
  paint::text(g, "BPM", juce::Rectangle<int>(110, 67, 132, 16),
              Fonts::sans(10, true), theme::kGray, juce::Justification::centred);
}

void MetronomePopover::resized() {
  if (activeMenu_ != Menu::none) {
    back_.setBounds(kWidth - 76, 8, 60, 26);

    if (activeMenu_ == Menu::meter) {
      // Four columns keep all 16 numerator values visible without the old
      // tall, heavy two-column list. Denominators remain a simple short list.
      constexpr int columns = 4;
      constexpr int optionWidth = 40;
      constexpr int optionHeight = 30;
      constexpr int gapX = 4;
      constexpr int gapY = 5;
      for (size_t i = 0; i < beatChoices_.size(); ++i) {
        const int row = static_cast<int>(i / columns);
        const int column = static_cast<int>(i % columns);
        beatChoices_[i]->setBounds(14 + column * (optionWidth + gapX),
                                   68 + row * (optionHeight + gapY),
                                   optionWidth, optionHeight);
      }

      constexpr int denominatorWidth = 112;
      constexpr int denominatorHeight = 25;
      constexpr int denominatorGap = 5;
      for (size_t i = 0; i < beatUnitChoices_.size(); ++i)
        beatUnitChoices_[i]->setBounds(
            220, 68 + static_cast<int>(i) * (denominatorHeight + denominatorGap),
            denominatorWidth, denominatorHeight);
    } else {
      auto* choices = activeMenu_ == Menu::countIn ? &countInChoices_ : &soundChoices_;
      constexpr int optionHeight = 30;
      constexpr int gapY = 5;
      const int optionWidth = kWidth - 32;
      for (size_t i = 0; i < choices->size(); ++i)
        (*choices)[i]->setBounds(16, 52 + static_cast<int>(i) * (optionHeight + gapY),
                                 optionWidth, optionHeight);
    }
    return;
  }

  tempo_.setBounds(12, 12, 76, Knob::heightFor(48));
  level_.setBounds(kWidth - 72, 16, 60, Knob::heightFor(36));

  // Equal fixed-size transport controls. START/STOP and TAP share geometry.
  startStop_.setBounds(104, 96, 72, 28);
  tap_.setBounds(184, 96, 72, 28);

  constexpr int selectorGap = 8;
  constexpr int selectorWidth = (kWidth - 24 - selectorGap * 2) / 3;
  const int selectorY = 158;
  meterButton_->setBounds(12, selectorY, selectorWidth, 52);
  countInButton_->setBounds(12 + selectorWidth + selectorGap,
                            selectorY, selectorWidth, 52);
  soundButton_->setBounds(12 + 2 * (selectorWidth + selectorGap),
                          selectorY, selectorWidth, 52);
}

}  // namespace t3k::ui
