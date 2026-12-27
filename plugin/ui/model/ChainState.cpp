#include "ChainState.h"

#include "VarReader.h"

#include <algorithm>
#include <iterator>

namespace t3k::ui {

using namespace var_reader;

juce::String toString(ChainSide side) {
  switch (side) {
    case ChainSide::head: return "head";
    case ChainSide::right: return "right";
    case ChainSide::tail: return "tail";
    case ChainSide::parallel: return "parallel";
    case ChainSide::headRight: return "headRight";
    case ChainSide::tailRight: return "tailRight";
    case ChainSide::parallelRight: return "parallelRight";
    case ChainSide::left: break;
  }
  return "left";
}
ChainSide chainSideFromString(const juce::String& s) {
  for (const auto side : kChainSides)
    if (s == toString(side)) return side;
  return ChainSide::left;
}
juce::String laneName(ChainSide side, bool stereo) {
  switch (side) {
    case ChainSide::head: return "Left chain before split";
    case ChainSide::tail: return "Left chain after merge";
    case ChainSide::right: return "Right chain";
    case ChainSide::parallel: return "Left parallel path";
    case ChainSide::headRight: return "Right chain before split";
    case ChainSide::tailRight: return "Right chain after merge";
    case ChainSide::parallelRight: return "Right parallel path";
    case ChainSide::left: break;
  }
  return stereo ? "Left chain" : "Chain";
}

juce::String toString(InputMode mode) {
  switch (mode) {
    case InputMode::left: return "left";
    case InputMode::right: return "right";
    case InputMode::dualMono: return "dual";
    case InputMode::stereo: break;
  }
  return "stereo";
}
InputMode inputModeFromString(const juce::String& s) {
  if (s == "left") return InputMode::left;
  if (s == "right") return InputMode::right;
  if (s == "dual") return InputMode::dualMono;
  return InputMode::stereo;
}

IrImage irImageFromString(const juce::String& s) {
  if (s == "stereo") return IrImage::stereo;
  if (s == "mono-user") return IrImage::monoUser;
  if (s == "mono-file") return IrImage::monoFile;
  if (s == "mono-nam-after") return IrImage::monoNamAfter;
  if (s == "mono-stereo-chains") return IrImage::monoStereoChains;
  if (s == "mono-dual-mono") return IrImage::monoDualMono;
  if (s == "mono-output") return IrImage::monoOutput;
  return IrImage::none;
}

juce::String toString(EqBandType type) {
  switch (type) {
    case EqBandType::lowcut: return "lowcut";
    case EqBandType::lowshelf: return "lowshelf";
    case EqBandType::highshelf: return "highshelf";
    case EqBandType::highcut: return "highcut";
    case EqBandType::bell: break;
  }
  return "bell";
}
EqBandType eqBandTypeFromString(const juce::String& s) {
  if (s == "lowcut") return EqBandType::lowcut;
  if (s == "lowshelf") return EqBandType::lowshelf;
  if (s == "highshelf") return EqBandType::highshelf;
  if (s == "highcut") return EqBandType::highcut;
  return EqBandType::bell;
}

bool EqBand::isActive() const {
  if (type == EqBandType::lowcut || type == EqBandType::highcut)
    return true;
  return std::abs(gainDb) >= 0.05;
}

juce::var EqBand::toVar() const {
  auto* obj = new juce::DynamicObject();
  obj->setProperty("type", toString(type));
  obj->setProperty("freqHz", freqHz);
  obj->setProperty("gainDb", gainDb);
  obj->setProperty("q", q);
  return juce::var(obj);
}

std::vector<EqBandType> eqBandTypeOptions(int index) {
  if (index == 0) return {EqBandType::lowcut, EqBandType::lowshelf};
  if (index == kEqNumBands - 1) return {EqBandType::highshelf, EqBandType::highcut};
  return {EqBandType::bell};
}

bool BlockEqParams::isFlat() const {
  return std::none_of(bands.begin(), bands.end(), [](const EqBand& b) { return b.isActive(); });
}

int ToneSummary::catalogModelCount() const { return isNam() ? a2ModelsCount : modelsCount; }

namespace {

EqBand parseBand(const juce::var& v) {
  EqBand b;
  b.type = eqBandTypeFromString(str(v, "type", "bell"));
  b.freqHz = num(v, "freqHz", 1000);
  b.gainDb = num(v, "gainDb", 0);
  b.q = num(v, "q", 1);
  return b;
}

BlockParams parseParams(const juce::var& v) {
  BlockParams p;
  p.enabled = boolean(v, "enabled", true);
  p.normalize = boolean(v, "normalize", true);
  p.slimSize = num(v, "slimSize", 0);
  p.inputGain = num(v, "inputGain", 0.5);
  p.outputGain = num(v, "outputGain", 0.5);
  p.mix = num(v, "mix", 1);
  const auto& eq = v["eq"];
  p.eq.enabled = boolean(eq, "enabled", false);
  p.eq.pre = boolean(eq, "pre", false);
  p.eq.bands = list<EqBand>(eq, "bands", parseBand);
  return p;
}

ToneSummary parseTone(const juce::var& v) {
  ToneSummary t;
  t.id = integer(v, "id");
  t.title = str(v, "title");
  t.format = str(v, "format");
  t.gear = str(v, "gear");
  t.local = boolean(v, "local", false);
  if (const auto* images = v["images"].getArray(); images != nullptr && !images->isEmpty())
    t.image = images->getFirst().toString();
  t.localImage = str(v, "local_image");
  if (v["user"].isObject())
    t.user = ToneUserRef{str(v["user"], "username"), str(v["user"], "avatar_url")};
  t.publishedAt = str(v, "published_at");
  t.models = list<ToneModelRef>(v, "models", [](const juce::var& m) {
    return ToneModelRef{integer(m, "id"), str(m, "name"), str(m, "model_url"), str(m, "content_hash")};
  });
  t.modelsCount = integer(v, "models_count");
  t.a2ModelsCount = integer(v, "a2_models_count");
  t.downloadsCount = integer(v, "downloads_count");
  t.favoritesCount = integer(v, "favorites_count");
  t.isFavorite = optBool(v, "is_favorite");
  t.url = str(v, "url");
  return t;
}

ChainItem parseItem(const juce::var& v) {
  ChainItem item;
  item.blockId = str(v, "blockId").toStdString();
  item.isInsert = str(v, "kind", "insert") != "tone";
  if (item.isInsert)
    return item;
  item.tone = parseTone(v["tone"]);
  item.activeModelId = integer(v, "activeModelId");
  item.loaded = boolean(v, "loaded", false);
  item.loadFailed = boolean(v, "loadFailed", false);
  item.modelLoading = boolean(v, "modelLoading", false);
  item.irLong = boolean(v, "irLong", false);
  item.irImage = irImageFromString(str(v, "irImage"));
  item.inputLevelDbu = optNum(v, "inputLevelDbu");
  item.outputLevelDbu = optNum(v, "outputLevelDbu");
  item.vst3Identifier = str(v, "vst3Identifier");
  item.vst3Missing = boolean(v, "vst3Missing", false);
  item.vst3Error = str(v, "vst3Error");
  item.vst3EditorOpen = boolean(v, "vst3EditorOpen", false);
  item.vst3LatencySamples = integer(v, "vst3LatencySamples", 0);
  item.vst3HasEditor = boolean(v, "vst3HasEditor", false);
  item.params = parseParams(v["params"]);
  return item;
}

}  // namespace

bool ChainState::isUnchanged(const juce::var& response) {
  return boolean(response, "unchanged", false);
}

ChainState ChainState::parse(const juce::var& v) {
  ChainState s;
  s.revision = integer(v, "revision");
  s.canUndo = boolean(v, "canUndo");
  s.canRedo = boolean(v, "canRedo");
  s.canPasteBlock = boolean(v, "canPasteBlock");
  s.atDefault = boolean(v, "atDefault");
  s.auditionBlockId = str(v, "auditionBlockId").toStdString();
  if (v["preset"].isObject())
    s.preset = ActivePreset{str(v["preset"], "id"), str(v["preset"], "name")};
  s.stereoEnabled = boolean(v, "stereoEnabled");
  s.activeSide = chainSideFromString(str(v, "activeSide", "left"));
  s.stereoInput = boolean(v, "stereoInput");
  s.stereoOutput = boolean(v, "stereoOutput", true);
  s.standalone = boolean(v, "standalone");
  s.inputMode = inputModeFromString(str(v, "inputMode", "stereo"));
  s.dualMonoActive = boolean(v, "dualMonoActive");
  s.spreadPre = boolean(v, "spreadPre");
  s.stereoIrActive = boolean(v, "stereoIrActive");
  s.namSlimSizeDefault = num(v, "namSlimSizeDefault", 0);
  s.multiCore = boolean(v, "multiCore", true);
  s.sampleRate = num(v, "sampleRate", 48000);
  s.vst3HostingEnabled = boolean(v, "vst3HostingEnabled", false);
  s.chain = list<ChainItem>(v, "chain", parseItem);
  if (v["chainRight"].isArray())
    s.chainRight = list<ChainItem>(v, "chainRight", parseItem);
  if (v["branch"].isObject()) {
    s.branch = ChainBranch{};
    s.branch->home = "left";
    s.branch->splitBalance = static_cast<float>(num(v["branch"], "splitBalance", 0.5));
    s.branch->mergeBalance = static_cast<float>(num(v["branch"], "mergeBalance", 0.5));
    s.branch->phaseOffsetMs = static_cast<float>(num(v["branch"], "phaseOffsetMs", 0.0));
    s.branch->phaseInverted = boolean(v["branch"], "phaseInverted", false);
    s.branch->phaseAligned = boolean(v["branch"], "phaseAligned", false);
    s.chainHead = list<ChainItem>(v, "chainHead", parseItem);
    s.chainParallel = list<ChainItem>(v, "chainParallel", parseItem);
  }
  if (v["merge"].isObject()) {
    s.merge = ChainMerge{};
    s.merge->fromParallel = boolean(v["merge"], "fromParallel", false);
    s.merge->global = boolean(v["merge"], "global", false);
    s.merge->mono = boolean(v["merge"], "mono", false);
    s.merge->home = chainSideFromString(str(v["merge"], "home", "left"));
    s.chainTail = list<ChainItem>(v, "chainTail", parseItem);
  }
  if (v["branchRight"].isObject()) {
    s.branchRight = ChainBranch{};
    s.branchRight->home = "right";
    s.branchRight->splitBalance = static_cast<float>(num(v["branchRight"], "splitBalance", 0.5));
    s.branchRight->mergeBalance = static_cast<float>(num(v["branchRight"], "mergeBalance", 0.5));
    s.branchRight->phaseOffsetMs = static_cast<float>(num(v["branchRight"], "phaseOffsetMs", 0.0));
    s.branchRight->phaseInverted = boolean(v["branchRight"], "phaseInverted", false);
    s.branchRight->phaseAligned = boolean(v["branchRight"], "phaseAligned", false);
    s.chainHeadRight = list<ChainItem>(v, "chainHeadRight", parseItem);
    s.chainParallelRight = list<ChainItem>(v, "chainParallelRight", parseItem);
  }
  if (v["mergeRight"].isObject()) {
    s.mergeRight = ChainMerge{};
    s.mergeRight->fromParallel = boolean(v["mergeRight"], "fromParallel", false);
    s.chainTailRight = list<ChainItem>(v, "chainTailRight", parseItem);
  }
  return s;
}

const ChainItem* ChainState::findBlock(const std::string& blockId) const {
  for (const auto* block : toneBlocks())
    if (block->blockId == blockId)
      return block;
  return nullptr;
}

std::optional<ChainSide> ChainState::sideOf(const std::string& blockId) const {
  for (const auto side : kChainSides)
    for (const auto& item : lane(side))
      if (item.blockId == blockId) return side;
  return std::nullopt;
}

bool ChainState::live(ChainSide side) const {
  const bool rightMonoRoute = !stereoEnabled && activeSide == ChainSide::right &&
                              !branch.has_value() && branchRight.has_value();
  switch (side) {
    case ChainSide::head: return branch.has_value();
    case ChainSide::tail: return merge.has_value();
    case ChainSide::parallel: return branch.has_value();
    case ChainSide::headRight: return (stereoEnabled || rightMonoRoute) && branchRight.has_value();
    case ChainSide::tailRight: return (stereoEnabled || rightMonoRoute) && mergeRight.has_value();
    case ChainSide::parallelRight: return (stereoEnabled || rightMonoRoute) && branchRight.has_value();
    case ChainSide::right: return (stereoEnabled || rightMonoRoute) && chainRight.has_value();
    case ChainSide::left: return !rightMonoRoute;
  }
  return false;
}

bool ChainState::severalLanes() const {
  return std::count_if(std::begin(kChainSides), std::end(kChainSides), [this](ChainSide side) { return live(side); }) > 1;
}

namespace {
void appendTones(std::vector<const ChainItem*>& out, const std::vector<ChainItem>& lane) {
  for (const auto& item : lane)
    if (item.isTone()) out.push_back(&item);
}
}  // namespace

std::vector<const ChainItem*> ChainState::toneBlocks() const {
  std::vector<const ChainItem*> out;
  for (const auto side : kChainSides) appendTones(out, lane(side));
  return out;
}

std::vector<const ChainItem*> ChainState::pathBlocks(ChainSide chain) const {
  std::vector<const ChainItem*> out;
  const ChainSide home = routeHomeOf(chain);
  const bool right = home == ChainSide::right;
  const auto& branchState = right ? branchRight : branch;
  const auto& mergeState = right ? mergeRight : merge;
  if (branchState && (chain == home || chain == routeParallelSide(home)))
    appendTones(out, lane(routeHeadSide(home)));
  appendTones(out, lane(chain));
  if (mergeState && !mergeState->global &&
      (chain == home || chain == routeParallelSide(home)))
    appendTones(out, lane(routeTailSide(home)));
  if (merge && merge->global && (chain == ChainSide::left || chain == ChainSide::right))
    appendTones(out, lane(ChainSide::tail));
  return out;
}

const std::vector<ChainItem>& ChainState::lane(ChainSide side) const {
  static const std::vector<ChainItem> none;
  switch (side) {
    case ChainSide::head: return chainHead;
    case ChainSide::tail: return chainTail;
    case ChainSide::right: return chainRight ? *chainRight : none;
    case ChainSide::parallel: return chainParallel;
    case ChainSide::headRight: return chainHeadRight;
    case ChainSide::tailRight: return chainTailRight;
    case ChainSide::parallelRight: return chainParallelRight;
    case ChainSide::left: break;
  }
  return chain;
}

MeterLevels MeterLevels::parse(const juce::var& v) {
  MeterLevels m;
  auto pair = [](const juce::var& from, const char* key, float* out) {
    if (const auto* arr = from[key].getArray(); arr != nullptr && arr->size() >= 2) {
      out[0] = static_cast<float>(static_cast<double>((*arr)[0]));
      out[1] = static_cast<float>(static_cast<double>((*arr)[1]));
    }
  };
  pair(v, "input", m.input);
  pair(v, "output", m.output);
  if (auto* blocks = v["blocks"].getDynamicObject()) {
    for (const auto& prop : blocks->getProperties()) {
      Block b{prop.name.toString().toStdString(), static_cast<float>(num(prop.value, "in", -60)),
              static_cast<float>(num(prop.value, "out", -60))};
      b.outLR[0] = b.outLR[1] = b.out;  // a payload without the pair
      pair(prop.value, "outLR", b.outLR);
      m.blocks.push_back(std::move(b));
    }
  }
  m.cpu = static_cast<float>(num(v, "cpu", 0));
  m.correlation = static_cast<float>(num(v, "correlation", 1));
  return m;
}

TunerReading TunerReading::parse(const juce::var& v) {
  return {num(v, "frequency", 0), num(v, "confidence", 0), num(v, "level", -60)};
}

AutoMeasureResult AutoMeasureResult::parse(const juce::var& v) {
  AutoMeasureResult a;
  const auto state = str(v, "state", "idle");
  a.state = state == "listening" ? State::listening
            : state == "done"    ? State::done
            : state == "timeout" ? State::timeout
                                 : State::idle;
  a.matchedDb = optNum(v, "matchedDb");
  a.matchedMs = optNum(v, "matchedMs");
  a.polarityFlipped = boolean(v, "polarityFlipped", false);
  a.progress = num(v, "progress", 0);
  return a;
}

std::vector<PresetInfo> parsePresetList(const juce::var& v) {
  return list<PresetInfo>(v, "presets", [](const juce::var& p) {
    return PresetInfo{str(p, "id"), str(p, "name"), boolean(p, "factory", false)};
  });
}

}  // namespace t3k::ui
