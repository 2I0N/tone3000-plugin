// Compact transport and overdub controls for the shared-clock looper.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

#include "backend/Backend.h"
#include "widgets/Knob.h"
#include "widgets/PillButton.h"
#include "widgets/Popover.h"

namespace t3k::ui {

class LooperPopover : public Popover, private juce::Timer {
public:
  explicit LooperPopover(Backend& backend);
  ~LooperPopover() override;

  void refresh();
  void paint(juce::Graphics& g) override;
  void resized() override;
  void parentHierarchyChanged() override;

  std::function<void()> onStateChanged;

  static constexpr int kWidth = 328;
  static constexpr int kHeight = 190;

private:
  void sync();
  void timerCallback() override;
  juce::String stateName(int state) const;

  Backend& backend_;
  Knob feedback_;
  PillButton record_{"RECORD", PillButton::Style::filled};
  PillButton playStop_{"PLAY", PillButton::Style::outline};
  PillButton overdub_{"OVERDUB", PillButton::Style::outline};
  int lastState_ = -1;
  bool lastHasLoop_ = false;
  bool lastCapacityReached_ = false;
  int pendingExpectedState_ = -1;
  juce::String pendingStatus_;
};

}  // namespace t3k::ui
