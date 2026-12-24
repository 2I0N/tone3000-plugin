#include "ToneTile.h"

#include <algorithm>

#include "GalleryGeometry.h"
#include "core/Fonts.h"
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
  stopTimer();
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
  if (block_.isVst3())
    image_.setCachedImage(services().backend.getVst3Thumbnail(block_.vst3Identifier), "vst3");
  else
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
  image_.setVisible(!armed);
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
  if (block_.isVst3()) watchForVst3Thumbnail();
}

void ToneTile::watchForVst3Thumbnail() {
  if (!block_.isVst3()) return;
  const auto cached = services().backend.getVst3Thumbnail(block_.vst3Identifier);
  if (cached.isValid()) {
    image_.setCachedImage(cached, "vst3");
    thumbnailWatchTicks_ = -1;
    stopTimer();
    return;
  }
  thumbnailWatchTicks_ = 0;
  startTimer(300);
}

void ToneTile::timerCallback() {
  if (!block_.isVst3()) {
    stopTimer();
    return;
  }
  const auto image = services().backend.getVst3Thumbnail(block_.vst3Identifier);
  if (image.isValid()) {
    image_.setCachedImage(image, "vst3");
    thumbnailWatchTicks_ = -1;
    stopTimer();
    return;
  }
  if (++thumbnailWatchTicks_ >= 40) {
    thumbnailWatchTicks_ = -1;
    stopTimer();
  }
}

std::vector<ContextMenu::Item> ToneTile::menuItems() {
  std::vector<ContextMenu::Item> items;
  if (block_.isVst3()) {
    items.push_back({block_.vst3EditorOpen ? "Close Plugin GUI" : "Open Plugin GUI",
                     Icon::ExternalLink, help::Key{}, [this] {
                       if (block_.vst3EditorOpen) {
                         this->services().backend.closeVst3Editor(blockId());
                         stopTimer();
                       } else {
                         this->services().backend.openVst3Editor(blockId());
                         watchForVst3Thumbnail();
                       }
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
  paint::fill(g, box, gallery::kTileCorner, theme::kSurface);

  if (dropArmed()) {
    const float s = gallery::kFileDropGlyphSize;
    Icons::draw(g, Icon::Upload, box.withSizeKeepingCentre(s, s), theme::kGray);
    return;
  }

  // Healthy VST3 blocks use the same neutral tile surface as captures.
  // Reserve the red accent for a genuinely missing or failed plugin.
  if (block_.isVst3() && (block_.vst3Missing || block_.loadFailed))
    paint::border(g, box, gallery::kTileCorner, juce::Colour(0xffe05252).withAlpha(0.65f), 1.5f);
}

void ToneTile::paintOverChildren(juce::Graphics& g) {
  if (block_.isVst3() && !dropArmed()) {
    const auto box = getLocalBounds().toFloat();

    // A restrained lower scrim keeps the plugin name legible over captured
    // editor artwork without adding another bright tile treatment.
    const float textRight = box.getRight() - kLedInset - BlockLed::kSize - 8.0f;
    // Extend the fade across the whole lower edge; only text avoids the LED.
    const auto textScrim = box.withTrimmedTop(box.getHeight() - 58.0f);
    auto fade = juce::ColourGradient::vertical(
        juce::Colours::transparentBlack, box.getBottom() - 58.0f,
        theme::kBlack.withAlpha(0.82f), box.getBottom());
    g.setGradientFill(fade);
    g.fillRect(textScrim);

    const auto mono = Fonts::mono(9.5f, true);
    const auto tag = block_.vst3Missing || block_.loadFailed
                         ? juce::String("MISSING")
                         : juce::String("VST3");
    const auto tagColour = block_.vst3Missing || block_.loadFailed
                               ? juce::Colour(0xffe05252)
                               : theme::kSubtle;
    paint::cssLine(g, tag, box.getX() + 12.0f, box.getBottom() - 58.0f,
                   14.0f, textRight - box.getX() - 12.0f, mono, tagColour);

    const float textWidth = std::max(0.0f, textRight - box.getX() - 12.0f);
    const auto titleFont = Fonts::sans(12.5f, true);
    const float titleLine = static_cast<float>(Fonts::normalLineHeight(titleFont));
    paint::cssLine(g, block_.tone.title, box.getX() + 12.0f,
                   box.getBottom() - 40.0f, titleLine, textWidth,
                   titleFont, enabled_ ? theme::kWhite : theme::kGray);

    if (block_.tone.user && block_.tone.user->username.isNotEmpty()) {
      const auto vendorFont = Fonts::sans(10.5f);
      const float vendorLine = static_cast<float>(Fonts::normalLineHeight(vendorFont));
      paint::cssLine(g, block_.tone.user->username, box.getX() + 12.0f,
                     box.getBottom() - 22.0f, vendorLine, textWidth,
                     vendorFont, theme::kMuted);
    } else if (block_.vst3Missing) {
      const auto statusFont = Fonts::sans(10.5f);
      const float statusLine = static_cast<float>(Fonts::normalLineHeight(statusFont));
      paint::cssLine(g, "Plugin file not found", box.getX() + 12.0f,
                     box.getBottom() - 22.0f, statusLine, textWidth,
                     statusFont, juce::Colour(0xffe05252));
    }
    // paintOverChildren runs after every child. Redraw the LED last so
    // the full-width fade does not dim the clip indicator.
    if (ledSlot_.isVisible()) {
      const auto ledBounds = ledSlot_.getBounds();
      juce::Graphics::ScopedSaveState state(g);
      g.addTransform(juce::AffineTransform::translation(
          static_cast<float>(ledBounds.getX()), static_cast<float>(ledBounds.getY())));
      ledSlot_.paintEntireComponent(g, true);
    }
  }

  if (dropArmed())
    paint::dashedBorder(g, getLocalBounds().toFloat(), gallery::kTileCorner,
                        gallery::kFileDropBorder, gallery::kAddTileBorderWidth);
}

}  // namespace t3k::ui
