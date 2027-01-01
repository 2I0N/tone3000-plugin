// Chain gallery: square tone tiles in horizontal lanes over a ghost rail.
// A split creates a shared Head, a selected Main lane, a Parallel lane and,
// in stereo mode, an untouched source-channel lane. An optional Tail follows
// the sum. This component owns drag orchestration and the hover-revealed
// split/merge balance controls. Lane lists are mirrored into optimistic
// local state so cross-lane drags reflow without waiting for the native roundtrip.
#pragma once

#include <array>

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "GalleryLane.h"
#include "GalleryTile.h"
#include "StereoPanRail.h"
#include "services/ChainStore.h"
#include "services/Services.h"
#include "widgets/DragScroller.h"
#include "widgets/AccessibleGroup.h"

namespace t3k::ui {

class ChainView : public juce::Component, public TileDragHost, private ChainStore::Listener {
public:
  std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override { return a11y::ignoredHandler(*this); }
  // Shared 24px under the header and above the faceplate (Plugin.tsx).
  static constexpr int kPadY = 24;
  static constexpr int kPadX = 24;

  explicit ChainView(Services& services);
  ~ChainView() override;

  // Preset load / reset: back to the gallery at the left edge.
  void returnToGallery();
  // Scale the tile grid while keeping its current scroll position.
  void setZoom(float factor);
  float zoomFactor() const { return zoom_; }

  // Open the detail takeover for a block.
  std::function<void(const std::string& blockId)> onOpenBlock;
  // Launch the Select flow: `insertBlockId` adds, a tone block's id swaps.
  std::function<void(ChainSide side, const std::string& targetBlockId)> onSelectTone;
  // Open the VST3 browser: `targetBlockId` is an insert slot (add) or a VST3 block id (swap).
  std::function<void(ChainSide side, const std::string& targetBlockId, bool isSwap)> onSelectVst3;

  // Keyboard focus to a block's tile, or the first control if it is gone.
  void focusTile(const std::string& blockId);

  // The lane: the main screen's scroller.
  DragScroller& scroller() { return *scroller_; }

  void paint(juce::Graphics& g) override;
  void paintOverChildren(juce::Graphics& g) override;
  void resized() override;
  bool keyPressed(const juce::KeyPress& key) override;

  // TileDragHost
  void tileDragStart(GalleryTile& tile, const juce::MouseEvent& e) override;
  void tileDragMove(const juce::MouseEvent& e) override;
  void tileDragEnd(const juce::MouseEvent& e) override;
  bool tileKey(GalleryTile& tile, const juce::KeyPress& key) override;

private:
  class Ghost;
  class Column;
  class JunctionControl;
  // The items of every lane, indexed by ChainSide.
  struct Lanes {
    std::array<std::vector<ChainItem>, kNumLanes> items;
    std::vector<ChainItem>& of(ChainSide side) { return items[static_cast<size_t>(side)]; }
    const std::vector<ChainItem>& of(ChainSide side) const { return items[static_cast<size_t>(side)]; }
    std::optional<ChainSide> sideOf(const std::string& id) const;
    const ChainItem* find(ChainSide side, const std::string& id) const;
  };
  // A split/merge junction: hover reveals a draggable balance control;
  // double-click/right-click (or Delete while focused) removes the routing.
  // The row coordinates and edges define the three connected rail segments.
  struct Junction {
    std::unique_ptr<JunctionControl> dot;
    std::optional<int> x;
    int sharedEdge = 0, mainEdge = 0, parallelEdge = 0;
    float sharedY = 0.0f, mainY = 0.0f, parallelY = 0.0f;
  };
  // Id of the ⌥-duplicate stand-in: the inert copy of the dragged block that
  // holds its home slot while the standard drag machinery runs untouched.
  static constexpr const char* kStandInId = "__duplicate-stand-in__";

  void chainChanged(const ChainState& state) override;
  void syncFromNative();
  void applyLanes();
  void describeTiles();
  void layoutColumn();
  GalleryLane& lane(ChainSide side) { return *laneViews_[static_cast<size_t>(side)]; }
  bool live(ChainSide side) const { return services_.chain.state().live(side); }
  // The lane before / after `side` in signal order that a tile stepping off
  // its end lands in (`home`: the selected source channel).
  std::optional<ChainSide> laneBefore(ChainSide side, ChainSide home) const;
  std::optional<ChainSide> laneAfter(ChainSide side, ChainSide home) const;
  // Routing junctions expose balance controls on hover; none while sorting.
  void applyRouting(bool interactive);
  // The keyboard focus is on a routing dot.
  bool routingFocused() const;
  void focusRouting(const Junction& point, const std::vector<std::string>& ahead);
  bool stereo() const { return services_.chain.state().stereoEnabled; }
  int tileSize() const;

  // Drag machinery (pointer and keyboard share it).
  void beginSort(GalleryTile& tile, bool pointer);
  // After a lane rebuild: hide the pointer-dragged tile's slot (the ghost
  // travels instead) or dim the keyboard-sorted tile in place.
  void markActive();
  void setDuplicateStandIn(bool on);
  void moveActiveTo(ChainSide side, int index);
  void commitSort();
  // Drop the drag state and return to native's lanes (a cancel, or the
  // tail of a commit).
  void finishSort();
  void saveScroll();

  Services& services_;
  Lanes native_, lanes_;
  bool dragging_ = false;
  std::string activeId_;
  ChainSide originSide_ = ChainSide::left;
  bool duplicating_ = false;
  bool keyboardSort_ = false;

  StereoPanRail rail_;
  std::unique_ptr<DragScroller> scroller_;
  std::unique_ptr<Column> column_;
  bool restorePending_ = true;
  float zoom_ = 1.0f;
  std::array<std::unique_ptr<GalleryLane>, kNumLanes> laneViews_;  // by ChainSide
  std::array<Junction, 2> branchPoints_, mergePoints_;
  Junction& branchPoint(ChainSide home) { return branchPoints_[home == ChainSide::right ? 1 : 0]; }
  const Junction& branchPoint(ChainSide home) const {
    return branchPoints_[home == ChainSide::right ? 1 : 0];
  }
  Junction& mergePoint(ChainSide home) { return mergePoints_[home == ChainSide::right ? 1 : 0]; }
  const Junction& mergePoint(ChainSide home) const {
    return mergePoints_[home == ChainSide::right ? 1 : 0];
  }
  std::unique_ptr<Ghost> ghost_;
  juce::Point<int> grabOffset_;
};

}  // namespace t3k::ui
