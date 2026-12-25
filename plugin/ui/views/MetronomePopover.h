// Anchored metronome controls for the main toolbar.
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

  static constexpr int kWidth = 392;
  static constexpr int kHeight = 290;

private:
  class ChoiceButton;

  void syncRunning();
  void syncMeter();
  void syncCountIn();

  Backend& backend_;
  Knob tempo_;
  Knob level_;
  PillButton startStop_{"START", PillButton::Style::filled};
  PillButton tap_{"TAP TEMPO", PillButton::Style::outline};
  std::vector<std::unique_ptr<ChoiceButton>> beatChoices_;
  std::vector<std::unique_ptr<ChoiceButton>> denominatorChoices_;
  std::vector<std::unique_ptr<ChoiceButton>> countInChoices_;
};

}  // namespace t3k::ui
