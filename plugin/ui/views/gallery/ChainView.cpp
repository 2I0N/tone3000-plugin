#include "ChainView.h"

#include <algorithm>
#include <cmath>

#include "GalleryGeometry.h"
#include "core/Fonts.h"
#include "core/Help.h"
#include "core/Paint.h"
#include "core/Theme.h"


namespace t3k::ui {

namespace {
constexpr int kTitleSize = 16;

template <typename T>
void arrayMove(std::vector<T>& v, int from, int to) {
  if (from == to || from < 0 || to < 0 || from >= static_cast<int>(v.size()) ||
      to >= static_cast<int>(v.size()))
    return;
  T item = std::move(v[static_cast<size_t>(from)]);
  v.erase(v.begin() + from);
  v.insert(v.begin() + to, std::move(item));
}

std::vector<std::string> idsOf(const std::vector<ChainItem>& items) {
  std::vector<std::string> ids;
  ids.reserve(items.size());
  for (const auto& item : items) ids.push_back(item.blockId);
  return ids;
}



}  // namespace

// The tile travelling with the pointer: a snapshot of the tile at the drag
// ghost opacity, on the overlay layer so it rides above both lanes.
class ChainView::Ghost : public juce::Component {
public:
  explicit Ghost(juce::Image image) : image_(std::move(image)) {
    setInterceptsMouseClicks(false, false);
    setAlpha(gallery::kDragGhostOpacity);
    setSize(image_.getWidth(), image_.getHeight());
  }
  void paint(juce::Graphics& g) override { g.drawImageAt(image_, 0, 0); }

private:
  juce::Image image_;
};

// The lanes column inside the scroller: the lanes, and the rails that meet
// at the branch and merge points, drawn with the same lines as the lane
// rails. On a single row (mono) the rows coincide and a point is a straight
// rail.
class ChainView::JunctionControl final : public juce::Component {
public:
  explicit JunctionControl(const juce::String& title) {
    setTitle(title);
    setHelpText(title + ". Drag the white circle up to favor Main and down to favor Parallel. Right-click or double-click to remove the routing; Delete also works when focused.");
    setWantsKeyboardFocus(true);
    // This is a dedicated drag control inside a scrollable signal chain.
    // Its vertical drag must change the control, not pan the viewport.
    setViewportIgnoreDragFlag(true);
    setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
  }

  std::function<void(float)> onChange;
  std::function<void()> onClear;

  void setBalanceEnabled(bool enabled) {
    if (balanceEnabled_ == enabled) return;
    balanceEnabled_ = enabled;
    repaint();
  }

  void setValue(float next) {
    next = juce::jlimit(0.0f, 1.0f, next);
    if (std::abs(value_ - next) < 0.0005f) return;
    value_ = next;
    repaint();
  }

  void paint(juce::Graphics& g) override {
    constexpr float kInset = 12.0f;
    const float cx = getWidth() * 0.5f;
    const float top = kInset;
    const float bottom = juce::jmax(top + 1.0f, static_cast<float>(getHeight()) - kInset);
    const float knobY = balanceEnabled_ ? top + (bottom - top) * value_
                                       : (top + bottom) * 0.5f;

    if (!hovered_ && !dragging_) {
      g.setColour(theme::kWhite.withAlpha(0.78f));
      g.fillEllipse(cx - 4.0f, knobY - 4.0f, 8.0f, 8.0f);
      return;
    }

    if (balanceEnabled_) {
      g.setColour(theme::kWhite.withAlpha(0.30f));
      g.fillRoundedRectangle(cx - 1.0f, top, 2.0f, bottom - top, 1.0f);
    }

    g.setColour(juce::Colours::black.withAlpha(0.88f));
    g.fillEllipse(cx - 11.0f, knobY - 11.0f, 22.0f, 22.0f);
    g.setColour(theme::kWhite.withAlpha(0.34f));
    g.drawEllipse(cx - 11.0f, knobY - 11.0f, 22.0f, 22.0f, 1.0f);
    g.setColour(theme::kWhite);
    g.fillEllipse(cx - 5.0f, knobY - 5.0f, 10.0f, 10.0f);
  }

  void mouseEnter(const juce::MouseEvent&) override {
    hovered_ = true;
    repaint();
  }

  void mouseExit(const juce::MouseEvent&) override {
    hovered_ = false;
    if (!dragging_) repaint();
  }

  void mouseDown(const juce::MouseEvent& event) override {
    if (event.mods.isRightButtonDown()) {
      if (onClear) onClear();
      return;
    }
    // Middle-button gestures belong to the enclosing chain pan control.
    if (!event.mods.isLeftButtonDown() || !balanceEnabled_) return;
    dragging_ = true;
    hovered_ = true;
    setFromPointer(event.position.y);
    repaint();
  }

  void mouseDrag(const juce::MouseEvent& event) override {
    if (dragging_ && balanceEnabled_) setFromPointer(event.position.y);
  }

  void mouseUp(const juce::MouseEvent&) override {
    dragging_ = false;
    repaint();
  }

  void mouseDoubleClick(const juce::MouseEvent&) override {
    if (onClear) onClear();
  }

  bool keyPressed(const juce::KeyPress& key) override {
    if (key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey) {
      if (onClear) onClear();
      return true;
    }
    return false;
  }

private:
  void setFromPointer(float y) {
    constexpr float kInset = 12.0f;
    const float top = kInset;
    const float bottom = juce::jmax(top + 1.0f, static_cast<float>(getHeight()) - kInset);
    const float next = juce::jlimit(0.0f, 1.0f, (y - top) / (bottom - top));
    if (std::abs(value_ - next) < 0.001f) return;
    value_ = next;
    repaint();
    if (onChange) onChange(value_);
  }

  float value_ = 0.5f;
  bool hovered_ = false;
  bool dragging_ = false;
  bool balanceEnabled_ = true;
};

class ChainView::Column : public juce::Component {
public:
  std::array<const Junction*, 4> points{};

