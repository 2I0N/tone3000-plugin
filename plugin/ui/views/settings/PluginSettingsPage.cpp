#include "PluginSettingsPage.h"

#include "InlineChrome.h"
#include "core/Fonts.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "widgets/AccessibleGroup.h"
#include "widgets/TextField.h"

namespace t3k::ui {

namespace {
// External docs: how to measure your rig's calibration levels.
const char* const kCalibrationDocsUrl =
    "https://neural-amp-modeler.readthedocs.io/en/latest/tutorials/calibration.html";

// Oversampling rate choices: the osFactor parameter's choice indices; the
// DSP maps index i to 2^(i+1).
const std::vector<SelectField::Option> kOsFactorOptions = {
    {"0", "2X - Default", {}}, {"1", "4X", {}}, {"2", "8X", {}}};

RichText copy(std::initializer_list<TextRun> runs) { return RichText(runs); }
}  // namespace

// DbuField
// The calibration level: an outlined number field with a bold grey "dBu"
// suffix. Edits are a draft while focused (committing every keystroke would
// reformat the value under the cursor); blur or Enter commits.
class PluginSettingsPage::DbuField : public FormItem {
public:
  static constexpr int kSuffixPad = 52;
  static constexpr float kSuffixPx = 14;

  // `onCommit` runs after a value is written to the parameter.
  DbuField(ParamBinding& param, std::function<void()> onCommit) : param_(param), onCommit_(std::move(onCommit)) {
    field_.setBackground(juce::Colours::transparentBlack);
    field_.setBorder(form::kFieldBorder);
    field_.setCornerRadius(form::kFieldRadius);
    field_.setFontSize(form::kFieldPx);
    field_.setPadding(form::kFieldPadY, form::kFieldPadX, kSuffixPad);
    field_.setPlaceholder("Value");
    field_.setName("Calibration level");
    field_.onEnter = [this] { commit(); };
    field_.onBlur = [this] { commit(); };
    addAndMakeVisible(field_);
    sync();
  }

  // Reflect the parameter unless the user is mid-edit.
  void sync() {
    if (field_.hasFocus()) return;
    field_.setText(juce::String(value(), 1));
  }

  float heightFor(float) const override { return static_cast<float>(form::fieldHeight()); }

  void paint(juce::Graphics& g) override {
    const auto font = Fonts::sans(kSuffixPx, true);
    const float lineH = static_cast<float>(Fonts::normalLineHeight(kSuffixPx));
    const float w = Fonts::width(font, "dBu");
    paint::cssLine(g, "dBu", getWidth() - form::kFieldPadX - w, std::round((getHeight() - lineH) / 2), lineH,
                   w + 2, font, theme::kGray);
  }

  void resized() override { field_.setBounds(getLocalBounds()); }

private:
  float value() const { return param_.normalised() * (kDbuMax - kDbuMin) + kDbuMin; }

  void commit() {
    const auto text = field_.text().trim();
    if (text.isNotEmpty() && text.containsOnly("-+.0123456789")) {
      const float normalised = (text.getFloatValue() - kDbuMin) / (kDbuMax - kDbuMin);
      param_.set(juce::jlimit(0.0f, 1.0f, normalised));
      if (onCommit_) onCommit_();
    }
    field_.setText(juce::String(value(), 1));
  }

