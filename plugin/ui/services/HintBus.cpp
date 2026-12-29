#include "HintBus.h"

namespace t3k::ui {

HintBus::HintBus(UiPrefs& prefs) : prefs_(prefs) {}

void HintBus::setHover(const juce::String& text) {
  if (hover_ == text) return;
  hover_ = text;
  listeners.call([](Listener& l) { l.hintChanged(); });
}

void HintBus::pin(const juce::String& text) {
  if (pinned_ == text) return;
  pinned_ = text;
  listeners.call([](Listener& l) { l.hintChanged(); });
}

void HintBus::unpin(const juce::String& text) {
  if (pinned_ != text) return;
  pinned_.clear();
  listeners.call([](Listener& l) { l.hintChanged(); });
}

void HintBus::setEnabled(bool enabled) {
  if (this->enabled() == enabled) return;
  prefs_.setBool(UiPrefs::kShowHints, enabled);
  listeners.call([](Listener& l) { l.hintChanged(); });
}

// Tracker
HintTracker::HintTracker(HintBus& bus, juce::Component& root) : bus_(bus), root_(root) {
  // A recursive listener on root only sees descendants that exist when it is
  // registered. The plugin adds its member views afterwards and creates more
  // views dynamically, so listen globally and filter to this root instead.
  juce::Desktop::getInstance().addGlobalMouseListener(this);
}

HintTracker::~HintTracker() {
  if (auto* desktop = juce::Desktop::getInstanceWithoutCreating())
    desktop->removeGlobalMouseListener(this);
}

void HintTracker::resolve(const juce::MouseEvent& e) {
  auto* const eventComponent = e.eventComponent;
  if (eventComponent == nullptr ||
      (eventComponent != &root_ && !root_.isParentOf(eventComponent))) {
    bus_.setHover({});
    return;
  }

  for (auto* c = eventComponent; c != nullptr; c = c->getParentComponent()) {
    if (c->getHelpText().isNotEmpty()) {
      bus_.setHover(c->getHelpText());
      return;
    }
    if (c == &root_) break;
  }
  bus_.setHover({});
}

void HintTracker::mouseExit(const juce::MouseEvent& e) {
  // Only a root exit means the pointer left the UI; child exits are followed
  // by an enter/move on the newly hovered component.
  if (e.eventComponent == &root_) bus_.setHover({});
}

void HintTracker::mouseUp(const juce::MouseEvent& e) {
  // A touch press is the hover equivalent, so the release is the un-hover.
  if (e.source.isTouch()) bus_.setHover({});
}

}  // namespace t3k::ui
