// Modal browser for discovering, scanning, and loading local third-party VST3
// effect plugins into the standalone signal chain.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "services/Services.h"
#include "widgets/ModalLayer.h"

namespace t3k::ui {

class Vst3BrowserModal : public ModalLayer,
                         private juce::ListBoxModel,
                         private juce::TextEditor::Listener {
public:
  struct PluginRow {
    juce::String identifier;
    juce::String name;
    juce::String manufacturer;
    juce::String category;
    juce::String filePath;
  };

  Vst3BrowserModal(Backdrop backdrop, Services& services, bool isSwap);
  ~Vst3BrowserModal() override;

  std::function<void(const juce::String& identifier)> onSelectPlugin;
  std::function<void()> onDismiss;

  void resized() override;
  void paintOverChildren(juce::Graphics& g) override;
  bool keyPressed(const juce::KeyPress& key) override;

private:
  // ListBoxModel
  int getNumRows() override;
  void paintListBoxItem(int rowNumber, juce::Graphics& g, int width, int height,
                        bool rowIsSelected) override;
  void listBoxItemDoubleClicked(int row, const juce::MouseEvent&) override;
  void selectedRowsChanged(int lastRowSelected) override;

  void pollScanProgress();

  // TextEditor::Listener
  void textEditorTextChanged(juce::TextEditor&) override;

  void refreshPluginList();
  void applyFilter();
  void triggerScan();
  void addSearchFolder();
  void loadSelected();
  void updateStatusText();

  class Panel;
  class ScanTimer;

  Services& services_;
  bool isSwap_ = false;
  std::vector<PluginRow> allPlugins_;
  std::vector<PluginRow> filteredPlugins_;
  bool scanning_ = false;
  float scanProgress_ = 0.0f;
  juce::String scanCurrent_;
  juce::String scanError_;
  int scanFound_ = 0;
  int scanFailed_ = 0;

  std::unique_ptr<Panel> panel_;
  std::unique_ptr<ScanTimer> scanTimer_;
  juce::Label title_;
  juce::TextEditor search_;
  juce::TextButton scanBtn_;
  juce::TextButton folderBtn_;
  juce::ListBox list_;
  juce::Label status_;
  juce::TextButton loadBtn_;
  juce::TextButton closeBtn_;
  std::unique_ptr<juce::FileChooser> folderChooser_;
};

}  // namespace t3k::ui