  ParamBinding& param_;
  std::function<void()> onCommit_;
  TextField field_;
};

// PluginSettingsPage
PluginSettingsPage::PluginSettingsPage(Services& services)
    : FormStack(form::kSectionGap),
      services_(services),
      infoBar_("Show Info Bar",
               "Shows help text on hover explaining what elements do, plus keyboard shortcuts and a CPU meter."),
      showGate_("Show Gate", "Reduces unwanted noise like hum and hiss while you're playing."),
      showPitch_("Show Pitch Shift",
                 "Transpose your instrument up or down without retuning or use a MIDI expression pedal for "
                 "whammy-style effects."),
      namSize_("NAM A2 Size",
               "Default size for new NAM blocks. Existing blocks keep their own, so presets load as saved."),
      lite_("A2-Lite", "Sounds great and uses less CPU"),
      full_("A2-Full", "Maximum accuracy model"),
      blockSize_("Per-Block NAM Size",
                 copy({TextRun::plain("Adds a "), TextRun::inlineBox(inline_chrome::liteFullChip()),
                       TextRun::plain(" toggle to every NAM block. When off, a block only shows its size if it "
                                      "differs from your default.")})),
      blockSizeTip_(copy({TextRun::plain("Look for "), TextRun::inlineBox(inline_chrome::liteFullChip()),
                          TextRun::plain(" next to each block's power button.")})),
      normalize_("Per-Block Normalization",
                 "Each block has normalization enabled, which levels output for consistent volume across signal "
                 "blocks. Turning this on reveals an optional control that lets you disable normalization per block."),
      normalizeTip_(copy({TextRun::plain("Normalization is now controlled per block. Look for the "),
                          TextRun::inlineBox(inline_chrome::icon(Icon::Equal)),
                          TextRun::plain(" icon on each block, enabled by default.")})),
      calibrateParam_(services.backend, "calibrateInput"),
      dbuParam_(services.backend, "inputCalibrationLevel"),
      osEnabledParam_(services.backend, "osEnabled"),
      osFactorParam_(services.backend, "osFactor"),
      calibration_("Calibration",
                   "Matches your input level to the capture's original recording level, for accurate gain staging."),
      dbu_(std::make_unique<DbuField>(dbuParam_, [this] { rememberMachineDefault(dbuParam_); })),
      calibrationHelp_(copy({TextRun::plain("Set the dBu level that matches your DAW's max digital level. Typical "
                                            "values: +12 dBu (professional gear), +4 dBu (semi-pro). "),
                             TextRun::link("Learn More", kCalibrationDocsUrl, theme::kLinkBlue)})),
      calibrationTip_(copy({TextRun::plain("Captures that include calibration data show a "),
                            TextRun::inlineBox(inline_chrome::icon(Icon::Gauge)),
                            TextRun::plain(juce::String::fromUTF8(
                                " icon on their block and it\xe2\x80\x99s enabled by default."))})),
      calibrationHandoff_("When one calibrated NAM feeds another, output calibration data also sets the handoff "
                          "level between them."),
      oversampling_("Oversampling", "Reduces aliasing. Higher rates improve quality but use more CPU."),
      rateLabel_("Rate", form::kBodyPx, false, theme::kMuted),
      multiCore_("Multi-Core Processing",
                 "Spreads the work across CPU cores for more headroom: stereo chains process in parallel, and "
                 "oversampled NAM models split across cores. Doesn't change the sound."),
      midi_("MIDI Mapping",
            "Control the plugin from pedals and knobs. Mappings are saved with the plugin and work in your DAW too."),
      midiSection_(services),
      vst3ScanRow_("Scan Plugins", "Scan your system for installed VST3 effect plugins."),
      vst3ScanBtn_("Scan", FormButton::cta()),
      vst3ScanBox_(vst3ScanBtn_, static_cast<float>(vst3ScanBtn_.preferredHeight())),
      vst3Status_("", form::kSmallPx, theme::kSubtle),
      vst3FoldersRow_("Search Folders", "Custom VST3 plugin search folders."),
      vst3AddFolderBtn_("Add folder", FormButton::text(form::kBodyPx, false, theme::kLinkBlue)),
      vst3AddFolderBox_(vst3AddFolderBtn_, static_cast<float>(vst3AddFolderBtn_.preferredHeight())),
      vst3FoldersList_("", form::kSmallPx, theme::kSubtle),
      vst3ListRow_("Detected Plugins", "List of cached VST3 effects."),
      vst3PluginListText_("", form::kSmallPx, theme::kSubtle),
      vst3CaptureRow_("Capture Editor Images",
                      "Captures missing VST3 effect images sequentially. Editors open one at a time and close automatically; plug-ins are not inserted into your signal chain."),
      vst3CaptureBtn_("Capture Missing", FormButton::cta()),
      vst3CaptureBox_(vst3CaptureBtn_, static_cast<float>(vst3CaptureBtn_.preferredHeight())),
      vst3CaptureStatus_("Only missing images are captured.", form::kSmallPx, theme::kSubtle),
      vst3CacheRow_("Cached Editor Images",
                    "Locally saved screenshots of VST3 plug-in interfaces."),
      vst3ClearCacheBtn_("Clear All", FormButton::text(form::kBodyPx, false, theme::kBrandRed)),
      vst3ClearCacheBox_(vst3ClearCacheBtn_, static_cast<float>(vst3ClearCacheBtn_.preferredHeight())),
      presets_("Presets",
               "Export your presets, with their NAM and IR files, to a ZIP file as a backup or to move them to "
               "another device. Import adds the presets in a ZIP, or preset files, to yours."),
      openPresets_("Open presets folder", FormButton::text(form::kBodyPx, false, theme::kLinkBlue)),
      openPresetsBox_(openPresets_, static_cast<float>(openPresets_.preferredHeight())),
      exportPresets_("Export Presets", FormButton::cta()),
      importPresets_("Import Presets", FormButton::cta()),
      exportPresetsBox_(exportPresets_, static_cast<float>(exportPresets_.preferredHeight())),
      importPresetsBox_(importPresets_, static_cast<float>(importPresets_.preferredHeight())),
      diagnostics_("Diagnostics", "Copy recent diagnostic logs to the clipboard and paste them into a bug report."),
      copyLogs_("Copy Logs", FormButton::cta()),
      revealLogs_("Reveal log file on disk", FormButton::text(form::kBodyPx, false, theme::kLinkBlue)),
      copyLogsBox_(copyLogs_, static_cast<float>(copyLogs_.preferredHeight())),
      revealLogsBox_(revealLogs_, static_cast<float>(revealLogs_.preferredHeight())),
      logStatus_(juce::String(), form::kSmallPx),
      account_(services),
      update_({}, FormButton::cta()),
      updateBox_(update_, static_cast<float>(update_.preferredHeight())),
      version_(juce::String(), form::kSmallPx, theme::kSubtle) {
  // Info Bar.
  infoBar_.onChange = [this](bool on) { services_.hints.setEnabled(on); };
  add(display_, infoBar_);

  // Gate / pitch: view settings the faceplate reads from the same keys.
  showGate_.onChange = [this](bool on) { services_.prefs.setBool(UiPrefs::kShowGateControl, on); };
  showPitch_.onChange = [this](bool on) { services_.prefs.setBool(UiPrefs::kShowPitchControl, on); };
  add(display_, showGate_);
  add(display_, showPitch_);

  // NAM A2 Size.
  namSize_.setInlineLabel();
  namSize_.content().setGap(form::kControlGap);
  namSize_.content().add(lite_);
  namSize_.content().add(full_);
  lite_.onSelect = [this] { services_.chain.setNamSlimSizeDefault(kSlimSizeLite); };
  full_.onSelect = [this] { services_.chain.setNamSlimSizeDefault(kSlimSizeFull); };
  add(models_, namSize_);

  // Per-block controls.
  blockSize_.content().add(blockSizeTip_);
  blockSize_.onChange = [this](bool on) { services_.prefs.setBool(UiPrefs::kShowBlockSizeControl, on); };
  add(models_, blockSize_);
  normalize_.content().add(normalizeTip_);
  normalize_.onChange = [this](bool on) { services_.prefs.setBool(UiPrefs::kShowBlockNormalizeControl, on); };
  add(models_, normalize_);

  // Calibration.
  calibration_.content().add(*dbu_);
  calibration_.content().add(calibrationHelp_);
  calibration_.content().add(calibrationTip_);
  calibration_.content().add(calibrationHandoff_);
  calibrationHelp_.onLink = [](const juce::String& href) { juce::URL(href).launchInDefaultBrowser(); };
  calibration_.onChange = [this](bool on) { setAndRemember(calibrateParam_, on ? 1.0f : 0.0f); };
  add(processing_, calibration_);

  // Oversampling.
  oversampling_.content().setGap(8);
  oversampling_.content().add(rateLabel_);
  oversampling_.content().add(osRate_);
  osRate_.setOptions(kOsFactorOptions);
  osRate_.onChange = [this](const juce::String& v) {
    if (auto* p = services_.backend.parameter("osFactor"))
      setAndRemember(osFactorParam_, p->convertTo0to1(v.getFloatValue()));
  };
  oversampling_.onChange = [this](bool on) { setAndRemember(osEnabledParam_, on ? 1.0f : 0.0f); };
  add(processing_, oversampling_);

  // Multi-core.
  multiCore_.onChange = [this](bool on) { services_.chain.setMultiCore(on); };
  add(processing_, multiCore_);

  // VST3 Plugins
  vst3ScanRow_.content().add(vst3ScanBox_);
  vst3ScanRow_.content().add(vst3Status_);
  vst3ScanBtn_.onClick = [this] { triggerVst3Scan(); };
  add(vst3Group_, vst3ScanRow_);

  vst3FoldersRow_.content().add(vst3AddFolderBox_);
  vst3FoldersRow_.content().add(vst3FoldersList_);
  vst3AddFolderBtn_.onClick = [this] { addVst3Folder(); };
  add(vst3Group_, vst3FoldersRow_);

  vst3ListRow_.content().add(vst3PluginListText_);
  add(vst3Group_, vst3ListRow_);

  vst3CaptureRow_.content().add(vst3CaptureBox_);
  vst3CaptureRow_.content().add(vst3CaptureStatus_);
  vst3CaptureBtn_.onClick = [this] { triggerVst3ThumbnailCaptureBatch(); };
  add(vst3Group_, vst3CaptureRow_);

  vst3CacheRow_.content().add(vst3ClearCacheBox_);
  vst3ClearCacheBtn_.onClick = [this] {
    if (vst3CacheWarning_ != nullptr)
      vst3CacheRow_.content().setShown(*vst3CacheWarning_, true);
  };
  vst3CacheWarning_ = std::make_unique<AlertCard>(
      AlertVariant::warn,
      RichText{TextRun::plain(
          "This permanently deletes all locally cached VST3 editor images. "
          "Installed plug-ins, presets and plug-in settings are not affected.")},
      std::vector<AlertCard::Action>{
          {"Cancel", [this] {
             if (vst3CacheWarning_ != nullptr)
               vst3CacheRow_.content().setShown(*vst3CacheWarning_, false);
           }, true},
          {"Delete All", [this] {
             const int removed = services_.backend.clearVst3Thumbnails();
             if (vst3CacheWarning_ != nullptr)
               vst3CacheRow_.content().setShown(*vst3CacheWarning_, false);
             services_.chain.refresh();
             refreshVst3List();
             services_.toast.show(removed == 1
                                      ? "Deleted 1 cached image"
                                      : "Deleted " + juce::String(removed) + " cached images");
           }, false},
      });
  vst3CacheRow_.content().add(*vst3CacheWarning_);
  vst3CacheRow_.content().setShown(*vst3CacheWarning_, false);
  add(vst3Group_, vst3CacheRow_);

  refreshVst3List();

  // MIDI Mapping.
  midi_.setInlineLabel();
  midi_.content().add(midiSection_);
  a11y::makeGroup(midi_, "MIDI Mapping");
  add(midi_);

  // Native Files/document picker also exposes iCloud Drive on iPad.
  presets_.setInlineLabel();
  presets_.content().setGap(form::kControlGap);
  presets_.content().add(exportPresetsBox_);
  presets_.content().add(importPresetsBox_);
  exportPresets_.onClick = [this] { exportPresets(); };
  importPresets_.onClick = [this] { importPresets(); };
  if (services_.backend.canOpenPresetsFolder()) {
    presets_.content().add(openPresetsBox_);
    openPresets_.onClick = [this] { services_.backend.openPresetsFolder(); };
  }
  a11y::makeGroup(presets_, "Presets");
  add(presets_);

  // Diagnostics.
  diagnostics_.setInlineLabel();
  diagnostics_.content().setGap(form::kControlGap);
  diagnostics_.content().add(copyLogsBox_);
  diagnostics_.content().add(revealLogsBox_);
  diagnostics_.content().add(logStatus_);
  logStatus_.setVisible(false);
  copyLogs_.onClick = [this] {
    showLogStatus(services_.backend.copyLogs() ? "Logs copied to clipboard" : "No log file found yet");
  };
  revealLogs_.onClick = [this] {
    showLogStatus(services_.backend.revealLogs().isNotEmpty() ? "Revealed log file" : "No log file found yet");
  };
  a11y::makeGroup(diagnostics_, "Diagnostics");
  add(diagnostics_);

  // Account: the links to tone3000.com, while signed in.
  account_.addTo(*this);

  // Version / update footer.
  footer_.add(updateBox_);
  footer_.add(version_, form::kControlGap);
  update_.onClick = [this] {
    if (const auto& u = services_.updates.update()) juce::URL(u->url).launchInDefaultBrowser();
  };
  a11y::makeGroup(footer_, "Updates");
  add(footer_);

  for (auto* p : {&calibrateParam_, &dbuParam_, &osEnabledParam_, &osFactorParam_})
    p->onChange = [this] { syncParams(); };
  services_.prefs.addListener(this);
  services_.chain.addListener(this);
  services_.updates.addListener(this);
  syncPrefs();
  syncParams();
  syncFooter();
  chainChanged(services_.chain.state());
}

PluginSettingsPage::~PluginSettingsPage() {
  services_.updates.removeListener(this);
  services_.chain.removeListener(this);
  services_.prefs.removeListener(this);
}

void PluginSettingsPage::prefChanged(const juce::String& key) {
  if (key == UiPrefs::kShowHints || key == UiPrefs::kShowGateControl || key == UiPrefs::kShowPitchControl ||
      key == UiPrefs::kShowBlockSizeControl || key == UiPrefs::kShowBlockNormalizeControl)
    syncPrefs();
}

void PluginSettingsPage::syncPrefs() {
  infoBar_.setValue(services_.hints.enabled());
  showGate_.setValue(services_.prefs.getBool(UiPrefs::kShowGateControl, true));
  showPitch_.setValue(services_.prefs.getBool(UiPrefs::kShowPitchControl, false));
  const bool size = services_.prefs.getBool(UiPrefs::kShowBlockSizeControl, false);
  blockSize_.setValue(size);
  blockSize_.setExpanded(size);
  const bool normalize = services_.prefs.getBool(UiPrefs::kShowBlockNormalizeControl, false);
  normalize_.setValue(normalize);
  normalize_.setExpanded(normalize);
}

// Calibration and oversampling are host parameters (so a project reopens as
// saved) that also seed new instances machine-wide. Only a user edit here
// updates that default; a host restore or automation moving the same
// parameter does not (see Processor::persistParameterAsMachineDefault).
void PluginSettingsPage::rememberMachineDefault(const ParamBinding& param) {
  services_.backend.persistParamAsMachineDefault(param.id());
}

void PluginSettingsPage::setAndRemember(ParamBinding& param, float normalised) {
  param.set(normalised);
  rememberMachineDefault(param);
}

void PluginSettingsPage::syncParams() {
  const bool calibrate = calibrateParam_.boolValue();
  calibration_.setValue(calibrate);
  calibration_.setExpanded(calibrate);
  dbu_->sync();
  const bool os = osEnabledParam_.boolValue();
  oversampling_.setValue(os);
  oversampling_.setExpanded(os);
  if (auto* p = services_.backend.parameter("osFactor"))
    osRate_.setValue(juce::String(juce::roundToInt(p->convertFrom0to1(osFactorParam_.normalised()))));
}

void PluginSettingsPage::chainChanged(const ChainState& state) {
  const bool full = isSlimSizeFull(state.namSlimSizeDefault);
  lite_.setSelected(!full);
  full_.setSelected(full);
  multiCore_.setValue(state.multiCore);
}

void PluginSettingsPage::setPresetTransferBusy(bool busy) {
  presetTransferBusy_ = busy;
  exportPresets_.setEnabled(!busy);
  importPresets_.setEnabled(!busy);
}

// An AUv3 may not open a window of its own, so JUCE presents the file
// pickers over a parent there (see LocalFiles::pick).
juce::Component* PluginSettingsPage::chooserParent() {
  return juce::SystemStats::isRunningInAppExtensionSandbox() ? getTopLevelComponent() : nullptr;
}

void PluginSettingsPage::exportPresets() {
  if (presetTransferBusy_) return;
  setPresetTransferBusy(true);
  services_.toast.show("Exporting presets...");
  juce::Component::SafePointer<PluginSettingsPage> self(this);
  // Shared ownership holds the source ZIP through compression, the native
  // export picker and its callback, even if Settings/the editor is closed.
  const auto name = "TONE3000-presets-" + juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S") + ".zip";
  const auto file = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile(name, {});
  const auto temp = std::make_shared<juce::TemporaryFile>(file, file);
  services_.backend.exportPresetBackup(file, [self, temp](juce::Result result) {
    if (self == nullptr) return;
    if (result.failed()) {
      self->setPresetTransferBusy(false);
      self->services_.toast.show(result.getErrorMessage());
      return;
    }
#if JUCE_IOS
    const auto suggested = temp->getFile();  // the picker exports a copy of this file
#else
    const auto suggested = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
                               .getChildFile(temp->getFile().getFileName());
#endif
    self->presetChooser_ = std::make_unique<juce::FileChooser>("Export Presets", suggested, "*.zip", true,
                                                               false, self->chooserParent());
    self->presetChooser_->launchAsync(juce::FileBrowserComponent::saveMode |
                                     juce::FileBrowserComponent::canSelectFiles |
                                     juce::FileBrowserComponent::warnAboutOverwriting,
        [self, temp](const juce::FileChooser& chooser) {
          if (self == nullptr) return;
          const auto url = chooser.getURLResult();
          if (!url.isEmpty()) {
#if JUCE_IOS
            // JUCE passes the existing ZIP to Apple's export-as-copy picker;
            // Apple has already copied it to Files/iCloud before this callback.
            self->services_.toast.show("Presets exported");
#else
            const auto target = chooser.getResult();
            juce::TemporaryFile output(target);
            const bool saved = temp->getFile().copyFileTo(output.getFile()) && output.overwriteTargetFileWithTemporary();
            self->services_.toast.show(saved ? "Presets exported" : "Could not save the presets");
#endif
          }
          // Never destroy the chooser inside its own callback.
          juce::MessageManager::callAsync([self, temp] {
            if (self != nullptr) {
              self->presetChooser_.reset();
              self->setPresetTransferBusy(false);
            }
          });
        });
  });
}

void PluginSettingsPage::importPresets() {
  if (presetTransferBusy_) return;
  setPresetTransferBusy(true);
  juce::Component::SafePointer<PluginSettingsPage> self(this);
  presetChooser_ = std::make_unique<juce::FileChooser>("Import Presets", juce::File{}, "*.zip;*.t3kpreset", true, false,
                                                       chooserParent());
  presetChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles |
                                  juce::FileBrowserComponent::canSelectMultipleItems,
      [self](const juce::FileChooser& chooser) {
        if (self == nullptr) return;
        const auto urls = chooser.getURLResults();
        juce::MessageManager::callAsync([self, urls] {
          if (self == nullptr) return;
          self->presetChooser_.reset();
          if (urls.isEmpty()) {
            self->setPresetTransferBusy(false);
            return;
          }
          self->services_.toast.show("Importing presets...");
          self->services_.backend.importPresets(urls, [self](juce::Result result) {
            if (self == nullptr) return;
            self->setPresetTransferBusy(false);
            self->services_.presets.refresh();
            self->services_.toast.show(result.wasOk() ? "Presets imported" : result.getErrorMessage());
          });
        });
      });
}

