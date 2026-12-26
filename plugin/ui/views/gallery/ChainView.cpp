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
    setTooltip(title + ". Hover to reveal the balance control, drag the white dot to favor either path, right-click or press Delete to remove the routing.");
    setWantsKeyboardFocus(true);
  }

  std::function<void(float)> onChange;
  std::function<void()> onClear;

  void setValue(float next) {
    next = juce::jlimit(0.0f, 1.0f, next);
    if (std::abs(value_ - next) < 0.0005f) return;
    value_ = next;
    repaint();
  }

  void paint(juce::Graphics& g) override {
    const float cy = getHeight() * 0.5f;
    if (!hovered_ && !dragging_) {
      g.setColour(theme::kWhite.withAlpha(0.72f));
      g.fillEllipse(getWidth() * 0.5f - 2.0f, cy - 2.0f, 4.0f, 4.0f);
      return;
    }

    auto plate = getLocalBounds().toFloat().reduced(1.0f);
    g.setColour(juce::Colours::black.withAlpha(0.92f));
    g.fillRoundedRectangle(plate, plate.getHeight() * 0.5f);
    g.setColour(theme::kWhite.withAlpha(0.26f));
    g.drawRoundedRectangle(plate, plate.getHeight() * 0.5f, 1.0f);

    const float left = 7.0f;
    const float right = getWidth() - 7.0f;
    g.setColour(theme::kWhite.withAlpha(0.30f));
    g.fillRoundedRectangle(left, cy - 1.0f, right - left, 2.0f, 1.0f);
    g.setColour(theme::kWhite.withAlpha(0.36f));
    g.fillRect((left + right) * 0.5f - 0.5f, cy - 4.0f, 1.0f, 8.0f);
    const float knobX = left + (right - left) * value_;
    g.setColour(theme::kWhite);
    g.fillEllipse(knobX - 4.5f, cy - 4.5f, 9.0f, 9.0f);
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
    dragging_ = true;
    hovered_ = true;
    setFromPointer(event.position.x);
    repaint();
  }

  void mouseDrag(const juce::MouseEvent& event) override {
    if (dragging_) setFromPointer(event.position.x);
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
  void setFromPointer(float x) {
    const float left = 7.0f;
    const float right = juce::jmax(left + 1.0f, static_cast<float>(getWidth()) - 7.0f);
    const float next = juce::jlimit(0.0f, 1.0f, (x - left) / (right - left));
    if (std::abs(value_ - next) < 0.001f) return;
    value_ = next;
    repaint();
    if (onChange) onChange(value_);
  }

  float value_ = 0.5f;
  bool hovered_ = false;
  bool dragging_ = false;
};

class ChainView::Column : public juce::Component {
public:
  std::array<const Junction*, 2> points{};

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
      scroller_(std::make_unique<DragScroller>(DragScroller::Axis::horizontal)),
      column_(std::make_unique<Column>()) {
  addChildComponent(rail_);

  scroller_->setViewedComponent(column_.get(), false);
  scroller_->setFocusMargin(gallery::kEdgeFadeWidth);  // a focused tile clears the edge fade
  scroller_->onScroll = [this] { saveScroll(); };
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
      if (services_.chain.setBranch(side, after) && keyboard) focusRouting(branchPoint_, {});
    };
    l.onSetMerge = [this, side](const std::string& after) {
      const bool keyboard = routingFocused();
      if (services_.chain.setMerge(side, after) && keyboard) focusRouting(mergePoint_, {});
    };
  }
  // A removed routing leaves the focus on the dot of the gap it was at: the
  // one after the block that was last ahead of the point.
  branchPoint_.dot = std::make_unique<JunctionControl>("Parallel split balance. Drag left to favor the main path, right to favor the parallel path.");
  branchPoint_.dot->onChange = [this](float value) { services_.chain.setBranchBalance(value); };
  branchPoint_.dot->onClear = [this] {
    const bool keyboard = routingFocused();
    const auto& current = services_.chain.state();
    std::vector<std::string> ahead;
    const auto at = std::find_if(current.chainHead.rbegin(), current.chainHead.rend(),
                                 [](const ChainItem& item) { return item.isTone(); });
    if (at != current.chainHead.rend()) ahead.push_back(at->blockId);
    if (services_.chain.clearBranch() && keyboard) focusRouting(branchPoint_, ahead);
  };
  mergePoint_.dot = std::make_unique<JunctionControl>("Parallel merge balance. Drag left to favor the main path, right to favor the parallel path.");
  mergePoint_.dot->onChange = [this](float value) { services_.chain.setMergeBalance(value); };
  mergePoint_.dot->onClear = [this] {
    const bool keyboard = routingFocused();
    if (!services_.chain.state().merge) return;
    const auto& current = services_.chain.state();
    std::vector<std::string> ahead;
    const auto home = chainSideFromString(juce::String(current.branch ? current.branch->home : "left"));
    const auto& items = current.lane(home);
    const auto at = std::find_if(items.rbegin(), items.rend(),
                                 [](const ChainItem& item) { return item.isTone(); });
    if (at != items.rend()) ahead.push_back(at->blockId);
    if (services_.chain.clearMerge() && keyboard) focusRouting(mergePoint_, ahead);
  };

  column_->addChildComponent(*branchPoint_.dot);
  column_->addChildComponent(*mergePoint_.dot);
  column_->points = {&branchPoint_, &mergePoint_};
  // Tab walks the live signal lanes and the two junction controls.
  int order = 0;
  for (const auto side : kChainSides)
    lane(side).setExplicitFocusOrder(++order);
  branchPoint_.dot->setExplicitFocusOrder(++order);
  mergePoint_.dot->setExplicitFocusOrder(++order);

  services_.chain.addListener(this);
  syncFromNative();
}