  void paint(juce::Graphics& g) override {
    const float w = gallery::kLineWidth;
    const auto rail = [&](int a, int b, float y) {
      g.fillRect(juce::Rectangle<float>(static_cast<float>(std::min(a, b)), y - w / 2,
                                        static_cast<float>(std::abs(b - a)), w));
    };
    g.setColour(theme::kWhite);
    for (const auto* point : points) {
      if (point == nullptr || !point->x) continue;
      const int x = *point->x;
      rail(point->sharedEdge, x, point->sharedY);
      rail(x, point->mainEdge, point->mainY);
      rail(x, point->parallelEdge, point->parallelY);
      const float y0 = std::min(point->mainY, point->parallelY);
      const float y1 = std::max(point->mainY, point->parallelY);
      g.fillRect(juce::Rectangle<float>(x - w / 2, y0 - w / 2, w, y1 - y0 + w));
    }
  }
};

ChainView::ChainView(Services& services)
    : services_(services),
      rail_(services),
      scroller_(std::make_unique<DragScroller>(DragScroller::Axis::both)),
      column_(std::make_unique<Column>()) {
  addChildComponent(rail_);
  scroller_->setViewedComponent(column_.get(), false);
  scroller_->setFocusMargin(gallery::kEdgeFadeWidth);
  scroller_->onScroll = [this] { saveScroll(); };
  scroller_->onZoom = [this](float delta) {
    // The wheel's normalized delta works for both notched mice and trackpads.
    setZoom(zoom_ * std::pow(1.12f, delta));
  };
  addAndMakeVisible(*scroller_);

  for (const auto side : kChainSides) {
    auto& l = *(laneViews_[static_cast<size_t>(side)] = std::make_unique<GalleryLane>(services_, side));
    column_->addChildComponent(l);
    l.onOpen = [this](const std::string& id) { if (onOpenBlock) onOpenBlock(id); };
    l.onSwap = [this, side](const std::string& id) {
      if (const auto* item = services_.chain.state().findBlock(id); item != nullptr && item->isVst3()) {
        if (onSelectVst3) onSelectVst3(side, id, true);
      } else if (onSelectTone) {
        onSelectTone(side, id);
      }
    };
    l.onAdd = [this, side](const std::string& id) { if (onSelectTone) onSelectTone(side, id); };
    l.onAddVst3 = [this, side](const std::string& id) {
      if (onSelectVst3) onSelectVst3(side, id, false);
    };
    l.onPaste = [this, side](int index) { services_.chain.pasteBlock(side, index); };
    l.onSetBranch = [this, side](const std::string& after) {
      const bool keyboard = routingFocused();
      const bool changed = services_.chain.setBranch(side, after);
      if (changed && keyboard) focusRouting(branchPoint(routeHomeOf(side)), {});
    };
    l.onSetMerge = [this, side](const std::string& after) {
      const bool keyboard = routingFocused();
      const bool changed = services_.chain.setMerge(side, after);
      const auto& state = services_.chain.state();
      const ChainSide focusHome =
          state.merge && state.merge->global ? ChainSide::left : routeHomeOf(side);
      if (changed && keyboard) focusRouting(mergePoint(focusHome), {});
    };
  }

  for (const ChainSide home : {ChainSide::left, ChainSide::right}) {
    const juce::String prefix = home == ChainSide::right ? "Right " : "Left ";
    auto& branch = branchPoint(home);
    branch.dot = std::make_unique<JunctionControl>(
        prefix + "parallel split balance. Drag up to favor Main, down to favor Parallel.");
    branch.dot->onChange = [this, home](float value) {
      services_.chain.setBranchBalance(value, home);
    };
    branch.dot->onClear = [this, home] {
      const bool keyboard = routingFocused();
      const auto& state = services_.chain.state();
      const auto& prefixLane = state.lane(routeHeadSide(home));
      std::vector<std::string> ahead;
      const auto at = std::find_if(prefixLane.rbegin(), prefixLane.rend(),
                                   [](const ChainItem& item) { return item.isTone(); });
      if (at != prefixLane.rend()) ahead.push_back(at->blockId);
      if (services_.chain.clearBranch(home) && keyboard) focusRouting(branchPoint(home), ahead);
    };

    auto& merge = mergePoint(home);
    merge.dot = std::make_unique<JunctionControl>(
        prefix + "parallel merge balance. Drag up to favor Main, down to favor Parallel.");
    merge.dot->onChange = [this, home](float value) {
      services_.chain.setMergeBalance(value, home);
    };
    merge.dot->onClear = [this, home] {
      const bool keyboard = routingFocused();
      const auto& state = services_.chain.state();
      std::vector<std::string> ahead;
      const ChainSide sourceSide =
          state.merge && state.merge->global ? state.merge->home : home;
      const auto& main = state.lane(sourceSide);
      const auto at = std::find_if(main.rbegin(), main.rend(),
                                   [](const ChainItem& item) { return item.isTone(); });
      if (at != main.rend()) ahead.push_back(at->blockId);
      if (services_.chain.clearMerge(home) && keyboard) focusRouting(mergePoint(home), ahead);
    };
    column_->addChildComponent(*branch.dot);
    column_->addChildComponent(*merge.dot);
  }

  column_->points = {&branchPoint(ChainSide::left), &mergePoint(ChainSide::left),
                     &branchPoint(ChainSide::right), &mergePoint(ChainSide::right)};
  int order = 0;
  for (const auto side : kChainSides)
    lane(side).setExplicitFocusOrder(++order);
  for (const ChainSide home : {ChainSide::left, ChainSide::right}) {
    branchPoint(home).dot->setExplicitFocusOrder(++order);
    mergePoint(home).dot->setExplicitFocusOrder(++order);
  }

  services_.chain.addListener(this);
  syncFromNative();
}

ChainView::~ChainView() {
  services_.chain.removeListener(this);
}

int ChainView::tileSize() const {
  return juce::jmax(48, juce::roundToInt(static_cast<float>(gallery::tileSize(stereo())) * zoom_));
}

void ChainView::setZoom(float factor) {
  if (dragging_) return;
  const float next = juce::jlimit(0.45f, 1.35f, factor);
  if (std::abs(next - zoom_) < 0.001f) return;
  const auto before = scroller_->getViewPosition();
  zoom_ = next;
  applyLanes();  // rebuilds tile geometry and both scroll extents
  scroller_->setViewPosition(before);
}

// State
void ChainView::chainChanged(const ChainState&) { syncFromNative(); }

// Resync the optimistic lanes only when native reports new state and no
// drag is in flight.
void ChainView::syncFromNative() {
  const auto& state = services_.chain.state();
  for (const auto side : kChainSides) native_.of(side) = state.lane(side);
  if (rail_.isVisible() != stereo()) {
    // The rail takes (or frees) its column, so the scroller has to move too.
    rail_.setVisible(stereo());
    resized();
  }
  // A channel-local parallel merge keeps Left and Right independent.
  // A global stereo merge can fold its shared bus to mono when its Tail
  // contains a NAM; the pan rail reflects that as well as a mono device.
  const bool globalMergeMono = state.merge && state.merge->global && state.merge->mono;
  rail_.setMonoSum(state.stereoEnabled && (!state.stereoOutput || globalMergeMono), false);
  if (!dragging_) {
    lanes_ = native_;
    applyLanes();
  }


}

void ChainView::applyLanes() {
  const auto& state = services_.chain.state();
  const int tile = tileSize();
  // Reparenting a tile across lanes clears JUCE focus, including when a
  // keyboard move is committed or cancelled. Restore the same block.
  std::string focusedId;
  if (auto* focused = dynamic_cast<GalleryTile*>(juce::Component::getCurrentlyFocusedComponent()))
    if (isParentOf(focused)) focusedId = focused->blockId();
  // A block that changed lanes keeps its tile. Mid-drag this is what keeps
  // the gesture alive: the tile under the pointer is the component JUCE
  // delivers the drag to, and rebuilding the lane it left would destroy it
  // (the pointer's events would then go nowhere, the ghost stuck where it
  // crossed). Off-drag it just saves rebuilding a tile the resync moved.
  for (const auto to : kChainSides)
    for (const auto from : kChainSides) {
      if (from == to) continue;
      for (const auto& item : lanes_.of(to))
        if (lane(from).tileFor(item.blockId) != nullptr && lane(to).tileFor(item.blockId) == nullptr)
          lane(to).adoptTile(lane(from).releaseTile(item.blockId));
    }
  for (const auto side : kChainSides) {
    lane(side).setItems(lanes_.of(side), tile);
    lane(side).setVisible(live(side));
    lane(side).setCanPaste(state.canPasteBlock);
  }
  applyRouting(!dragging_);
  describeTiles();
  layoutColumn();
  scroller_->setMiddlePanTarget(column_.get());
  if (!focusedId.empty())
    if (const auto side = lanes_.sideOf(focusedId))
      if (auto* moved = lane(*side).tileFor(focusedId))
        if (moved->isShowing() && !moved->hasKeyboardFocus(false)) moved->grabKeyboardFocus();
}

std::optional<ChainSide> ChainView::laneBefore(ChainSide side, ChainSide home) const {
  const auto& state = services_.chain.state();
  if (state.merge && state.merge->global) {
    if (side == ChainSide::tail) return state.merge->home;
    return std::nullopt;
  }
  home = routeHomeOf(side == ChainSide::head || side == ChainSide::tail ? home : side);
  const auto& branch = home == ChainSide::right ? state.branchRight : state.branch;
  const auto& merge = home == ChainSide::right ? state.mergeRight : state.merge;
  if (side == routeTailSide(home))
    return merge && merge->fromParallel ? routeParallelSide(home) : home;
  if (branch && (side == home || side == routeParallelSide(home)))
    return routeHeadSide(home);
  return std::nullopt;
}

std::optional<ChainSide> ChainView::laneAfter(ChainSide side, ChainSide home) const {
  const auto& state = services_.chain.state();
  if (state.merge && state.merge->global) {
    if (side == ChainSide::left || side == ChainSide::right) return ChainSide::tail;
    return std::nullopt;
  }
  home = routeHomeOf(side == ChainSide::head || side == ChainSide::tail ? home : side);
  const auto& branch = home == ChainSide::right ? state.branchRight : state.branch;
  const auto& merge = home == ChainSide::right ? state.mergeRight : state.merge;
  if (side == routeHeadSide(home)) return home;
  if (branch && merge && (side == home || side == routeParallelSide(home)))
    return routeTailSide(home);
  return std::nullopt;
}

// Routing junctions expose balance controls on hover. Branching is available
// in both mono and stereo mode; stereo keeps the untouched source channel
// independent, while the selected source receives a second Parallel lane.

void ChainView::applyRouting(bool interactive) {
  const auto& state = services_.chain.state();
  const bool globalMerge = state.merge && state.merge->global;

  if (globalMerge) {
    for (const auto side : kChainSides)
      lane(side).setRouting(stereo(), false, false);
    for (const auto home : {ChainSide::left, ChainSide::right}) {
      auto& branchJunction = branchPoint(home);
      auto& mergeJunction = mergePoint(home);
      branchJunction.dot->setBalanceEnabled(true);
      branchJunction.dot->setVisible(false);
      mergeJunction.dot->setBalanceEnabled(false);
      mergeJunction.dot->setTitle("Stereo merge");
      mergeJunction.dot->setHelpText(
          "Stereo merge. Left and Right join here and the shared Tail follows. Right-click or double-click to remove.");
      mergeJunction.dot->setValue(0.5f);
      mergeJunction.dot->setVisible(interactive && home == ChainSide::left);
    }
    return;
  }

  const bool anyLocalBranch = state.branch.has_value() || state.branchRight.has_value();
  const bool anyLocalMerge = state.merge.has_value() || state.mergeRight.has_value();

  for (const auto home : {ChainSide::left, ChainSide::right}) {
    const bool rightMonoRoute = !state.stereoEnabled && state.activeSide == ChainSide::right &&
                                !state.branch && state.branchRight.has_value();
    const bool available = home == ChainSide::left || stereo() || rightMonoRoute;
    const bool canCreateBranch = home == ChainSide::left || stereo();
    const auto& branch = home == ChainSide::right ? state.branchRight : state.branch;
    const auto& merge = home == ChainSide::right ? state.mergeRight : state.merge;

    for (const auto side : {home, routeParallelSide(home)}) {
      const bool canBranch = interactive && available && canCreateBranch &&
                             side == home && !branch;
      const bool canMergeLocal = interactive && available && branch.has_value() && !merge &&
                                 (side == home || side == routeParallelSide(home));
      const bool canMergeStereo = interactive && state.stereoEnabled && !anyLocalBranch &&
                                  !anyLocalMerge && side == home;
      lane(side).setRouting(stereo(), canBranch, canMergeLocal || canMergeStereo);
    }
    lane(routeHeadSide(home)).setRouting(stereo(), false, false);
    lane(routeTailSide(home)).setRouting(stereo(), false, false);

    auto& branchJunction = branchPoint(home);
    auto& mergeJunction = mergePoint(home);
    const juce::String prefix = home == ChainSide::right ? "Right " : "Left ";
    branchJunction.dot->setBalanceEnabled(true);
    mergeJunction.dot->setBalanceEnabled(true);
    branchJunction.dot->setTitle(
        prefix + "parallel split balance. Drag up to favor Main, down to favor Parallel.");
    mergeJunction.dot->setTitle(
        prefix + "parallel merge balance. Drag up to favor Main, down to favor Parallel.");
    branchJunction.dot->setVisible(interactive && available && branch.has_value());
    mergeJunction.dot->setVisible(interactive && available && branch.has_value());
    if (branch) {
      branchJunction.dot->setValue(branch->splitBalance);
      mergeJunction.dot->setValue(branch->mergeBalance);
    }
  }
}
bool ChainView::routingFocused() const {
  for (const auto home : {ChainSide::left, ChainSide::right})
    if (branchPoint(home).dot->hasKeyboardFocus(false) ||
        mergePoint(home).dot->hasKeyboardFocus(false))
      return true;
  return std::any_of(laneViews_.begin(), laneViews_.end(),
                     [](const auto& l) { return l->gapFocused(); });
}

// A routing edit made from the keyboard keeps the focus on the routing
// controls: the point's own dot once it is set; once it is removed, the
// chain dot after one of `ahead`, else the first there is.
void ChainView::focusRouting(const Junction& point, const std::vector<std::string>& ahead) {
  if (point.dot->isShowing()) return point.dot->grabKeyboardFocus();
  for (const auto& id : ahead)
    if (!id.empty())
      for (const auto side : kChainSides)
        if (lane(side).focusGap(id)) return;
  for (const auto side : kChainSides)
    if (lane(side).isShowing() && lane(side).focusGap({})) return;
  a11y::focusFirst(*this);
}

void ChainView::focusTile(const std::string& blockId) {
  GalleryTile* tile = nullptr;
  if (const auto side = lanes_.sideOf(blockId)) tile = lane(*side).tileFor(blockId);
  if (tile != nullptr && tile->isShowing()) tile->grabKeyboardFocus();
  else a11y::focusFirst(*this);
}

// What a screen reader reads after a tile's name, on every visit: its lane
// (the lane group's own title), position and state, then the keys. The move
// keys are spoken when a move starts ("Moving ...").
void ChainView::describeTiles() {
  for (const auto side : kChainSides) {
    if (!live(side)) continue;
    const auto& items = lanes_.of(side);
    for (size_t i = 0; i < items.size(); ++i) {
      const auto& item = items[i];
      auto* tile = lane(side).tileFor(item.blockId);
      if (tile == nullptr) continue;
      juce::String text = lane(side).getTitle() + ", position " + juce::String(static_cast<int>(i) + 1) + " of " +
                          juce::String(static_cast<int>(items.size()));
      if (item.isTone()) {
        text << (item.params.enabled ? ", enabled" : ", bypassed")
             << (item.loadFailed ? ", load failed" : item.modelLoading || !item.loaded ? ", loading" : ", loaded");
      } else {
        text << ", add tone slot";
      }
      tile->setDescription(text + ". Enter opens, Space moves, Shift+F10 for more.");
    }
  }
}

std::optional<ChainSide> ChainView::Lanes::sideOf(const std::string& id) const {
  for (const auto side : kChainSides)
    if (find(side, id) != nullptr) return side;
  return std::nullopt;
}

const ChainItem* ChainView::Lanes::find(ChainSide side, const std::string& id) const {
  const auto& lane = of(side);
  const auto at = std::find_if(lane.begin(), lane.end(), [&](const ChainItem& i) { return i.blockId == id; });
  return at == lane.end() ? nullptr : &*at;
}

// Layout. The scroller fills the column, so a stretched column (see
// PluginRoot::setStretch) centres the lanes in the extra room (layoutColumn)
// while the title keeps its place under the header.
void ChainView::resized() {
  auto area = getLocalBounds().reduced(kPadX, kPadY);
  if (stereo()) rail_.setBounds(area.removeFromLeft(StereoPanRail::kWidth).withSizeKeepingCentre(
      StereoPanRail::kWidth, rail_.getHeight()));
  scroller_->setBounds(area);
  layoutColumn();
}

// The lanes left to right in signal order: head, chains, tail. The chains
// are the rows (one in mono, two in stereo); a shared lane sits on the
// middle line between them. A branch or merge point is the junction gap
// between a shared lane and the chains, where their rails meet.
void ChainView::layoutColumn() {
  // The column painter draws every junction that has an x-coordinate,
  // independently of whether its lane or dot is visible. Clear all four
  // points first: a Right-side route may become hidden when a preset switches
  // from stereo to mono, so its layoutRoute() is not called to clear itself.
  for (const auto home : {ChainSide::left, ChainSide::right}) {
    branchPoint(home).x.reset();
    mergePoint(home).x.reset();
  }

  const int tileSizePx = tileSize();
  const int junction = gallery::kJunctionGap;
  const auto& state = services_.chain.state();
  const bool rightMonoRoute = !state.stereoEnabled && state.activeSide == ChainSide::right &&
                              !state.branch && state.branchRight.has_value();
  const bool showRight = stereo() || rightMonoRoute;
  const bool leftBranched = state.branch.has_value();
  const bool rightBranched = showRight && state.branchRight.has_value();
  const bool leftMerged = state.merge.has_value();
  const bool rightMerged = showRight && state.mergeRight.has_value();
  // A Right-origin mono rig hides the dormant Left channel and starts the
  // active Right route at the first visible row.
  const int leftRows = rightMonoRoute ? 0 : (leftBranched ? 2 : 1);
  const int rightRows = showRight ? (rightBranched ? 2 : 1) : 0;
  const int rowCount = leftRows + rightRows;
  const int laneGap = juce::jmax(12, juce::roundToInt(gallery::kLaneGap * zoom_));
  const int verticalMargin = juce::jmax(20, juce::roundToInt(gallery::kEdgeFadeWidth * zoom_));
  const int lanesHeight = tileSizePx * rowCount + laneGap * juce::jmax(0, rowCount - 1);
  // Let the viewed component grow vertically when all channel rows do not
  // fit. A short single-row chain remains centred in the available viewport.
  const int height = juce::jmax(scroller_->getHeight(), lanesHeight + verticalMargin * 2);
  const int top = (height - lanesHeight) / 2;
  const auto rowY = [&](int row) {
    return static_cast<float>(top + row * (tileSizePx + laneGap) + tileSizePx / 2);
  };

  if (state.merge && state.merge->global) {
    auto& left = lane(ChainSide::left);
    auto& right = lane(ChainSide::right);
    auto& tail = lane(ChainSide::tail);
    const float leftY = rowY(0);
    const float rightY = rowY(1);
    const float middleY = (leftY + rightY) * 0.5f;
    const int originX = gallery::kEdgeFadeWidth;

    left.setRailEnds(false, true);
    right.setRailEnds(false, true);
    tail.setRailEnds(true, false);
    for (const auto side : {ChainSide::head, ChainSide::parallel, ChainSide::headRight,
                            ChainSide::parallelRight, ChainSide::tailRight}) {
      lane(side).setRailEnds(false, false);
    }
    left.setTopLeftPosition(originX, juce::roundToInt(leftY - tileSizePx / 2.0f));
    right.setTopLeftPosition(originX, juce::roundToInt(rightY - tileSizePx / 2.0f));

    const int leftEnd = originX + left.getWidth();
    const int rightEnd = originX + right.getWidth();
    const int joinStart = std::max(leftEnd, rightEnd);
    auto& junctionPoint = mergePoint(ChainSide::left);
    junctionPoint.x = joinStart + junction / 2;
    junctionPoint.sharedEdge = joinStart + junction;
    junctionPoint.mainEdge = leftEnd;
    junctionPoint.parallelEdge = rightEnd;
    junctionPoint.sharedY = middleY;
    junctionPoint.mainY = leftY;
    junctionPoint.parallelY = rightY;
    constexpr int kHandleRadius = 12;
    const int topY = juce::roundToInt(leftY);
    const int bottomY = juce::roundToInt(rightY);
    junctionPoint.dot->setBounds(*junctionPoint.x - kHandleRadius, topY - kHandleRadius,
                                 2 * kHandleRadius, bottomY - topY + 2 * kHandleRadius);

    branchPoint(ChainSide::left).x.reset();
    branchPoint(ChainSide::right).x.reset();
    mergePoint(ChainSide::right).x.reset();
    const int tailX = joinStart + junction;
    tail.setTopLeftPosition(tailX, juce::roundToInt(middleY - tileSizePx / 2.0f));
    const int xEnd = tailX + tail.getWidth();
    column_->setSize(std::max(scroller_->getWidth(), xEnd + gallery::kEdgeFadeWidth), height);
    column_->repaint();

    if (restorePending_ && scroller_->getWidth() > 0 &&
        (!lanes_.of(ChainSide::left).empty() || !lanes_.of(ChainSide::right).empty())) {
      restorePending_ = false;
      const int savedX = services_.prefs.session[UiPrefs::kChainScroll].getIntValue();
      const int savedY = services_.prefs.session[UiPrefs::kChainScrollY].getIntValue();
      if (savedX > 0 || savedY > 0) scroller_->setViewPosition(savedX, savedY);
    }
    return;
  }

  const auto layoutRoute = [&](ChainSide home, int mainRow, bool branched, bool merged) {
    const ChainSide headSide = routeHeadSide(home);
    const ChainSide parallelSide = routeParallelSide(home);
    const ChainSide tailSide = routeTailSide(home);
    auto& main = lane(home);
    auto& head = lane(headSide);
    auto& parallel = lane(parallelSide);
    auto& tail = lane(tailSide);
    const float mainY = rowY(mainRow);
    const float parallelY = branched ? rowY(mainRow + 1) : mainY;
    auto& branch = branchPoint(home);
    auto& merge = mergePoint(home);
    branch.x.reset();
    merge.x.reset();

    int x = gallery::kEdgeFadeWidth;
    if (!branched) {
      head.setRailEnds(false, false);
      parallel.setRailEnds(false, false);
      tail.setRailEnds(false, false);
      main.setRailEnds(false, false);
      main.setTopLeftPosition(x, juce::roundToInt(mainY - tileSizePx / 2.0f));
      return x + main.getWidth();
    }

    head.setRailEnds(false, true);
    main.setRailEnds(true, true);
    parallel.setRailEnds(true, true);
    tail.setRailEnds(merged, false);
    head.setTopLeftPosition(x, juce::roundToInt(mainY - tileSizePx / 2.0f));
    x += head.getWidth();

    const auto place = [&](Junction& point, int centerX, int sharedEdge, int mainEdge,
                           int parallelEdge, float sharedY, float mainRailY, float parallelRailY) {
      point.x = centerX;
      point.sharedEdge = sharedEdge;
      point.mainEdge = mainEdge;
      point.parallelEdge = parallelEdge;
      point.sharedY = sharedY;
      point.mainY = mainRailY;
      point.parallelY = parallelRailY;
      constexpr int kHandleRadius = 12;
      const int top = juce::roundToInt(std::min(mainRailY, parallelRailY));
      const int bottom = juce::roundToInt(std::max(mainRailY, parallelRailY));
      point.dot->setBounds(centerX - kHandleRadius, top - kHandleRadius,
                           2 * kHandleRadius, bottom - top + 2 * kHandleRadius);
    };

    place(branch, x + junction / 2, x, x + junction, x + junction,
          mainY, mainY, parallelY);
    x += junction;
    main.setTopLeftPosition(x, juce::roundToInt(mainY - tileSizePx / 2.0f));
    parallel.setTopLeftPosition(x, juce::roundToInt(parallelY - tileSizePx / 2.0f));
    const int mainEnd = x + main.getWidth();
    const int parallelEnd = x + parallel.getWidth();
    const int joinStart = std::max(mainEnd, parallelEnd);
    place(merge, joinStart + junction / 2, joinStart + junction,
          mainEnd, parallelEnd, mainY, mainY, parallelY);
    x = joinStart + junction;
    if (merged) {
      tail.setTopLeftPosition(x, juce::roundToInt(mainY - tileSizePx / 2.0f));
      x += tail.getWidth();
    }
    return x;
  };

  int xEnd = layoutRoute(ChainSide::left, 0, leftBranched, leftMerged);
  if (showRight)
    xEnd = std::max(xEnd, layoutRoute(ChainSide::right, leftRows, rightBranched, rightMerged));

  column_->setSize(std::max(scroller_->getWidth(), xEnd + gallery::kEdgeFadeWidth), height);
  column_->repaint();

  if (restorePending_ && scroller_->getWidth() > 0 &&
      (!lanes_.of(ChainSide::left).empty() || !lanes_.of(ChainSide::right).empty())) {
    restorePending_ = false;
    const int savedX = services_.prefs.session[UiPrefs::kChainScroll].getIntValue();
    const int savedY = services_.prefs.session[UiPrefs::kChainScrollY].getIntValue();
    if (savedX > 0 || savedY > 0) scroller_->setViewPosition(savedX, savedY);
  }
}

void ChainView::saveScroll() {
  if (restorePending_) return;  // layout clamps before the restore, not the user
  services_.prefs.session[UiPrefs::kChainScroll] = juce::String(scroller_->getViewPositionX());
  services_.prefs.session[UiPrefs::kChainScrollY] = juce::String(scroller_->getViewPositionY());
}

void ChainView::returnToGallery() {
  services_.prefs.session.erase(UiPrefs::kChainScroll);
  services_.prefs.session.erase(UiPrefs::kChainScrollY);
  scroller_->setViewPosition(0, 0);
}

void ChainView::paint(juce::Graphics& g) {
  if (stereo()) return;
  // Mono-only section title in the top-left dead space, aligned with the
  // first tile (the lane's edge-fade inset).
  const auto font = Fonts::mono(kTitleSize);
  const int x = scroller_->getX() + gallery::kEdgeFadeWidth;
  paint::text(g, "SIGNAL CHAIN", {x, kPadY, 300, juce::roundToInt(kTitleSize * 1.2f)}, font,
              theme::kWhite);
}

// Fade the lanes out under the gutters as they scroll.
void ChainView::paintOverChildren(juce::Graphics& g) {
  paint::edgeFades(g, scroller_->getBounds().toFloat(), gallery::kEdgeFadeWidth, juce::Colours::black);
}

// Sorting: pointer + keyboard
void ChainView::beginSort(GalleryTile& tile, bool pointer) {
  dragging_ = true;
  keyboardSort_ = !pointer;
  activeId_ = tile.blockId();
  originSide_ = native_.sideOf(activeId_).value_or(ChainSide::left);
  lanes_ = native_;
  duplicating_ = false;
  applyRouting(false);
}

void ChainView::tileDragStart(GalleryTile& tile, const juce::MouseEvent& e) {
  if (dragging_) finishSort();
  beginSort(tile, /*pointer=*/true);

  // The tile itself travels with the pointer; a hidden placeholder holds its
  // slot, which reveals the ghost rail behind it.
  auto* host = findParentComponentOfClass<OverlayHost>();
  if (host != nullptr) {
    auto& overlay = host->overlayLayer();
    ghost_ = std::make_unique<Ghost>(tile.createComponentSnapshot(tile.getLocalBounds()));
    const auto tileInOverlay = overlay.getLocalArea(&tile, tile.getLocalBounds());
    grabOffset_ = overlay.getLocalPoint(e.eventComponent, e.getPosition()) - tileInOverlay.getPosition();
    ghost_->setTopLeftPosition(tileInOverlay.getPosition());
    overlay.addAndMakeVisible(*ghost_);
  }
  markActive();
  if (tile.isShowing()) tile.grabKeyboardFocus();  // Escape cancels
  if (e.mods.isAltDown()) setDuplicateStandIn(true);
}

void ChainView::markActive() {
  const auto side = lanes_.sideOf(activeId_);
  if (!side) return;
  if (keyboardSort_) {
    if (auto* tile = lane(*side).tileFor(activeId_)) {
      tile->setTravelling(true);
      if (tile->isShowing()) tile->grabKeyboardFocus();
    }
  } else {
    lane(*side).setPlaceholder(activeId_);
  }
}

// Insert (or remove) the ⌥-duplicate stand-in: an inert copy of the dragged
// block pinned at its home slot. With the home slot visibly occupied the
// same gesture reads as pulling a *copy* out. Rebuilt from native state so
// toggling ⌥ mid-drag also undoes any optimistic cross-lane reflow.
void ChainView::setDuplicateStandIn(bool on) {
  const auto* item = native_.find(originSide_, activeId_);
  if (item == nullptr || item->isInsert) return;  // inserts have nothing to duplicate
  duplicating_ = on;
  lanes_ = native_;
  if (on) {
    auto& home = lanes_.of(originSide_);
    const int index = static_cast<int>(std::find_if(home.begin(), home.end(), [&](const ChainItem& i) {
                                         return i.blockId == activeId_;
                                       }) - home.begin());
    ChainItem standIn = *item;
    standIn.blockId = kStandInId;
    home.insert(home.begin() + index, standIn);
  }
  applyLanes();
  markActive();
}

// Move the active item to `index` in `side` (same-lane sort, or the live
// cross-lane reflow: the target lane parts to make room). On an unrouted
// rig empty slots are lane anchors and never change lanes; on a routed rig
// an empty slot is carried across like a block (that is how room is made in
// a lane that ends on a block at a branch or merge point).
void ChainView::moveActiveTo(ChainSide side, int index) {
  const auto from = lanes_.sideOf(activeId_);
  if (!from) return;
  auto& source = lanes_.of(*from);
  const int oldIndex = static_cast<int>(std::find_if(source.begin(), source.end(), [&](const ChainItem& i) {
                                          return i.blockId == activeId_;
                                        }) - source.begin());
  if (*from == side) {
    const int clamped = juce::jlimit(0, static_cast<int>(source.size()) - 1, index);
    if (clamped == oldIndex) return;
    arrayMove(source, oldIndex, clamped);
  } else {
    const bool routed = live(ChainSide::head) || live(ChainSide::tail) ||
                        live(ChainSide::headRight) || live(ChainSide::tailRight);
    if (!live(side) || (source[static_cast<size_t>(oldIndex)].isInsert && !routed)) return;
    ChainItem item = source[static_cast<size_t>(oldIndex)];
    source.erase(source.begin() + oldIndex);
    auto& target = lanes_.of(side);
    const int clamped = juce::jlimit(0, static_cast<int>(target.size()), index);
    target.insert(target.begin() + clamped, item);
    lane(*from).setPlaceholder({});
  }
  applyLanes();
  markActive();
}

void ChainView::tileDragMove(const juce::MouseEvent& e) {
  if (!dragging_ || ghost_ == nullptr) return;
  if (e.mods.isAltDown() != duplicating_) setDuplicateStandIn(e.mods.isAltDown());

  auto& overlay = *ghost_->getParentComponent();
  const auto pointer = overlay.getLocalPoint(e.eventComponent, e.getPosition());
  ghost_->setTopLeftPosition(pointer - grabOffset_);

  const auto centre = column_->getLocalPoint(&overlay, ghost_->getBounds().getCentre());
  const int tileSizePx = tileSize();
  const auto& state = services_.chain.state();
  const bool rightMonoRoute = !state.stereoEnabled && state.activeSide == ChainSide::right &&
                              !state.branch && state.branchRight.has_value();
  const bool showRight = stereo() || rightMonoRoute;
  ChainSide home = rightMonoRoute ? ChainSide::right : ChainSide::left;
  if (showRight && !rightMonoRoute) {
    const auto& bottomLeftLane = lane(state.branch ? ChainSide::parallel : ChainSide::left);
    const int seam = bottomLeftLane.getBottom() + gallery::kLaneGap / 2;
    if (centre.y > seam)
      home = ChainSide::right;
  }

  const auto& branch = home == ChainSide::right ? state.branchRight : state.branch;
  const auto& merge = home == ChainSide::right ? state.mergeRight : state.merge;
  ChainSide side = home;
  if (state.merge && state.merge->global) {
    if (mergePoint(ChainSide::left).x && centre.x >= *mergePoint(ChainSide::left).x)
      side = ChainSide::tail;
  } else if (branch) {
    if (branchPoint(home).x && centre.x < *branchPoint(home).x) {
      side = routeHeadSide(home);
    } else if (merge && mergePoint(home).x && centre.x >= *mergePoint(home).x) {
      side = routeTailSide(home);
    } else {
      const std::array<ChainSide, 2> candidates{home, routeParallelSide(home)};
      const float mainY = static_cast<float>(lane(candidates[0]).getY() + tileSizePx / 2);
      const float parallelY = static_cast<float>(lane(candidates[1]).getY() + tileSizePx / 2);
      side = std::abs(centre.y - mainY) <= std::abs(centre.y - parallelY)
                 ? candidates[0]
                 : candidates[1];
    }
  }

  auto& target = lane(side);
  const int count = static_cast<int>(target.items().size());
  if (count == 0) {
    moveActiveTo(side, 0);
    return;
  }

  const int localX = centre.x - target.getX();
  const int index = juce::jlimit(0, count - 1, (localX + tileSizePx / 2) / (tileSizePx + gallery::kTileGap));
  moveActiveTo(side, index);
}

void ChainView::tileDragEnd(const juce::MouseEvent&) {
  if (!dragging_) return;
  commitSort();
}

// Commit to native: ⌥-drop clones instead of moving; a lane change is one
// moveBlock (exact final index); a same-lane shuffle is one reorder. The
// chainChanged resync converges the optimistic state.
void ChainView::commitSort() {
  const auto side = lanes_.sideOf(activeId_);
  const std::string id = activeId_;
  const bool duplicating = duplicating_;
  const auto origin = originSide_;
  Lanes lanes = lanes_;
  finishSort();
  if (!side) return;

  const auto& items = lanes.of(*side);
  const int finalIndex = static_cast<int>(std::find_if(items.begin(), items.end(), [&](const ChainItem& i) {
                                            return i.blockId == id;
                                          }) - items.begin());
  if (finalIndex >= static_cast<int>(items.size())) return;

  if (duplicating && !items[static_cast<size_t>(finalIndex)].isInsert) {
    services_.chain.duplicateBlock(id, *side, finalIndex);
    return;
  }
  if (origin != *side) {
    services_.chain.moveBlockToChain(id, *side, finalIndex);
    return;
  }
  if (idsOf(native_.of(*side)) != idsOf(items)) services_.chain.reorderBlocks(idsOf(items));
}

void ChainView::finishSort() {
  dragging_ = false;
  keyboardSort_ = false;
  duplicating_ = false;
  ghost_.reset();
  for (const auto side : kChainSides) {
    lane(side).setPlaceholder({});
    // The tile follows the item across lanes, so look for it in each.
    if (auto* tile = lane(side).tileFor(activeId_)) tile->setTravelling(false);
  }
  activeId_.clear();
  lanes_ = native_;
  applyLanes();
}

// Keyboard sorting: Space on a focused tile picks it up (Enter opens),
// arrows snap it one slot per press, Space/Enter drops, Escape cancels.
// Left and right step off a lane's end into the next lane in signal order;
// up and down cross between the chains, and leave a shared lane for the
// Left or the Right chain.
bool ChainView::tileKey(GalleryTile& tile, const juce::KeyPress& key) {
  const bool pick = key == juce::KeyPress::spaceKey || key == juce::KeyPress::returnKey;
  if (dragging_ && key == juce::KeyPress::escapeKey) {
    finishSort();
    help::announce("Move cancelled");
    return true;
  }
  if (!dragging_) {
    if (!pick) return false;
    beginSort(tile, /*pointer=*/false);
    markActive();
    help::announce("Moving " + tile.getTitle() + ". Use arrow keys to move, Space to drop, Escape to cancel.");
    return true;
  }
  if (!keyboardSort_ || tile.blockId() != activeId_) return false;
  if (pick) {
    commitSort();
    help::announce("Move complete");
    return true;
  }

  const auto side = lanes_.sideOf(activeId_);
  if (!side) return false;
  const int index = lane(*side).indexOf(activeId_);
  const bool left = key == juce::KeyPress::leftKey;
  const bool right = key == juce::KeyPress::rightKey;
  const bool up = key == juce::KeyPress::upKey;
  const bool down = key == juce::KeyPress::downKey;
  const int count = static_cast<int>(lanes_.of(*side).size());
  const auto& state = services_.chain.state();
  const ChainSide home = routeHomeOf(*side);

  const auto enter = [&](ChainSide to, bool atStart) {
    moveActiveTo(to, atStart ? 0 : static_cast<int>(lanes_.of(to).size()));
  };

  if (left || right) {
    const auto next = left ? laneBefore(*side, home) : laneAfter(*side, home);
    if (next && index == (left ? 0 : count - 1)) enter(*next, !left);
    else moveActiveTo(*side, index + (left ? -1 : 1));
  } else if (up || down) {
    std::vector<ChainSide> rows;
    const bool rightMonoRoute = !state.stereoEnabled && state.activeSide == ChainSide::right &&
                                !state.branch && state.branchRight.has_value();
    if (!rightMonoRoute) {
      rows.push_back(ChainSide::left);
      if (state.branch) rows.push_back(ChainSide::parallel);
    }
    if (state.stereoEnabled || rightMonoRoute) {
      rows.push_back(ChainSide::right);
      if (state.branchRight) rows.push_back(ChainSide::parallelRight);
    }
    std::sort(rows.begin(), rows.end(), [&](ChainSide a, ChainSide b) {
      return lane(a).getY() < lane(b).getY();
    });
    if (rows.size() < 2) return false;

    const auto current = std::find(rows.begin(), rows.end(), *side);
    if (current == rows.end()) {
      const auto closest = std::min_element(rows.begin(), rows.end(), [&](ChainSide a, ChainSide b) {
        const float y = static_cast<float>(lane(*side).getY() + lane(*side).tileSize() / 2);
        const float ay = static_cast<float>(lane(a).getY() + lane(a).tileSize() / 2);
        const float by = static_cast<float>(lane(b).getY() + lane(b).tileSize() / 2);
        return std::abs(y - ay) < std::abs(y - by);
      });
      if (closest == rows.end()) return false;
      const bool atStart = *side == routeHeadSide(home) || (*side != routeTailSide(home) && up);
      enter(*closest, atStart);
    } else {
      const int row = static_cast<int>(current - rows.begin());
      const int nextRow = row + (up ? -1 : 1);
      if (nextRow < 0 || nextRow >= static_cast<int>(rows.size()))
        return false;
      moveActiveTo(rows[static_cast<size_t>(nextRow)], index);
    }
  } else {
    return false;
  }

  if (const auto now = lanes_.sideOf(activeId_))
    if (auto* moved = lane(*now).tileFor(activeId_)) {
      scroller_->reveal(*moved, gallery::kEdgeFadeWidth);
      const auto where = services_.chain.state().severalLanes()
                             ? lane(*now).getTitle().toLowerCase() + ", "
                             : juce::String();
      help::announce(moved->getTitle() + ", " + where +
                     "position " + juce::String(lane(*now).indexOf(activeId_) + 1));
    }
  return true;
}

bool ChainView::keyPressed(const juce::KeyPress& key) {
  if (dragging_ && key == juce::KeyPress::escapeKey) {
    finishSort();
    return true;
  }
  if (key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey) {
    for (const auto home : {ChainSide::left, ChainSide::right}) {
      const auto& state = services_.chain.state();
      if (mergePoint(home).dot->hasKeyboardFocus(false) &&
          (home == ChainSide::right ? state.mergeRight.has_value() : state.merge.has_value()))
        return services_.chain.clearMerge(home);
      if (branchPoint(home).dot->hasKeyboardFocus(false))
        return services_.chain.clearBranch(home);
    }
  }
  return false;
}

}  // namespace t3k::ui
