#include "ToneTile.h"

#include "GalleryGeometry.h"
#include "core/Help.h"
#include "core/Icons.h"
#include "core/Paint.h"
#include "core/Theme.h"

namespace t3k::ui {

namespace {
constexpr int kImageFadeMs = 200;
constexpr float kDimmedImage = 0.35f;
const juce::Colour kStrip = juce::Colours::black.withAlpha(0.35f);
}  // namespace

void ToneTile::Strip::paint(juce::Graphics& g) {
  g.setColour(kStrip);
  g.fillRect(getLocalBounds().withHeight(kChromeHeight));
}

ToneTile::ToneTile(Services& services, const ChainItem& block, int size)
    : GalleryTile(services, block.blockId, size),
      block_(block),
      image_(services.images),
      power_(Icon::Power, ChromeIconButton::Tone::power, help::Key::blockPower),
      swap_(Icon::ArrowLeftRight, ChromeIconButton::Tone::plain, help::Key::swapTone),
      remove_(Icon::Trash2, ChromeIconButton::Tone::plain, help::Key::removeBlock),
      glow_(services.meters, MeterStore::blockOutId(block.blockId)),
      led_(services.meters, MeterStore::blockOutId(block.blockId)) {
  image_.setCornerRadius(gallery::kTileCorner);
  image_.setGlow(glow_.glow());
  glow_.onChange = [this] { image_.setGlow(glow_.glow()); };
  addAndMakeVisible(image_);
  addChildComponent(dots_);
  addChildComponent(retry_);
  retry_.onRetry = [this] { this->services().modelLoads.retry(blockId()); };

  addAndMakeVisible(chrome_);
  for (auto* b : {&power_, &swap_, &remove_}) chrome_.addAndMakeVisible(*b);
  power_.onClick = [this] { togglePower(); };
  swap_.onClick = [this] { if (onSwap) onSwap(blockId()); };
  remove_.onClick = [this] { this->services().chain.removeBlock(blockId()); };

  addAndMakeVisible(ledSlot_);
  ledSlot_.addChildComponent(led_);
  ledSlot_.setSize(BlockLed::kSize, BlockLed::kSize);
  addMouseListener(&hover_, true);
  services.pointer.addListener(this);
  services.identity.addListener(this);

  setBlock(block);
  setHovered(false);
  resized();  // the base set the size before these children existed
}

ToneTile::~ToneTile() {
  services().identity.removeListener(this);
  services().pointer.removeListener(this);
  removeMouseListener(&hover_);
}

void ToneTile::setBlock(const ChainItem& block) {
  // A local file wears the TONE3000 tone it matches.
  block_ = services().identity.shown(block);
  enabled_ = block.params.enabled;
  const auto& tone = block_.tone;
  setHelpText(help::toneTile(tone.title));
  setTitle(tone.title);
  power_.setTitle("Enable " + tone.title);
  swap_.setTitle("Replace " + tone.title);
  remove_.setTitle("Remove " + tone.title);
  image_.setTone(tone.artwork(), tone.gear, tone.local, kGlyphSize);
  syncState();
}

void ToneTile::toneIdentityChanged() {
  if (const auto* block = services().chain.state().findBlock(block_.blockId)) setBlock(*block);
}

// A model download/prepare is in flight: `modelLoading` covers switches
// (the previous model keeps playing, so `loaded` stays true) and `!loaded`
// covers fresh blocks that have nothing to play yet.
void ToneTile::syncState() {
  const bool busy = block_.modelLoading || (!block_.loaded && !block_.loadFailed);
  const bool armed = dropArmed();
  image_.setVisible(!armed && !block_.isVst3());
  imageFade_.animateTo(enabled_ && !busy && !block_.loadFailed ? 1.0f : kDimmedImage, kImageFadeMs);
  dots_.setVisible(!armed && busy && !block_.loadFailed);
  retry_.setVisible(!armed && block_.loadFailed);
  chrome_.setVisible(!armed);
  ledSlot_.setVisible(!armed);
  power_.setOn(enabled_);
  repaint();
}

void ToneTile::togglePower() {
  enabled_ = !enabled_;
  power_.setOn(enabled_);
  imageFade_.animateTo(enabled_ ? 1.0f : kDimmedImage, kImageFadeMs);
  this->services().chain.setBlockParam(blockId(), "enabled", enabled_);
}

void ToneTile::open() {
  if (onOpen) onOpen(blockId());
}

std::vector<ContextMenu::Item> ToneTile::menuItems() {
  std::vector<ContextMenu::Item> items;
  if (block_.isVst3()) {
    items.push_back({block_.vst3EditorOpen ? "Close Plugin GUI" : "Open Plugin GUI",
                     Icon::ExternalLink, help::Key{}, [this] {
                       if (block_.vst3EditorOpen)
                         this->services().backend.closeVst3Editor(blockId());
                       else
                         this->services().backend.openVst3Editor(blockId());
                       this->services().chain.refresh();
                     },
                     /*disabled=*/!block_.loaded});
    items.push_back({"Replace VST3...", Icon::ArrowLeftRight, help::Key::swapTone,
                     [this] { if (onSwap) onSwap(blockId()); }});
    if (block_.loadFailed || block_.vst3Missing) {
      items.push_back({"Reload Plugin", Icon::RotateCcw, help::Key{}, [this] {
                         this->services().backend.reloadVst3Plugin(blockId());
                         this->services().chain.refresh();
                       }});
    }
    return items;
  }
  items.push_back({"Copy", Icon::Copy, help::Key::copyBlock,
                   [this] { this->services().chain.copyBlock(blockId()); }});
  for (auto& item : localLoadItems()) items.push_back(std::move(item));
  return items;
}

void ToneTile::dropArmedChanged(bool) { syncState(); }

void ToneTile::travellingChanged(bool) { setHovered(hovered_); }

void ToneTile::pointerMoved(const juce::MouseEvent& e, bool leaving) {
  // Leaving onto one of our own children is still hovering the tile.
  setHovered(!leaving || getLocalBounds().contains(e.getEventRelativeTo(this).getPosition()));
}

void ToneTile::setHovered(bool hovered) {
  hovered_ = hovered;
  const bool shown = services().pointer.coarse() || hovered_ || travelling();
  chrome_.setAlpha(shown ? 1.0f : 0.0f);
  chrome_.setInterceptsMouseClicks(false, shown);
}

void ToneTile::resized() {
  const auto box = getLocalBounds();
  image_.setBounds(box);
  dots_.setBounds(box.withSizeKeepingCentre(LoadingDots::kWidth, LoadingDots::kDot + 2 * LoadingDots::kMargin));
  retry_.setBounds(box.withSizeKeepingCentre(retry_.getWidth(), retry_.getHeight()));

  chrome_.setBounds(box.withHeight(kChromeHeight));
  const int y = kChromePad;
  power_.setBounds(kChromePad, y, theme::kIconBoxSize, theme::kIconBoxSize);
  remove_.setBounds(getWidth() - kChromePad - theme::kIconBoxSize, y, theme::kIconBoxSize,
                    theme::kIconBoxSize);
  swap_.setBounds(remove_.getX() - kChromeGap - theme::kIconBoxSize, y, theme::kIconBoxSize,
                  theme::kIconBoxSize);

  ledSlot_.setTopLeftPosition(getWidth() - kLedInset - BlockLed::kSize,
                              getHeight() - kLedInset - BlockLed::kSize);
}

void ToneTile::paint(juce::Graphics& g) {
  const auto box = getLocalBounds().toFloat();
  paint::fill(g, box, gallery::kTileCorner,
              block_.isVst3() ? juce::Colour(0xff1a1d24) : theme::kSurface);
  if (dropArmed()) {
    const float s = gallery::kFileDropGlyphSize;
    Icons::draw(g, Icon::Upload, box.withSizeKeepingCentre(s, s), theme::kGray);
    return;
  }
  if (block_.isVst3()) {
    const auto accent = block_.vst3Missing || block_.loadFailed
                            ? juce::Colour(0xffe05252)
                            : (enabled_ ? juce::Colour(0xff5b9cff) : theme::kGray);
    paint::border(g, box, gallery::kTileCorner, accent.withAlpha(0.55f), 1.5f);
    // Pill badge
    const auto badge = juce::Rectangle<float>(box.getX() + 10.0f, box.getBottom() - 26.0f,
                                              block_.vst3Missing ? 62.0f : 42.0f, 16.0f);
    paint::fill(g, badge, 4.0f, accent.withAlpha(0.20f));
    g.setColour(accent);
    g.setFont(juce::FontOptions(9.5f, juce::Font::bold));
    g.drawText(block_.vst3Missing ? "MISSING" : "VST3", badge, juce::Justification::centred, false);

    // Plugin name & vendor
    auto textArea = getLocalBounds().reduced(12, 36);
    g.setColour(enabled_ ? theme::kWhite : theme::kGray);
    g.setFont(juce::FontOptions(13.5f, juce::Font::bold));
    g.drawFittedText(block_.tone.title, textArea.withTrimmedBottom(20),
                     juce::Justification::centred, 3);
    if (block_.tone.user && block_.tone.user->username.isNotEmpty()) {
      g.setColour(theme::kGray);
      g.setFont(juce::FontOptions(11.0f));
      g.drawText(block_.tone.user->username, textArea.removeFromBottom(18),
                 juce::Justification::centred, true);
    }
  }
}

void ToneTile::paintOverChildren(juce::Graphics& g) {
  if (dropArmed())
    paint::dashedBorder(g, getLocalBounds().toFloat(), gallery::kTileCorner,
                        gallery::kFileDropBorder, gallery::kAddTileBorderWidth);
}

}  // namespace t3k::ui
