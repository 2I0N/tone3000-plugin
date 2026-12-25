// Compact, tuner-inspired controls for the toolbar metronome.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <vector>

#include "backend/Backend.h"
#include "widgets/Knob.h"
#include "widgets/PillButton.h"
#include "widgets/Popover.h"

namespace t3k::ui {

class MetronomePopover : public Popover, private juce::Timer {
public:
  explicit MetronomePopover(Backend& backend);
  ~MetronomePopover() override;

  void refresh();
  void paint(juce::Graphics& g) override;
  void resized() override;
  void parentHierarchyChanged() override;

  std::function<void(bool)> onRunningChanged;

  static constexpr int kWidth = 356;
  static constexpr int kHeight = 212;

private:
  enum class Menu { none, meter, sound };
  class ChoiceButton;
  class SelectorButton;

  void openMenu(Menu menu);
  void closeMenu();
  void syncMain();
  void syncChoices();
  void syncRunning();
  void setMainControlsVisible(bool visible);
  void updateAnimationTimer();
  void timerCallback() override;

  Backend& backend_;
  Knob tempo_;
  Knob level_;
  PillButton startStop_{"START", PillButton::Style::filled};
  PillButton tap_{"TAP", PillButton::Style::outline};
  PillButton back_{"BACK", PillButton::Style::outline};

  std::unique_ptr<SelectorButton> meterButton_;
  std::unique_ptr<SelectorButton> soundButton_;

  std::vector<std::unique_ptr<ChoiceButton>> beatChoices_;
  std::vector<std::unique_ptr<ChoiceButton>> beatUnitChoices_;
  std::vector<std::unique_ptr<ChoiceButton>> soundChoices_;
  Menu activeMenu_ = Menu::none;

  // Visual-only pendulum phase, integrated from wall-clock time on the
  // message thread. It never schedules or modifies audio clicks.
  double pendulumPhase_ = 0.0;
  double lastAnimationTimeMs_ = 0.0;
  double pendulumAngle_ = 0.0;
};

}  // namespace t3k::ui