// Version / update sit last so diagnostics stay above the footer.
void PluginSettingsPage::syncFooter() {
  const auto& update = services_.updates.update();
  const auto& version = services_.updates.localVersion();
  if (update) update_.setLabel("Update to v" + update->version);
  footer_.setShown(updateBox_, update.has_value());
  version_.setText("TONE3000 v" + version);
  footer_.setShown(version_, version.isNotEmpty());
  const bool footer = update.has_value() || version.isNotEmpty();
  setShown(footer_, footer);
  // Every section carries SECTION_GAP below it; only the footer doesn't.
  setTrailing(footer ? 0 : form::kSectionGap);
}

void PluginSettingsPage::showLogStatus(const juce::String& status) {
  logStatus_.setText(status);
  diagnostics_.content().setShown(logStatus_, true);
  logStatusClear_.start(kLogStatusMs, [this] { diagnostics_.content().setShown(logStatus_, false); });
}

void PluginSettingsPage::triggerVst3Scan() {
  if (vst3CaptureRunning_)
    return;
  if (vst3Scanning_) {
    services_.backend.cancelVst3Scan();
    vst3ScanBtn_.setLabel("Stopping...");
    vst3ScanBtn_.setEnabled(false);
    return;
  }
  services_.backend.startVst3Scan();
  vst3Scanning_ = true;
  vst3ScanBtn_.setLabel("Cancel");
  startTimerHz(10);
}

