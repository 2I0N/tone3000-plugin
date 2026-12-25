#include "MetronomePopover.h"

#include <array>
#include <cmath>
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
// row of boxed settings.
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
    // Repaint the pendulum and its base-mounted BPM display while dragging.
    repaint({120, 4, 116, 92});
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
    repaint({120, 4, 116, 92});
  };
  back_.onClick = [this] { closeMenu(); };

  meterButton_ = std::make_unique<SelectorButton>(
      "TIME SIGNATURE", "Time signature", "Choose the time-signature numerator and denominator.");
  meterButton_->onClick = [this] { openMenu(Menu::meter); };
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
  addAndMakeVisible(*soundButton_);
  back_.setVisible(false);

  setSize(kWidth, kHeight);
  syncMain();
  syncRunning();
}

MetronomePopover::~MetronomePopover() {
  stopTimer();
  close();
}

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
  updateAnimationTimer();
  if (onRunningChanged) onRunningChanged(running);
}

void MetronomePopover::updateAnimationTimer() {
  // Animate only while this popup is attached to the overlay and the clock is
  // running. The timer belongs to the message thread; it never drives audio.
  const bool shouldAnimate = isOpen() && backend_.isMetronomeRunning();
  if (shouldAnimate) {
    if (!isTimerRunning()) {
      pendulumPhase_ = 0.0;
      pendulumAngle_ = 0.43;
      lastAnimationTimeMs_ = juce::Time::getMillisecondCounterHiRes();
      startTimerHz(60);
    }
    return;
  }

  if (isTimerRunning())
    stopTimer();

  if (pendulumAngle_ != 0.0) {
    pendulumPhase_ = 0.0;
    pendulumAngle_ = 0.0;
    repaint({120, 4, 116, 92});
  }
}

void MetronomePopover::parentHierarchyChanged() {
  updateAnimationTimer();
}

void MetronomePopover::timerCallback() {
  if (!isOpen() || !backend_.isMetronomeRunning()) {
    updateAnimationTimer();
    return;
  }

  const double nowMs = juce::Time::getMillisecondCounterHiRes();
  // Cap a delayed UI frame so returning from a drag or window stall doesn't
  // make the pendulum jump across several swings in one repaint.
  const double elapsedMs = juce::jlimit(0.0, 50.0, nowMs - lastAnimationTimeMs_);
  lastAnimationTimeMs_ = nowMs;

  // BPM is quarter-note BPM. A denominator of 8/16 makes the click faster,
  // so the pendulum follows the actual metronome beat rate, not just the dial.
  const double bpm = backend_.getMetronomeTempo();
  const int denominator = backend_.getMetronomeTimeSignatureDenominator();
  const double clickRateBpm = juce::jlimit(30.0, 1200.0, bpm * denominator / 4.0);
  pendulumPhase_ += juce::MathConstants<double>::pi * clickRateBpm * elapsedMs / 60000.0;
  pendulumPhase_ = std::fmod(pendulumPhase_, juce::MathConstants<double>::twoPi);
  pendulumAngle_ = std::cos(pendulumPhase_) * 0.43;
  repaint({120, 4, 116, 92});
}

void MetronomePopover::setMainControlsVisible(bool visible) {
  tempo_.setVisible(visible);
  level_.setVisible(visible);
  startStop_.setVisible(visible);
  tap_.setVisible(visible);
  meterButton_->setVisible(visible);
  soundButton_->setVisible(visible);
}

void MetronomePopover::openMenu(Menu menu) {
  activeMenu_ = menu;
  setMainControlsVisible(false);
  back_.setVisible(true);

  for (auto& choice : beatChoices_) choice->setVisible(menu == Menu::meter);
  for (auto& choice : beatUnitChoices_) choice->setVisible(menu == Menu::meter);
  for (auto& choice : soundChoices_) choice->setVisible(menu == Menu::sound);

  syncChoices();
  resized();
  repaint();
}

