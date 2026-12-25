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
    auto fill = selected_ ? theme::kHighlight : theme::kSurfaceRaised;
    if (highlighted || down) fill = fill.brighter(0.08f);
    paint::fill(g, bounds, 6.0f, fill);
    paint::border(g, bounds, 6.0f, selected_ ? theme::kMuted : theme::kBorder);
    paint::text(g, label_, getLocalBounds().reduced(8, 0), Fonts::sans(12, selected_),
                selected_ ? theme::kWhite : theme::kGray,
                juce::Justification::centred);
  }

private:
  juce::String label_;
  bool selected_ = false;
};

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
    auto fill = theme::kSurfaceRaised;
    if (highlighted || down) fill = fill.brighter(0.08f);
    paint::fill(g, bounds, 7.0f, fill);
    paint::border(g, bounds, 7.0f, theme::kBorder);

    auto labelArea = getLocalBounds().reduced(8, 5);
    labelArea.removeFromBottom(labelArea.getHeight() - 13);
    paint::text(g, label_, labelArea, Fonts::sans(10), theme::kGray);

    auto valueArea = getLocalBounds().reduced(8, 4);
    valueArea.removeFromTop(14);
    valueArea.removeFromRight(8);
    paint::text(g, value_, valueArea, Fonts::sans(13, true), theme::kWhite);

    juce::Path chevron;
    const float x = static_cast<float>(getWidth() - 12);
    const float y = static_cast<float>(getHeight() - 12);
    chevron.startNewSubPath(x - 3.0f, y - 1.0f);
    chevron.lineTo(x, y + 2.0f);
    chevron.lineTo(x + 3.0f, y - 1.0f);
    g.setColour(theme::kGray);
    g.strokePath(chevron, juce::PathStrokeType(1.2f));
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
    repaint();
  };
  back_.onClick = [this] { closeMenu(); };

  beatsButton_ = std::make_unique<SelectorButton>(
      "Beats", "Beats per bar", "Choose how many beats are in each bar.");
  beatsButton_->onClick = [this] { openMenu(Menu::beats); };
  beatUnitButton_ = std::make_unique<SelectorButton>(
      "Beat unit", "Beat note value", "Choose the note value represented by each beat.");
  beatUnitButton_->onClick = [this] { openMenu(Menu::beatUnit); };
  countInButton_ = std::make_unique<SelectorButton>(
      "Count-in", "Count-in bars", "Choose how many bars are counted before the metronome starts.");
  countInButton_->onClick = [this] { openMenu(Menu::countIn); };
  soundButton_ = std::make_unique<SelectorButton>(
      "Sound", "Metronome sound", "Choose the sound used for metronome clicks.");
  soundButton_->onClick = [this] { openMenu(Menu::sound); };

  for (int beats = 1; beats <= 16; ++beats) {
    auto choice = std::make_unique<ChoiceButton>(
        juce::String(beats), "Beats per bar: " + juce::String(beats),
        "Set the time-signature numerator to " + juce::String(beats) + ".");
    choice->onClick = [this, beats] {
      backend_.setMetronomeTimeSignature(
          beats, backend_.getMetronomeTimeSignatureDenominator());
      closeMenu();
    };
    addAndMakeVisible(*choice);
    choice->setVisible(false);
    beatChoices_.push_back(std::move(choice));
  }

  for (const int denominator : kBeatUnits) {
    auto choice = std::make_unique<ChoiceButton>(
        "1/" + juce::String(denominator),
        "Beat note value: 1/" + juce::String(denominator),
        "Set the time-signature denominator to " + juce::String(denominator) + ".");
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
    const auto label = bars == 0 ? juce::String("Off")
                                 : juce::String(bars) + (bars == 1 ? " bar" : " bars");
    auto choice = std::make_unique<ChoiceButton>(
        label, bars == 0 ? "Count-in off" : "Count-in: " + label,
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
  addAndMakeVisible(*beatsButton_);
  addAndMakeVisible(*beatUnitButton_);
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

  beatsButton_->setValue(juce::String(backend_.getMetronomeTimeSignatureNumerator()));
  beatUnitButton_->setValue("1/" + juce::String(backend_.getMetronomeTimeSignatureDenominator()));

  const int countIn = juce::jlimit(0, 4, backend_.getMetronomeCountInBars());
  countInButton_->setValue(countIn == 0 ? "Off" : juce::String(countIn) + " bar" + (countIn == 1 ? "" : "s"));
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
  startStop_.setTitle(running ? "Stop metronome" : "Start metronome");
  startStop_.setHelpText(running ? "Stop the metronome click." : "Start the metronome click.");
  if (onRunningChanged) onRunningChanged(running);
}

void MetronomePopover::setMainControlsVisible(bool visible) {
  tempo_.setVisible(visible);
  level_.setVisible(visible);
  startStop_.setVisible(visible);
  tap_.setVisible(visible);
  beatsButton_->setVisible(visible);
  beatUnitButton_->setVisible(visible);
  countInButton_->setVisible(visible);
  soundButton_->setVisible(visible);
}

void MetronomePopover::openMenu(Menu menu) {
  activeMenu_ = menu;
  setMainControlsVisible(false);
  back_.setVisible(true);

  for (auto& choice : beatChoices_) choice->setVisible(menu == Menu::beats);
  for (auto& choice : beatUnitChoices_) choice->setVisible(menu == Menu::beatUnit);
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
      case Menu::beats: heading = "Beats per bar"; break;
      case Menu::beatUnit: heading = "Beat note value"; break;
      case Menu::countIn: heading = "Count-in"; break;
      case Menu::sound: heading = "Metronome sound"; break;
      case Menu::none: break;
    }
    paint::text(g, heading, juce::Rectangle<int>(16, 10, 210, 26),
                Fonts::sans(15, true), theme::kWhite);
    return;
  }

  const auto tempoText = juce::String(juce::roundToInt(backend_.getMetronomeTempo()));
  paint::text(g, tempoText, juce::Rectangle<int>(94, 10, 164, 60),
              Fonts::sans(52, true), theme::kWhite, juce::Justification::centred);
  paint::text(g, "BPM", juce::Rectangle<int>(110, 67, 132, 16),
              Fonts::mono(10, true), theme::kGray, juce::Justification::centred);
}