void PluginSettingsPage::triggerVst3ThumbnailCaptureBatch() {
  if (vst3CaptureRunning_) {
    services_.backend.cancelVst3ThumbnailCaptureBatch();
    vst3CaptureBtn_.setLabel("Stopping...");
    vst3CaptureBtn_.setEnabled(false);
    return;
  }

  if (vst3Scanning_) {
    vst3CaptureStatus_.setText("Wait for the VST3 scan to finish before capturing images.");
    return;
  }

  services_.backend.startVst3ThumbnailCaptureBatch();
  const auto state = services_.backend.getVst3ThumbnailCaptureBatchState();
  if (!state.isObject()) {
    vst3CaptureStatus_.setText("VST3 thumbnail capture is unavailable in this mode.");
    return;
  }

  if (!static_cast<bool>(state["running"])) {
    const auto message = state["message"].toString();
    vst3CaptureStatus_.setText(message.isNotEmpty()
                                   ? message
                                   : "No VST3 thumbnail capture started.");
    refreshVst3List();
    return;
  }

  vst3CaptureRunning_ = true;
  vst3CaptureBtn_.setLabel("Cancel");
  vst3CaptureBtn_.setEnabled(true);
  vst3ScanBtn_.setEnabled(false);
  vst3AddFolderBtn_.setEnabled(false);
  vst3ClearCacheBtn_.setEnabled(false);
  vst3CaptureStatus_.setText("Opening the first missing plug-in editor...");
  startTimerHz(5);
}

