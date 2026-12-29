#include "Popover.h"
#include "DragScroller.h"

#include <cmath>

namespace t3k::ui {

namespace {
void addMouseListenerToTree(juce::Component& component, juce::MouseListener* listener) {
  component.addMouseListener(listener, false);
  for (int i = 0; i < component.getNumChildComponents(); ++i)
    addMouseListenerToTree(*component.getChildComponent(i), listener);
}

void removeMouseListenerFromTree(juce::Component& component, juce::MouseListener* listener) {
  component.removeMouseListener(listener);
  for (int i = 0; i < component.getNumChildComponents(); ++i)
    removeMouseListenerFromTree(*component.getChildComponent(i), listener);
}
}  // namespace

class DragScroller::MiddlePanListener final : public juce::MouseListener {
public:
  explicit MiddlePanListener(DragScroller& owner) : owner_(owner) {}
  void mouseDown(const juce::MouseEvent& e) override { owner_.middleMouseDown(e); }
  void mouseDrag(const juce::MouseEvent& e) override { owner_.middleMouseDrag(e); }
  void mouseUp(const juce::MouseEvent& e) override { owner_.middleMouseUp(e); }

private:
  DragScroller& owner_;
};

DragScroller::DragScroller(Axis axis, Keys keys) : axis_(axis), keys_(keys) {
  const bool allowVertical = axis != Axis::horizontal;
  const bool allowHorizontal = axis != Axis::vertical;
  setScrollBarsShown(false, false, allowVertical, allowHorizontal);
  setScrollOnDragMode(ScrollOnDragMode::all);
  // A middle-button drag pans both axes, including when it starts over a tile.
  middlePanListener_ = std::make_unique<MiddlePanListener>(*this);
  // Catch presses on the viewport background. Descendant events are
  // registered separately against the live viewed component.
  addMouseListener(middlePanListener_.get(), false);
  // Not a Tab stop: the controls inside are, and the view follows them.
  setWantsKeyboardFocus(false);
  juce::Desktop::getInstance().addFocusChangeListener(this);
}

DragScroller::~DragScroller() {
  juce::Desktop::getInstance().removeFocusChangeListener(this);
  if (middlePanListener_ != nullptr) {
    if (auto* target = middlePanTarget_.getComponent())
      removeMouseListenerFromTree(*target, middlePanListener_.get());
    removeMouseListener(middlePanListener_.get());
  }
}

void DragScroller::setMiddlePanTarget(juce::Component* target) {
  if (auto* old = middlePanTarget_.getComponent())
    removeMouseListenerFromTree(*old, middlePanListener_.get());
  middlePanTarget_ = target;
  if (target != nullptr)
    addMouseListenerToTree(*target, middlePanListener_.get());
}

void DragScroller::visibleAreaChanged(const juce::Rectangle<int>&) {
  if (onScroll) onScroll();
}
void DragScroller::middleMouseDown(const juce::MouseEvent& e) {
  if (!e.mods.isMiddleButtonDown()) return;
  middlePanning_ = true;
  middlePanLast_ = getLocalPoint(e.eventComponent, e.getPosition());
  setMouseCursor(juce::MouseCursor::DraggingHandCursor);
}

void DragScroller::middleMouseDrag(const juce::MouseEvent& e) {
  if (!middlePanning_ || !e.mods.isMiddleButtonDown()) return;
  const auto current = getLocalPoint(e.eventComponent, e.getPosition());
  const auto delta = middlePanLast_ - current;
  const auto before = getViewPosition();
  setViewPosition(before.translated(delta.x, delta.y));
  middlePanLast_ = current;
}

void DragScroller::middleMouseUp(const juce::MouseEvent&) {
  if (!middlePanning_) return;
  middlePanning_ = false;
  setMouseCursor(juce::MouseCursor::NormalCursor);
}


bool DragScroller::panning(const juce::Component& c) {
  for (auto* v = c.findParentComponentOfClass<juce::Viewport>(); v != nullptr;
       v = v->findParentComponentOfClass<juce::Viewport>())
    if (v->isCurrentlyScrollingOnDrag()) return true;
  return false;
}

// Wheel-burst ownership. Wall clock rather than eventTime: the claimant's own
// handler refreshes the stamp, so both sides agree without sharing one.
bool DragScroller::wheelBurstLive() const {
  return burstOwner_ != nullptr && juce::Time::currentTimeMillis() - burstAtMs_ < kWheelBurstMs;
}

void DragScroller::claimWheelBurst(const juce::Component& owner) {
  burstOwner_ = const_cast<juce::Component*>(&owner);
  burstAtMs_ = juce::Time::currentTimeMillis();
}

bool DragScroller::wheelBurstOwnedByOther(const juce::Component& c) const {
  return wheelBurstLive() && burstOwner_.getComponent() != &c;
}

DragScroller::Span DragScroller::span(Axis axis) const {
  const auto* content = getViewedComponent();
  if (axis == Axis::vertical)
    return {getViewPositionY(), getMaximumVisibleHeight(), content != nullptr ? content->getHeight() : 0};
  return {getViewPositionX(), getMaximumVisibleWidth(), content != nullptr ? content->getWidth() : 0};
}

void DragScroller::setSpanPosition(Axis axis, int position) {
  // Viewport clamps to the content's range.
  if (axis == Axis::vertical)
    setViewPosition(getViewPositionX(), position);
  else
    setViewPosition(position, getViewPositionY());
}

bool DragScroller::scrollByKey(const juce::KeyPress& key) {
  using KP = juce::KeyPress;
  Axis selected = axis_;
  if (axis_ == Axis::both) {
    if (key == KP::upKey || key == KP::downKey || key == KP::pageUpKey ||
        key == KP::pageDownKey || key == KP::homeKey || key == KP::endKey)
      selected = Axis::vertical;
    else if (key == KP::leftKey || key == KP::rightKey)
      selected = Axis::horizontal;
    else
      return false;
  }
  const auto s = span(selected);
  if (s.content <= s.visible) return false;
  const bool vertical = selected == Axis::vertical;
  const int back = vertical ? KP::upKey : KP::leftKey;
  const int forward = vertical ? KP::downKey : KP::rightKey;
  const int page = juce::jmax(kKeyLineStep, s.visible - kKeyLineStep);
  int target;
  if (key == back)
    target = s.position - kKeyLineStep;
  else if (key == forward)
    target = s.position + kKeyLineStep;
  else if (key == KP::pageUpKey)
    target = s.position - page;
  else if (key == KP::pageDownKey)
    target = s.position + page;
  else if (key == KP::homeKey)
    target = 0;
  else if (key == KP::endKey)
    target = s.content - s.visible;
  else
    return false;
  setSpanPosition(selected, target);
  return true;
}

bool DragScroller::keyPressed(const juce::KeyPress& key) {
  if (key.isKeyCode(juce::KeyPress::upKey) || key.isKeyCode(juce::KeyPress::downKey))
    if (auto* menu = findParentComponentOfClass<Popover>()) return menu->keyPressed(key);
  return keys_ == Keys::scroll && scrollByKey(key);
}

void DragScroller::reveal(const juce::Component& target, int margin) {
  const auto* content = getViewedComponent();
  if (content == nullptr || !content->isParentOf(&target)) return;
  // The target's box in the content's space. Crossing a nested scroller on
  // the way up, the box is the part of its frame the target shows in (or
  // the frame itself while it is scrolled out of it): that scroller brings
  // the target into its own frame, and the frame is what this one shows.
  auto box = target.getLocalBounds();
  for (const auto* c = &target; c != content; c = c->getParentComponent()) {
    const auto* parent = c->getParentComponent();
    box = parent->getLocalArea(c, box);
    if (dynamic_cast<const juce::Viewport*>(parent) != nullptr) {
      const auto frame = parent->getLocalBounds();
      box = box.intersects(frame) ? box.getIntersection(frame) : frame;
    }
  }
  const auto revealAxis = [&](Axis selected) {
    const auto s = span(selected);
    const bool vertical = selected == Axis::vertical;
    const int start = (vertical ? box.getY() : box.getX()) - margin;
    const int end = (vertical ? box.getBottom() : box.getRight()) + margin;
    // Past the leading edge (or too tall to fit): align its start. Past
    // the trailing edge: align its end. Within view: leave it where it is.
    if (start < s.position || end - start > s.visible)
      setSpanPosition(selected, start);
    else if (end > s.position + s.visible)
      setSpanPosition(selected, end - s.visible);
  };

  if (axis_ == Axis::both) {
    revealAxis(Axis::horizontal);
    revealAxis(Axis::vertical);
  } else {
    revealAxis(axis_);
  }
}

void DragScroller::globalFocusChanged(juce::Component* focused) {
  if (focused != nullptr) reveal(*focused, focusMargin_);  // only a descendant of the content moves the view
}

void DragScroller::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) {
  // A knob inside claimed this burst, so leave the wheel alone until it ends:
  // the pointer drifting off its face mid-gesture must not start a pan.
  if (wheelBurstLive() && burstOwner_.getComponent() != this) return;

  // About to pan (or zoom), so this scroller owns the burst: a knob sliding
  // under the stationary pointer must not edit.
  claimWheelBurst(*this);

  if ((e.mods.isCtrlDown() || e.mods.isCommandDown()) && !e.mods.isAltDown() && onZoom) {
    const float delta = wheel.deltaY != 0.0f ? wheel.deltaY : wheel.deltaX;
    if (delta != 0.0f) onZoom(delta);
    return;
  }

  // A sideways scroller maps an ordinary wheel to horizontal travel. In a
  // two-axis scroller, Shift+wheel is the explicit horizontal-wheel fallback.
  // When only the horizontal axis overflows, a plain vertical mouse wheel
  // also falls back to horizontal travel; otherwise vertical wheel movement
  // remains vertical. Native trackpad X/Y deltas are left to the Viewport.
  const auto* content = getViewedComponent();
  const bool horizontalOnlyOverflow =
      axis_ == Axis::both && wheel.deltaX == 0.0f && !e.mods.isShiftDown() &&
      content != nullptr && content->getHeight() <= getMaximumVisibleHeight() &&
      content->getWidth() > getMaximumVisibleWidth();
  const bool remapHorizontal =
      axis_ == Axis::horizontal || (axis_ == Axis::both &&
                                    (e.mods.isShiftDown() || horizontalOnlyOverflow));
  if (!remapHorizontal || e.mods.isAltDown()) {
    juce::Viewport::mouseWheelMove(e, wheel);
    return;
  }

  const float delta = std::abs(wheel.deltaY) > std::abs(wheel.deltaX) ? wheel.deltaY : wheel.deltaX;
  wheelRemainder_ += delta * kWheelPixelsPerUnit;
  const int step = static_cast<int>(wheelRemainder_);
  wheelRemainder_ -= static_cast<float>(step);
  if (step == 0) return;
  const auto before = getViewPosition();
  setViewPosition(before.translated(-step, 0));
  if (getViewPosition() == before) juce::Component::mouseWheelMove(e, wheel);  // at an end: hand it to the parent
}

}  // namespace t3k::ui
