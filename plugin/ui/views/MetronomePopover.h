// Anchored metronome controls for the main toolbar.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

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

  // Lets the toolbar reflect whether the clock is currently running.
  std::function<void(bool)> onRunningChanged;

  static constexpr int kWidth = 356;
  static constexpr int kHeight = 156;

private:
  void syncRunning();
  void syncMeter();
  void syncCountIn();
  void cycleNumerator();
  void cycleDenominator();

  Backend& backend_;
  Knob tempo_;
  Knob level_;
  PillButton startStop_{"START", PillButton::Style::filled};
  PillButton tap_{"TAP TEMPO", PillButton::Style::outline};
  PillButton numerator_{"BEATS 4", PillButton::Style::outline};
  PillButton denominator_{"NOTE 1/4", PillButton::Style::outline};
  PillButton countIn_{"COUNT OFF", PillButton::Style::outline};
};

}  // namespace t3k::ui