void PluginSettingsPage::addVst3Folder() {
  vst3FolderChooser_ = std::make_unique<juce::FileChooser>(
      "Select VST3 Plugin Folder", juce::File("C:\\Program Files\\Common Files\\VST3"));
  const auto flags =
      juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories;
  vst3FolderChooser_->launchAsync(flags, [this](const juce::FileChooser& chooser) {
    const auto dir = chooser.getResult();
    if (dir.isDirectory()) {
      services_.backend.addVst3SearchFolder(dir);
      refreshVst3List();
      if (!vst3Scanning_)
        triggerVst3Scan();
    }
  });
}

void PluginSettingsPage::refreshVst3List() {
  const auto listVar = services_.backend.getVst3PluginList();
  const auto scanState = services_.backend.getVst3ScanState();
  int count = 0;
  juce::String summary;
  juce::String foldersSummary;
  if (scanState.isObject()) {
    if (const auto* folders = scanState["customFolders"].getArray()) {
      for (const auto& folder : *folders) {
        const auto path = folder.toString().trim();
        if (path.isEmpty()) continue;
        if (foldersSummary.isNotEmpty()) foldersSummary += "\n";
        foldersSummary += "• " + path;
      }
    }
  }
  vst3FoldersList_.setText(foldersSummary.isNotEmpty() ? foldersSummary
                                                      : "Using the default VST3 plugin locations.");
  if (const auto* arr = listVar.getArray()) {
    count = arr->size();
    for (int i = 0; i < juce::jmin(count, 30); ++i) {
      const auto& entry = (*arr)[i];
      if (!entry.isObject()) continue;
      juce::String name = entry["name"].toString();
      juce::String mfr = entry["manufacturer"].toString();
      if (summary.isNotEmpty()) summary += "\n";
      summary += "• " + name + (mfr.isNotEmpty() ? " (" + mfr + ")" : "");
    }
    if (count > 30) summary += "\n... and " + juce::String(count - 30) + " more plugins.";
  }
  vst3Status_.setText(count == 0 ? "No VST3 plugins found yet. Click Scan." : juce::String(count) + " VST3 plugins detected.");
  vst3PluginListText_.setText(summary.isNotEmpty() ? summary : "No plugins cached.");
}

