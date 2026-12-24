#include "ChainScreen.h"

#include <algorithm>

namespace t3k::ui {

ChainScreen::ChainScreen(Services& services) : services_(services), gallery_(services) {
  gallery_.onOpenBlock = [this](const std::string& id) { openDetail(id); };
  gallery_.onSelectTone = [this](ChainSide side, const std::string& id) {
    if (onSelectTone) onSelectTone(side, id);
  };
  gallery_.onSelectVst3 = [this](ChainSide side, const std::string& id, bool isSwap) {
    if (onSelectVst3) onSelectVst3(side, id, isSwap);
  };
  addAndMakeVisible(gallery_);

  // Reopen the card a swap / OAuth round trip left behind, unless its block
  // is gone (the chain changed underneath the round trip).
  const auto saved = services_.prefs.session.find(UiPrefs::kDetailBlockId);
  if (saved != services_.prefs.session.end() && saved->second.isNotEmpty()) {
    const auto id = saved->second.toStdString();
    if (services_.chain.state().findBlock(id) != nullptr)
      openDetail(id);
    else
      services_.prefs.session.erase(UiPrefs::kDetailBlockId);
  }
}

ChainScreen::~ChainScreen() = default;

void ChainScreen::openDetail(const std::string& blockId) {
  if (const auto* item = services_.chain.state().findBlock(blockId); item != nullptr && item->isVst3()) {
    services_.backend.openVst3Editor(blockId);
    services_.chain.refresh();
    return;
  }
  services_.prefs.session[UiPrefs::kDetailBlockId] = juce::String(blockId);
  detail_ = std::make_unique<BlockDetail>(services_, blockId);
  // The card may ask to close from inside a chain listener callback (its
  // block vanished); tear it down once that callback has unwound.
  detail_->onBack = [this] {
    juce::MessageManager::callAsync([safe = juce::Component::SafePointer<ChainScreen>(this)] {
      if (safe != nullptr) safe->closeDetail();
    });
  };
  detail_->onSwap = [this](const std::string& id) {
    const auto side = services_.chain.state().sideOf(id).value_or(ChainSide::left);
    if (const auto* item = services_.chain.state().findBlock(id); item != nullptr && item->isVst3()) {
      if (onSelectVst3) onSelectVst3(side, id, true);
    } else if (onSelectTone) {
      onSelectTone(side, id);
    }
  };
  addAndMakeVisible(*detail_);
  gallery_.setVisible(false);
  resized();
}

bool ChainScreen::back() {
  if (!detail_) return false;
  detail_->onBack();
  return true;
}

void ChainScreen::closeDetail() {
  services_.prefs.session.erase(UiPrefs::kDetailBlockId);
  if (!detail_) return;
  // The keyboard was in the card: back to the tile it was opened from.
  const bool focusInside = detail_->hasKeyboardFocus(true);
  const auto blockId = detail_->blockId();
  detail_.reset();
  gallery_.setVisible(true);
  resized();
  if (focusInside) gallery_.focusTile(blockId);
}

void ChainScreen::returnToGallery() {
  closeDetail();
  gallery_.returnToGallery();
}

void ChainScreen::resized() {
  gallery_.setBounds(getLocalBounds());
  if (detail_) detail_->setBounds(getLocalBounds());
}

}  // namespace t3k::ui