void MetronomePopover::closeMenu() {
  activeMenu_ = Menu::none;
  for (auto& choice : beatChoices_) choice->setVisible(false);
  for (auto& choice : beatUnitChoices_) choice->setVisible(false);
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

  // Draw a compact, stylised wooden metronome. Its pendulum is animated by a
  // message-thread timer, while the actual click remains sample-clock driven.
  constexpr float centreX = kWidth * 0.5f;
  constexpr float pivotY = 16.0f;
  const auto woodDark = juce::Colour(0xff211710);
  const auto woodLight = juce::Colour(0xff493123);
  const auto brass = juce::Colour(0xffb18a5d);

  juce::Path casing;
  casing.startNewSubPath(centreX - 18.0f, 8.0f);
  casing.lineTo(centreX + 18.0f, 8.0f);
  casing.lineTo(centreX + 45.0f, 78.0f);
  casing.lineTo(centreX - 45.0f, 78.0f);
  casing.closeSubPath();

  g.setGradientFill(juce::ColourGradient(woodLight, centreX, 8.0f,
                                         woodDark, centreX, 78.0f, false));
  g.fillPath(casing);
  g.setColour(brass.withAlpha(0.82f));
  g.strokePath(casing, juce::PathStrokeType(1.0f));

  // Subtle inner rails and grain keep the silhouette recognisably wooden
  // without turning it into a photographic texture inside the dark UI.
  juce::Path innerRail;
  innerRail.startNewSubPath(centreX - 13.0f, 13.0f);
  innerRail.lineTo(centreX - 39.0f, 73.0f);
  innerRail.startNewSubPath(centreX + 13.0f, 13.0f);
  innerRail.lineTo(centreX + 39.0f, 73.0f);
  g.setColour(juce::Colour(0xffd2a477).withAlpha(0.20f));
  g.strokePath(innerRail, juce::PathStrokeType(1.0f));

  g.setColour(juce::Colour(0xff0d0907).withAlpha(0.34f));
  g.fillRoundedRectangle(centreX - 12.0f, 17.0f, 24.0f, 57.0f, 5.0f);

  for (int tick = 0; tick < 6; ++tick) {
    const float y = 27.0f + static_cast<float>(tick) * 7.0f;
    const float inset = 15.0f + static_cast<float>(tick) * 2.4f;
    g.setColour(brass.withAlpha(0.42f));
    g.drawLine(centreX - inset, y, centreX - inset + 3.0f, y, 0.8f);
    g.drawLine(centreX + inset - 3.0f, y, centreX + inset, y, 0.8f);
  }

  const double bpm = backend_.getMetronomeTempo();
  const int denominator = backend_.getMetronomeTimeSignatureDenominator();
  const double clickRateBpm = juce::jlimit(30.0, 1200.0, bpm * denominator / 4.0);
  const float sliderTempo = juce::jlimit(30.0f, 300.0f,
                                         static_cast<float>(clickRateBpm));
  const float weightDistance = juce::jmap(sliderTempo, 30.0f, 300.0f,
                                          43.0f, 23.0f);
  const float armLength = 56.0f;
  const float angle = static_cast<float>(pendulumAngle_);
  const juce::Point<float> pivot{centreX, pivotY};
  const juce::Point<float> tip{pivot.x + std::sin(angle) * armLength,
                               pivot.y + std::cos(angle) * armLength};
  const juce::Point<float> weight{pivot.x + std::sin(angle) * weightDistance,
                                  pivot.y + std::cos(angle) * weightDistance};

  // Dark edge under a narrow brass shaft gives it enough contrast against
  // the case at every point in the swing.
  g.setColour(juce::Colour(0xff100b08));
  g.drawLine(pivot.x, pivot.y, tip.x, tip.y, 4.0f);
  g.setColour(juce::Colour(0xffd5b17c));
  g.drawLine(pivot.x, pivot.y, tip.x, tip.y, 1.6f);

  g.saveState();
  g.addTransform(juce::AffineTransform::rotation(angle, weight.x, weight.y));
  g.setColour(juce::Colour(0xff120d09).withAlpha(0.85f));
  g.fillRoundedRectangle(weight.x - 10.0f, weight.y - 4.5f, 20.0f, 9.0f, 3.0f);
  g.setGradientFill(juce::ColourGradient(juce::Colour(0xffd1ad78),
                                         weight.x, weight.y - 4.0f,
                                         juce::Colour(0xff80603d),
                                         weight.x, weight.y + 4.0f, false));
  g.fillRoundedRectangle(weight.x - 9.0f, weight.y - 4.0f, 18.0f, 8.0f, 2.5f);
  g.setColour(juce::Colour(0xffffe0a7).withAlpha(0.58f));
  g.drawLine(weight.x - 5.5f, weight.y - 2.4f,
             weight.x + 5.5f, weight.y - 2.4f, 0.8f);
  g.restoreState();

  g.setColour(juce::Colour(0xff120d09));
  g.fillEllipse(pivot.x - 4.0f, pivot.y - 4.0f, 8.0f, 8.0f);
  g.setColour(brass);
  g.fillEllipse(pivot.x - 2.2f, pivot.y - 2.2f, 4.4f, 4.4f);

  // The foot carries the tempo instead of leaving a large numeric readout
  // floating above the rest of the controls.
  const juce::Rectangle<float> foot{centreX - 53.0f, 76.0f, 106.0f, 17.0f};
  g.setGradientFill(juce::ColourGradient(juce::Colour(0xff513626),
                                         foot.getX(), foot.getY(),
                                         juce::Colour(0xff241811),
                                         foot.getX(), foot.getBottom(), false));
  g.fillRoundedRectangle(foot, 3.0f);
  g.setColour(brass.withAlpha(0.88f));
  g.drawRoundedRectangle(foot.reduced(0.5f), 3.0f, 1.0f);

  const juce::Rectangle<float> display{centreX - 25.0f, 79.0f, 50.0f, 11.0f};
  paint::fill(g, display, 2.0f, juce::Colour(0xff100d0b));
  paint::border(g, display, 2.0f, brass.withAlpha(0.55f));
  const auto tempoText = juce::String(juce::roundToInt(bpm));
  paint::text(g, tempoText, juce::Rectangle<int>(centreX - 22, 79, 28, 11),
              Fonts::mono(9, true), theme::kWhite, juce::Justification::centred);
  paint::text(g, "BPM", juce::Rectangle<int>(centreX + 5, 79, 17, 11),
              Fonts::mono(6, true), brass, juce::Justification::centred);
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
      constexpr int optionHeight = 30;
      constexpr int gapY = 5;
      const int optionWidth = kWidth - 32;
      for (size_t i = 0; i < soundChoices_.size(); ++i)
        soundChoices_[i]->setBounds(16, 52 + static_cast<int>(i) * (optionHeight + gapY),
                                    optionWidth, optionHeight);
    }
    return;
  }

  tempo_.setBounds(12, 12, 76, Knob::heightFor(48));
  level_.setBounds(kWidth - 72, 16, 60, Knob::heightFor(36));

  // Equal fixed-size transport controls. START/STOP and TAP share geometry.
  startStop_.setBounds(104, 96, 72, 28);
  tap_.setBounds(184, 96, 72, 28);

  constexpr int selectorGap = 12;
  constexpr int selectorWidth = (kWidth - 24 - selectorGap) / 2;
  const int selectorY = 146;
  meterButton_->setBounds(12, selectorY, selectorWidth, 52);
  soundButton_->setBounds(12 + selectorWidth + selectorGap,
                          selectorY, selectorWidth, 52);
}

}  // namespace t3k::ui