void PluginSettingsPage::timerCallback() {
  bool scanning = false;
  const auto scanState = services_.backend.getVst3ScanState();
  if (scanState.isObject()) {
    scanning = static_cast<bool>(scanState["scanning"]);
    if (scanning) {
      const float progress = static_cast<float>(scanState["progress"]);
      const int found = static_cast<int>(scanState["foundCount"]);
      const juce::String current = scanState["currentPlugin"].toString();
      const int pct = juce::roundToInt(progress * 100.0f);
      vst3Status_.setText("Scanning... " + juce::String(pct) + "% (" +
                          juce::String(found) + " found)" +
                          (current.isNotEmpty() ? " — " + current : ""));
    } else if (vst3Scanning_) {
      vst3Scanning_ = false;
      vst3ScanBtn_.setLabel("Scan");
      vst3ScanBtn_.setEnabled(!vst3CaptureRunning_);
      refreshVst3List();
    }
  }

  bool capturing = false;
  const auto captureState = services_.backend.getVst3ThumbnailCaptureBatchState();
  if (captureState.isObject()) {
    capturing = static_cast<bool>(captureState["running"]);
    if (capturing) {
      const int total = static_cast<int>(captureState["total"]);
      const int completed = static_cast<int>(captureState["completed"]);
      const int saved = static_cast<int>(captureState["captured"]);
      const int failed = static_cast<int>(captureState["failed"]);
      const juce::String current = captureState["currentPlugin"].toString();
      vst3CaptureStatus_.setText(
          "Capturing " + juce::String(completed + 1) + "/" + juce::String(total) +
          (current.isNotEmpty() ? " — " + current : "") +
          "  |  Saved " + juce::String(saved) +
          "  |  Failed " + juce::String(failed));
    } else if (vst3CaptureRunning_) {
      vst3CaptureRunning_ = false;
      vst3CaptureBtn_.setLabel("Capture Missing");
      vst3CaptureBtn_.setEnabled(true);
      vst3ScanBtn_.setEnabled(true);
      vst3AddFolderBtn_.setEnabled(true);
      vst3ClearCacheBtn_.setEnabled(true);
      const auto message = captureState["message"].toString();
      vst3CaptureStatus_.setText(message.isNotEmpty() ? message : "Thumbnail capture finished.");
      refreshVst3List();
      services_.chain.refresh();
    }
  }

  if (!scanning && !capturing)
    stopTimer();
}

}  // namespace t3k::ui
