#include "Vst3BrowserModal.h"

#include "core/Paint.h"
#include "core/Theme.h"

namespace t3k::ui {

namespace {
constexpr int kPanelW = 620;
constexpr int kPanelH = 440;
constexpr int kPad = 20;
constexpr int kRowH = 46;
constexpr int kCorner = 14;
}  // namespace

class Vst3BrowserModal::Panel : public juce::Component {
public:
  void paint(juce::Graphics& g) override {
    const auto b = getLocalBounds().toFloat();
    paint::fill(g, b, kCorner, juce::Colour(0xff18181b));
    paint::border(g, b, kCorner, theme::kBorder, 1.0f);
  }
};

class Vst3BrowserModal::ScanTimer : public juce::Timer {
public:
  explicit ScanTimer(Vst3BrowserModal& owner) : owner_(owner) {}
  void timerCallback() override { owner_.pollScanProgress(); }

private:
  Vst3BrowserModal& owner_;
};

Vst3BrowserModal::Vst3BrowserModal(Backdrop backdrop, Services& services, bool isSwap)
    : ModalLayer(std::move(backdrop)),
      services_(services),
      isSwap_(isSwap),
      panel_(std::make_unique<Panel>()),
      scanTimer_(std::make_unique<ScanTimer>(*this)) {
  setTitle("VST3 Effects");
  onEscape = [this] {
    if (onDismiss) onDismiss();
  };
  addAndMakeVisible(*panel_);

  title_.setText(isSwap_ ? "Replace VST3 Effect" : "Add VST3 Effect", juce::dontSendNotification);
  title_.setColour(juce::Label::textColourId, theme::kWhite);
  title_.setFont(juce::FontOptions(17.0f, juce::Font::bold));
  panel_->addAndMakeVisible(title_);

  search_.setTextToShowWhenEmpty("Search VST3 plugins by name or vendor...", theme::kGray);
  search_.setColour(juce::TextEditor::backgroundColourId, juce::Colour(0xff232327));
  search_.setColour(juce::TextEditor::textColourId, theme::kWhite);
  search_.setColour(juce::TextEditor::outlineColourId, theme::kBorder);
  search_.setColour(juce::TextEditor::focusedOutlineColourId, theme::kWhite.withAlpha(0.45f));
  search_.addListener(this);
  panel_->addAndMakeVisible(search_);

  scanBtn_.setButtonText("Scan");
  scanBtn_.setColour(juce::TextButton::buttonColourId, juce::Colour(0xff2b2b31));
  scanBtn_.setColour(juce::TextButton::textColourOffId, theme::kWhite);
  scanBtn_.onClick = [this] { triggerScan(); };
  panel_->addAndMakeVisible(scanBtn_);

  folderBtn_.setButtonText("Add Folder...");
  folderBtn_.setColour(juce::TextButton::buttonColourId, juce::Colour(0xff2b2b31));
  folderBtn_.setColour(juce::TextButton::textColourOffId, theme::kWhite);
  folderBtn_.onClick = [this] { addSearchFolder(); };
  panel_->addAndMakeVisible(folderBtn_);

  list_.setModel(this);
  list_.setRowHeight(kRowH);
  list_.setColour(juce::ListBox::backgroundColourId, juce::Colour(0xff111114));
  list_.setColour(juce::ListBox::outlineColourId, theme::kBorder);
  list_.setOutlineThickness(1);
  panel_->addAndMakeVisible(list_);

  status_.setColour(juce::Label::textColourId, theme::kGray);
  status_.setFont(juce::FontOptions(12.0f));
  panel_->addAndMakeVisible(status_);

  loadBtn_.setButtonText(isSwap_ ? "Replace" : "Load Effect");
  loadBtn_.setColour(juce::TextButton::buttonColourId, juce::Colour(0xfff4f4f5));
  loadBtn_.setColour(juce::TextButton::textColourOffId, juce::Colour(0xff09090b));
  loadBtn_.setEnabled(false);
  loadBtn_.onClick = [this] { loadSelected(); };
  panel_->addAndMakeVisible(loadBtn_);

  closeBtn_.setButtonText("Close");
  closeBtn_.setColour(juce::TextButton::buttonColourId, juce::Colour(0xff2b2b31));
  closeBtn_.setColour(juce::TextButton::textColourOffId, theme::kWhite);
  closeBtn_.onClick = [this] {
    if (onDismiss) onDismiss();
  };
  panel_->addAndMakeVisible(closeBtn_);

  refreshPluginList();
  updateStatusText();

  // Check if a scan is already running.
  const auto scanState = services_.backend.getVst3ScanState();
  if (scanState.isObject() && static_cast<bool>(scanState["scanning"])) {
    scanning_ = true;
    scanBtn_.setButtonText("Cancel");
    scanTimer_->startTimerHz(10);
  }
  resized();
}

Vst3BrowserModal::~Vst3BrowserModal() {
  scanTimer_->stopTimer();
  list_.setModel(nullptr);
}

void Vst3BrowserModal::refreshPluginList() {
  allPlugins_.clear();
  const auto listVar = services_.backend.getVst3PluginList();
  if (const auto* arr = listVar.getArray()) {
    allPlugins_.reserve(static_cast<size_t>(arr->size()));
    for (const auto& entry : *arr) {
      if (!entry.isObject()) continue;
      PluginRow row;
      row.identifier = entry["identifier"].toString();
      row.name = entry["name"].toString();
      row.manufacturer = entry["manufacturer"].toString();
      row.category = entry["category"].toString();
      row.filePath = entry["filePath"].toString();
      allPlugins_.push_back(std::move(row));
    }
  }
  applyFilter();
}

void Vst3BrowserModal::applyFilter() {
  const juce::String q = search_.getText().trim().toLowerCase();
  filteredPlugins_.clear();
  for (const auto& row : allPlugins_) {
    if (q.isEmpty() || row.name.toLowerCase().contains(q) ||
        row.manufacturer.toLowerCase().contains(q) || row.category.toLowerCase().contains(q)) {
      filteredPlugins_.push_back(row);
    }
  }
  list_.updateContent();
  list_.repaint();
  loadBtn_.setEnabled(list_.getSelectedRow() >= 0 &&
                      list_.getSelectedRow() < static_cast<int>(filteredPlugins_.size()));
  updateStatusText();
}

void Vst3BrowserModal::triggerScan() {
  if (scanning_) {
    services_.backend.cancelVst3Scan();
    scanBtn_.setButtonText("Stopping...");
    scanBtn_.setEnabled(false);
    return;
  }
  services_.backend.startVst3Scan();
  scanning_ = true;
  scanProgress_ = 0.0f;
  scanBtn_.setButtonText("Cancel");
  scanTimer_->startTimerHz(10);
  updateStatusText();
}

void Vst3BrowserModal::addSearchFolder() {
  folderChooser_ = std::make_unique<juce::FileChooser>(
      "Select VST3 Plugin Folder", juce::File("C:\\Program Files\\Common Files\\VST3"));
  const auto flags =
      juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories;
  folderChooser_->launchAsync(flags, [this](const juce::FileChooser& chooser) {
    const auto dir = chooser.getResult();
    if (dir.isDirectory()) {
      services_.backend.addVst3SearchFolder(dir);
      if (!scanning_)
        triggerScan();
    }
  });
}

void Vst3BrowserModal::loadSelected() {
  const int row = list_.getSelectedRow();
  if (row < 0 || row >= static_cast<int>(filteredPlugins_.size()))
    return;
  const juce::String id = filteredPlugins_[static_cast<size_t>(row)].identifier;
  if (onSelectPlugin)
    onSelectPlugin(id);
}

void Vst3BrowserModal::updateStatusText() {
  if (scanning_) {
    const int pct = juce::roundToInt(scanProgress_ * 100.0f);
    juce::String text = "Scanning... " + juce::String(pct) + "% (" + juce::String(scanFound_) + " found)";
    if (scanCurrent_.isNotEmpty())
      text += " — " + scanCurrent_;
    status_.setText(text, juce::dontSendNotification);
  } else if (allPlugins_.empty()) {
    status_.setText("No VST3 effects cached yet. Click Scan to discover installed plugins.",
                    juce::dontSendNotification);
  } else {
    juce::String text = juce::String(static_cast<int>(filteredPlugins_.size())) + " of " +
                        juce::String(static_cast<int>(allPlugins_.size())) + " VST3 effects";
    if (scanFailed_ > 0)
      text += " (" + juce::String(scanFailed_) + " skipped)";
    status_.setText(text, juce::dontSendNotification);
  }
}

void Vst3BrowserModal::pollScanProgress() {
  const auto state = services_.backend.getVst3ScanState();
  if (!state.isObject()) {
    scanTimer_->stopTimer();
    return;
  }

  const bool stillScanning = static_cast<bool>(state["scanning"]);
  scanProgress_ = static_cast<float>(state["progress"]);
  scanFound_ = static_cast<int>(state["foundCount"]);
  scanFailed_ = static_cast<int>(state["failedCount"]);
  scanCurrent_ = state["currentPlugin"].toString();
  scanError_ = state["lastError"].toString();

  if (!stillScanning) {
    scanning_ = false;
    scanTimer_->stopTimer();
    scanBtn_.setButtonText("Scan");
    scanBtn_.setEnabled(true);
    refreshPluginList();
  }
  updateStatusText();
  repaint();
}

void Vst3BrowserModal::textEditorTextChanged(juce::TextEditor&) { applyFilter(); }

int Vst3BrowserModal::getNumRows() { return static_cast<int>(filteredPlugins_.size()); }

void Vst3BrowserModal::paintListBoxItem(int rowNumber, juce::Graphics& g, int width, int height,
                                        bool rowIsSelected) {
  if (rowNumber < 0 || rowNumber >= static_cast<int>(filteredPlugins_.size()))
    return;

  const auto& row = filteredPlugins_[static_cast<size_t>(rowNumber)];
  if (rowIsSelected)
    g.fillAll(juce::Colour(0xff2e2e36));
  else if (rowNumber % 2 == 1)
    g.fillAll(juce::Colour(0xff151519));

  g.setColour(theme::kWhite);
  g.setFont(juce::FontOptions(14.0f, juce::Font::bold));
  g.drawText(row.name, 14, 5, width - 28, 20, juce::Justification::centredLeft, true);

  juce::String sub = row.manufacturer;
  if (row.category.isNotEmpty())
    sub += (sub.isNotEmpty() ? "  •  " : "") + row.category;
  g.setColour(theme::kGray);
  g.setFont(juce::FontOptions(12.0f));
  g.drawText(sub, 14, 24, width - 28, 16, juce::Justification::centredLeft, true);
}

void Vst3BrowserModal::listBoxItemDoubleClicked(int row, const juce::MouseEvent&) {
  if (row >= 0 && row < static_cast<int>(filteredPlugins_.size())) {
    list_.selectRow(row);
    loadSelected();
  }
}

void Vst3BrowserModal::selectedRowsChanged(int lastRowSelected) {
  loadBtn_.setEnabled(lastRowSelected >= 0 &&
                      lastRowSelected < static_cast<int>(filteredPlugins_.size()));
}

bool Vst3BrowserModal::keyPressed(const juce::KeyPress& key) {
  if (key == juce::KeyPress::escapeKey) {
    if (onDismiss) onDismiss();
    return true;
  }
  if (key == juce::KeyPress::returnKey && loadBtn_.isEnabled()) {
    loadSelected();
    return true;
  }
  return ModalLayer::keyPressed(key);
}

void Vst3BrowserModal::resized() {
  ModalLayer::resized();
  const auto bounds = getLocalBounds();
  panel_->setBounds(bounds.withSizeKeepingCentre(kPanelW, kPanelH));

  auto area = panel_->getLocalBounds().reduced(kPad);
  auto top = area.removeFromTop(28);
  title_.setBounds(top);

  area.removeFromTop(10);
  auto bar = area.removeFromTop(30);
  folderBtn_.setBounds(bar.removeFromRight(100));
  bar.removeFromRight(8);
  scanBtn_.setBounds(bar.removeFromRight(76));
  bar.removeFromRight(8);
  search_.setBounds(bar);

  area.removeFromTop(10);
  auto bottom = area.removeFromBottom(32);
  loadBtn_.setBounds(bottom.removeFromRight(116));
  bottom.removeFromRight(8);
  closeBtn_.setBounds(bottom.removeFromRight(76));
  bottom.removeFromRight(10);
  status_.setBounds(bottom);

  area.removeFromBottom(10);
  list_.setBounds(area);
}

void Vst3BrowserModal::paintOverChildren(juce::Graphics& g) {
  ModalLayer::paintOverChildren(g);
  if (!scanning_)
    return;
  const auto panelBounds = panel_->getBounds();
  const int barX = panelBounds.getX() + kPad;
  const int barY = panelBounds.getBottom() - kPad - 36;
  const int barW = panelBounds.getWidth() - kPad * 2;
  g.setColour(juce::Colour(0xff27272a));
  g.fillRect(barX, barY, barW, 3);
  g.setColour(juce::Colour(0xfff4f4f5));
  g.fillRect(barX, barY, juce::roundToInt(barW * juce::jlimit(0.0f, 1.0f, scanProgress_)), 3);
}

}  // namespace t3k::ui