ChainView::~ChainView() {
  services_.chain.removeListener(this);
}

int ChainView::tileSize() const { return gallery::tileSize(stereo()); }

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
  // A channel-local parallel merge does not sum Left and Right together.
  // The pan rail is mono only when the actual output device is mono.
  rail_.setMonoSum(state.stereoEnabled && !state.stereoOutput, false);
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
  if (!focusedId.empty())
    if (const auto side = lanes_.sideOf(focusedId))
      if (auto* moved = lane(*side).tileFor(focusedId))
        if (moved->isShowing() && !moved->hasKeyboardFocus(false)) moved->grabKeyboardFocus();
}

std::optional<ChainSide> ChainView::laneBefore(ChainSide side, ChainSide home) const {
  const auto& state = services_.chain.state();
  if (state.branch)
    home = chainSideFromString(juce::String(state.branch->home));
  if (side == ChainSide::tail)
    return state.merge && state.merge->fromParallel ? ChainSide::parallel : home;
  if (state.branch && (side == home || side == ChainSide::parallel))
    return ChainSide::head;
  if (!state.branch && isChain(side) && live(ChainSide::head))
    return ChainSide::head;
  return std::nullopt;
}

std::optional<ChainSide> ChainView::laneAfter(ChainSide side, ChainSide home) const {
  const auto& state = services_.chain.state();
  if (state.branch)
    home = chainSideFromString(juce::String(state.branch->home));
  if (side == ChainSide::head) return home;
  if (state.branch && state.merge && (side == home || side == ChainSide::parallel))
    return ChainSide::tail;
  if (!state.branch && isChain(side) && live(ChainSide::tail))
    return ChainSide::tail;
  return std::nullopt;
}

// Routing junctions expose balance controls on hover. Branching is available
// in both mono and stereo mode; stereo keeps the untouched source channel
// independent, while the selected source receives a second Parallel lane.

void ChainView::applyRouting(bool interactive) {
  const auto& state = services_.chain.state();
  const bool branched = state.branch.has_value();
  const bool merged = state.merge.has_value();
  const ChainSide home = branched
                             ? chainSideFromString(juce::String(state.branch->home))
                             : (stereo() ? ChainSide::left : ChainSide::left);

  for (const auto side : kChainSides) {
    const bool canBranch = interactive && !branched &&
                           (side == ChainSide::left || (stereo() && side == ChainSide::right));
    const bool canMerge = interactive && branched && !merged &&
                          (side == home || side == ChainSide::parallel);
    lane(side).setRouting(stereo(), canBranch, canMerge);
  }

  branchPoint_.dot->setVisible(interactive && branched);
  mergePoint_.dot->setVisible(interactive && branched);
  if (branched) {
    branchPoint_.dot->setValue(state.branch->splitBalance);
    mergePoint_.dot->setValue(state.branch->mergeBalance);
  }
}