void MetronomePopover::resized() {
  if (activeMenu_ != Menu::none) {
    back_.setBounds(kWidth - 78, 8, 62, 26);

    if (activeMenu_ == Menu::beats) {
      constexpr int columns = 2;
      constexpr int optionHeight = 20;
      constexpr int gapX = 8;
      constexpr int gapY = 3;
      const int innerWidth = kWidth - 24;
      const int optionWidth = (innerWidth - gapX) / columns;
      for (size_t i = 0; i < beatChoices_.size(); ++i) {
        const int row = static_cast<int>(i / columns);
        const int column = static_cast<int>(i % columns);
        beatChoices_[i]->setBounds(12 + column * (optionWidth + gapX),
                                   42 + row * (optionHeight + gapY),
                                   optionWidth, optionHeight);
      }
    } else {
      auto* choices = activeMenu_ == Menu::beatUnit ? &beatUnitChoices_
                    : activeMenu_ == Menu::countIn ? &countInChoices_
                                                    : &soundChoices_;
      constexpr int optionHeight = 28;
      constexpr int gapY = 4;
      const int optionWidth = kWidth - 24;
      for (size_t i = 0; i < choices->size(); ++i)
        (*choices)[i]->setBounds(12, 42 + static_cast<int>(i) * (optionHeight + gapY),
                                 optionWidth, optionHeight);
    }
    return;
  }

  tempo_.setBounds(12, 12, 76, Knob::heightFor(48));
  level_.setBounds(kWidth - 72, 18, 60, Knob::heightFor(36));
  startStop_.setBounds(104, 96, 72, 28);
  tap_.setBounds(184, 96, 72, 28);

  constexpr int selectorGap = 6;
  constexpr int selectorWidth = (kWidth - 24 - selectorGap * 3) / 4;
  const int selectorY = 158;
  beatsButton_->setBounds(12, selectorY, selectorWidth, 52);
  beatUnitButton_->setBounds(12 + selectorWidth + selectorGap, selectorY, selectorWidth, 52);
  countInButton_->setBounds(12 + 2 * (selectorWidth + selectorGap), selectorY, selectorWidth, 52);
  soundButton_->setBounds(12 + 3 * (selectorWidth + selectorGap), selectorY, selectorWidth, 52);
}

}  // namespace t3k::ui
