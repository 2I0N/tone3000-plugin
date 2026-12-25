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

class MetronomePopover : public Popover {
public:
  explicit MetronomePopover(Backend& backend);
  ~MetronomePopover() override;

  void refresh();
  void paint(juce::Graphics& g) override;
  void resized() override;

  std::function<void(bool)> onRunningChanged;

  static constexpr int kWidth = 356;
  static constexpr int kHeight = 224;

private:
  enum class Menu { none, beats, beatUnit, countIn, sound };
  class ChoiceButton;
  class SelectorButton;

  void openMenu(Menu menu);
  void closeMenu();
  void syncMain();
  void syncChoices();
  void syncRunning();
  void setMainControlsVisible(bool visible);

  Backend& backend_;
  Knob tempo_;
  Knob level_;
  PillButton startStop_{"START", PillButton::Style::filled};
  PillButton tap_{"TAP", PillButton::Style::outline};
  PillButton back_{"BACK", PillButton::Style::outline};

  std::unique_ptr<SelectorButton> beatsButton_;
  std::unique_ptr<SelectorButton> beatUnitButton_;
  std::unique_ptr<SelectorButton> countInButton_;
  std::unique_ptr<SelectorButton> soundButton_;

  std::vector<std::unique_ptr<ChoiceButton>> beatChoices_;
  std::vector<std::unique_ptr<ChoiceButton>> beatUnitChoices_;
  std::vector<std::unique_ptr<ChoiceButton>> countInChoices_;
  std::vector<std::unique_ptr<ChoiceButton>> soundChoices_;
  Menu activeMenu_ = Menu::none;
};

}  // namespace t3k::ui