bool ChainView::routingFocused() const {
  return branchPoint_.dot->hasKeyboardFocus(false) ||
         mergePoint_.dot->hasKeyboardFocus(false) ||
         std::any_of(laneViews_.begin(), laneViews_.end(),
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
  const int tile = tileSize();
  const int gap = gallery::kTileGap;
  const int junction = gallery::kJunctionGap;
  const auto& state = services_.chain.state();
  const bool branched = state.branch.has_value();
  const bool merged = state.merge.has_value();
  const bool twoSourceRows = stereo();
  const int height = scroller_->getHeight();

  const ChainSide home = branched
                             ? chainSideFromString(juce::String(state.branch->home))
                             : ChainSide::left;
  const ChainSide other = home == ChainSide::left ? ChainSide::right : ChainSide::left;
  const bool threeRows = branched && twoSourceRows;
  const bool twoRows = branched || twoSourceRows;
  const int rowCount = threeRows ? 3 : (twoRows ? 2 : 1);
  const int lanesHeight = tile * rowCount + gallery::kLaneGap * (rowCount - 1);
  const int top = (height - lanesHeight) / 2;
  const auto rowY = [&](int index) {
    return static_cast<float>(top + index * (tile + gallery::kLaneGap) + tile / 2);
  };

  float homeY = rowY(0);
  float parallelY = rowY(1);
  float otherY = rowY(2);
  if (branched && threeRows) {
    // The chosen channel stays on the middle row. Parallel sits immediately
    // above/below it; the untouched stereo channel occupies the outer row.
    homeY = rowY(1);
    parallelY = home == ChainSide::left ? rowY(0) : rowY(2);
    otherY = home == ChainSide::left ? rowY(2) : rowY(0);
  } else if (branched && !threeRows) {
    homeY = rowY(0);
    parallelY = rowY(1);
  } else if (twoSourceRows) {
    homeY = rowY(0);
    otherY = rowY(1);
  } else {
    homeY = rowY(0);
  }

  auto& head = lane(ChainSide::head);
  auto& left = lane(ChainSide::left);
  auto& right = lane(ChainSide::right);
  auto& parallel = lane(ChainSide::parallel);
  auto& tail = lane(ChainSide::tail);

  const auto place = [&](Junction& point, int x, int sharedEdge, int mainEdge,
                         int parallelEdge, float sharedY, float mainY, float parallelRowY) {
    point.x = x;
    point.sharedEdge = sharedEdge;
    point.mainEdge = mainEdge;
    point.parallelEdge = parallelEdge;
    point.sharedY = sharedY;
    point.mainY = mainY;
    point.parallelY = parallelRowY;
    point.dot->setBounds(x - 23, juce::roundToInt((mainY + parallelRowY) * 0.5f) - 13, 46, 26);
  };

  int x = gallery::kEdgeFadeWidth;
  branchPoint_.x.reset();
  mergePoint_.x.reset();

  if (!branched) {
    head.setRailEnds(false, false);
    left.setRailEnds(false, false);
    right.setRailEnds(false, false);
    parallel.setRailEnds(false, false);
    tail.setRailEnds(false, false);
    left.setTopLeftPosition(x, stereo() ? top : top + (lanesHeight - tile) / 2);
    right.setTopLeftPosition(x, top + tile + gallery::kLaneGap);
    const int leftEnd = x + left.getWidth();
    const int rightEnd = stereo() ? x + right.getWidth() : leftEnd;
    x = std::max(leftEnd, rightEnd);
  } else {
    head.setRailEnds(false, true);
    lane(home).setRailEnds(true, true);
    parallel.setRailEnds(true, true);
    lane(other).setRailEnds(false, false);
    tail.setRailEnds(merged, false);

    head.setTopLeftPosition(x, juce::roundToInt(homeY - tile / 2.0f));
    x += head.getWidth();
    place(branchPoint_, x + junction / 2, x, x + junction, x + junction,
          homeY, homeY, parallelY);
    x += junction;

    const int laneStartX = x;
    lane(home).setTopLeftPosition(laneStartX, juce::roundToInt(homeY - tile / 2.0f));
    parallel.setTopLeftPosition(laneStartX, juce::roundToInt(parallelY - tile / 2.0f));
    if (stereo())
      lane(other).setTopLeftPosition(laneStartX, juce::roundToInt(otherY - tile / 2.0f));

    const int homeEnd = laneStartX + lane(home).getWidth();
    const int parallelEnd = laneStartX + parallel.getWidth();
    const int otherEnd = stereo() ? laneStartX + lane(other).getWidth() : 0;
    const int joinStart = std::max(homeEnd, parallelEnd);
    place(mergePoint_, joinStart + junction / 2, joinStart + junction,
          homeEnd, parallelEnd, homeY, homeY, parallelY);
    x = joinStart + junction;

    if (merged) {
      tail.setTopLeftPosition(x, juce::roundToInt(homeY - tile / 2.0f));
      x += tail.getWidth();
    }
    if (stereo())
      x = std::max(x, otherEnd);
  }

  column_->setSize(std::max(scroller_->getWidth(), x + gallery::kEdgeFadeWidth), height);
  column_->repaint();

  if (restorePending_ && scroller_->getWidth() > 0 && !lanes_.of(ChainSide::left).empty()) {
    restorePending_ = false;
    const int saved = services_.prefs.session[UiPrefs::kChainScroll].getIntValue();
    if (saved > 0) scroller_->setViewPosition(saved, 0);
  }
}

void ChainView::saveScroll() {
  if (restorePending_) return;  // layout clamps before the restore, not the user
  services_.prefs.session[UiPrefs::kChainScroll] = juce::String(scroller_->getViewPositionX());
}

void ChainView::returnToGallery() {
  services_.prefs.session.erase(UiPrefs::kChainScroll);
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
    const bool routed = live(ChainSide::head) || live(ChainSide::tail);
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
  ChainSide side = ChainSide::left;

  if (state.branch) {
    const ChainSide home = chainSideFromString(juce::String(state.branch->home));
    const ChainSide other = home == ChainSide::left ? ChainSide::right : ChainSide::left;
    if (branchPoint_.x && centre.x < *branchPoint_.x) {
      side = ChainSide::head;
    } else if (state.merge && mergePoint_.x && centre.x >= *mergePoint_.x) {
      side = ChainSide::tail;
    } else {
      std::vector<ChainSide> candidates{home, ChainSide::parallel};
      if (state.stereoEnabled) candidates.push_back(other);
      side = *std::min_element(candidates.begin(), candidates.end(),
                               [&](ChainSide a, ChainSide b) {
        const float ay = static_cast<float>(lane(a).getY() + tileSizePx / 2);
        const float by = static_cast<float>(lane(b).getY() + tileSizePx / 2);
        return std::abs(centre.y - ay) < std::abs(centre.y - by);
      });
    }
  } else if (stereo()) {
    const int seam = lane(ChainSide::left).getBottom() + gallery::kLaneGap / 2;
    side = centre.y < seam ? ChainSide::left : ChainSide::right;
  }

  auto& target = lane(side);
  const int count = static_cast<int>(target.items().size());
  if (count == 0) {
    moveActiveTo(side, 0);
    return;
  }

  const int localX = centre.x - target.getX();
  const int slot = juce::jlimit(0, count - 1,
      juce::roundToInt(std::floor(localX / static_cast<float>(tileSizePx + gallery::kTileGap))));
  const auto from = lanes_.sideOf(activeId_);
  if (from && *from == side) {
    moveActiveTo(side, slot);
  } else {
    const int hoveredCentre = target.getX() + gallery::tileX(slot, tileSizePx) + tileSizePx / 2;
    const bool landAfter = centre.x > hoveredCentre;
    moveActiveTo(side, localX >= gallery::laneWidth(count, tileSizePx)
                           ? count : slot + (landAfter ? 1 : 0));
  }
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
  const ChainSide home = state.branch
                             ? chainSideFromString(juce::String(state.branch->home))
                             : (originSide_ == ChainSide::parallel ? ChainSide::left : originSide_);

  const auto enter = [&](ChainSide to, bool atStart) {
    moveActiveTo(to, atStart ? 0 : static_cast<int>(lanes_.of(to).size()));
  };

  if (left || right) {
    const auto next = left ? laneBefore(*side, home) : laneAfter(*side, home);
    if (next && index == (left ? 0 : count - 1)) enter(*next, !left);
    else moveActiveTo(*side, index + (left ? -1 : 1));
  } else if (up || down) {
    std::vector<ChainSide> rows;
    if (state.branch) {
      const ChainSide other = home == ChainSide::left ? ChainSide::right : ChainSide::left;
      rows = {home, ChainSide::parallel};
      if (state.stereoEnabled) rows.push_back(other);
    } else if (state.stereoEnabled) {
      rows = {ChainSide::left, ChainSide::right};
    }
    std::sort(rows.begin(), rows.end(), [&](ChainSide a, ChainSide b) {
      return lane(a).getY() < lane(b).getY();
    });
    if (rows.size() < 2) return false;

    const auto current = std::find(rows.begin(), rows.end(), *side);
    if (current == rows.end()) {
      // A shared prefix/suffix enters the selected main path at the nearest end.
      const ChainSide target = rows[up ? 0 : rows.size() - 1];
      enter(target, *side == ChainSide::head || up);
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
    if (mergePoint_.dot->hasKeyboardFocus(false) && services_.chain.state().merge)
      return services_.chain.clearMerge();
    if (branchPoint_.dot->hasKeyboardFocus(false))
      return services_.chain.clearBranch();
  }
  return false;
}

}  // namespace t3k::ui
