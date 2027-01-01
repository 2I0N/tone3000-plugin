#include "Processor.h"
#include <algorithm>
#include <cmath>

// ####################
// CHAIN MANAGEMENT
// ####################

bool TONE3000Processor::laneLive(ChainSide side) const {
  switch (side) {
    case ChainSide::Head:
    case ChainSide::Parallel: return chainBranch.active;
    case ChainSide::Tail: return chainMerge.active;
    case ChainSide::HeadRight:
    case ChainSide::ParallelRight: return chainBranchRight.active;
    case ChainSide::TailRight: return chainMergeRight.active;
    case ChainSide::Right:
      return stereoEnabled.load() || chainBranchRight.active || chainMergeRight.active;
    case ChainSide::Left: return true;
  }
  return false;
}

ChainSide TONE3000Processor::activeEditSide() const {
  // Mono mode runs one graph. Prefer a Right-origin route only when it is
  // the sole active split; when both stereo routes existed before the mode
  // change, Left is the deterministic mono fallback used by the audio path.
  if (!stereoEnabled.load())
    return chainBranchRight.active && !chainBranch.active ? ChainSide::Right
                                                           : ChainSide::Left;
  if (laneLive(pendingAddSide))
    return pendingAddSide;
  return ChainSide::Left;
}

// The lane loadTone inserts into: the one the UI armed before launching the
// Select flow.
std::vector<std::unique_ptr<ChainBlock>>& TONE3000Processor::activeChain() {
  return lane(activeEditSide());
}

TONE3000Processor::Lane* TONE3000Processor::editableLane(const juce::String& side) {
  const ChainSide named = chainSideFromName(side).value_or(ChainSide::Left);
  return laneLive(named) ? &lane(named) : nullptr;
}

// Find a block by id across all lanes (ids are globally unique).
ChainBlock* TONE3000Processor::findBlockById(const std::string& blockId) {
  for (auto& l : lanes)
    for (auto& b : l)
      if (b && b->id == blockId)
        return b.get();
  return nullptr;
}

namespace {

bool isInsertBlock(const std::unique_ptr<ChainBlock>& b) {
  return b != nullptr && b->type == ChainBlockType::INSERT;
}

std::unique_ptr<ChainBlock> makeInsertBlock() {
  return std::make_unique<ChainBlock>(juce::Uuid().toString().toStdString(), ChainBlockType::INSERT);
}

// Index of the slot `blockId` in `l` (a tone block or an insert), or -1.
int slotIndexIn(const std::vector<std::unique_ptr<ChainBlock>>& l, const std::string& blockId) {
  for (int i = 0; i < static_cast<int>(l.size()); ++i)
    if (l[static_cast<size_t>(i)] != nullptr && l[static_cast<size_t>(i)]->id == blockId)
      return i;
  return -1;
}

}  // namespace

// See the declaration for the invariant. Pure bookkeeping: no revision bump,
// no history entry of its own.
void TONE3000Processor::normalizeLaneInserts(Lane& l, int slotsBefore) {
  int inserts = static_cast<int>(std::count_if(l.begin(), l.end(), isInsertBlock));
  const int tones = static_cast<int>(l.size()) - inserts;
  const int required = std::max(kMinLaneSlots - slotsBefore - tones, 1);

  // Trim overshoot back-to-front so slots the user positioned stay put.
  for (int i = static_cast<int>(l.size()) - 1; i >= 0 && inserts > required; --i) {
    if (isInsertBlock(l[static_cast<size_t>(i)])) {
      l.erase(l.begin() + i);
      --inserts;
    }
  }

  while (inserts < required) {
    l.push_back(makeInsertBlock());
    ++inserts;
  }
}

// Everything loadTone/swapTone need from a raw tone JSON string.
struct TONE3000Processor::ParsedTone {
  bool valid = false;
  int toneId = 0;
  int firstModelId = 0;
  juce::String modelUrl;
  juce::String modelName;
  ChainBlockType type = ChainBlockType::NAM;
  // Parsed tone with its models pruned to just the one being loaded; native
  // only ever stores the active model; the catalog stays on the API and the
  // UI pages it in for the picker.
  juce::var toneVar;
  juce::String toneJson;  // `toneVar` re-serialized (what the block persists)
};

namespace {

// The engine type a tone requires, from its parsed JSON (`format`, with the
// legacy `platform` fallback). While a tone swap is in flight the block's own
// `type` still describes the *old* engine (which keeps processing until the
// new model is applied), so loads must key off the tone, not the block.
ChainBlockType toneEngineType(const juce::var& toneVar, ChainBlockType fallback) {
  auto* obj = toneVar.getDynamicObject();
  if (obj == nullptr)
    return fallback;
  juce::String format = obj->getProperty("format").toString().toLowerCase();
  if (format.isEmpty())
    format = obj->getProperty("platform").toString().toLowerCase();
  if (format.isEmpty())
    return fallback;
  return format == "nam" ? ChainBlockType::NAM : ChainBlockType::IR;
}

}  // namespace

TONE3000Processor::ParsedTone TONE3000Processor::parseToneForLoading(
    const juce::String& toneJsonString) {
  ParsedTone out;

  juce::var toneVar = juce::JSON::parse(toneJsonString);
  juce::DynamicObject* toneObj = toneVar.getDynamicObject();
  if (toneObj == nullptr) {
    DBG("Tone JSON is not a valid object");
    return out;
  }

  out.toneId = toneObj->getProperty("id");
  // The API renamed `platform` to `format`; fall back to `platform` for tone
  // JSON persisted by older builds.
  juce::String format = toneObj->getProperty("format").toString().toLowerCase();
  if (format.isEmpty())
    format = toneObj->getProperty("platform").toString().toLowerCase();
  juce::var modelsVar = toneObj->getProperty("models");

  if (!modelsVar.isArray() || modelsVar.getArray()->size() == 0) {
    DBG("Tone has no models");
    return out;
  }

  juce::DynamicObject* firstModel = modelsVar.getArray()->getReference(0).getDynamicObject();
  if (firstModel == nullptr) {
    DBG("First model is not a valid object");
    return out;
  }

  out.firstModelId = firstModel->getProperty("id");
  out.modelUrl = firstModel->getProperty("model_url").toString();
  out.modelName = firstModel->getProperty("name").toString();
  out.type = (format == "nam") ? ChainBlockType::NAM : ChainBlockType::IR;

  // Store only the model being loaded; native persists just the active
  // model; the catalog stays on the API. Local tones are the exception:
  // their model list *is* the dropped files (no API to page the others back
  // in from), so it stays whole.
  if (!static_cast<bool>(toneObj->getProperty("local"))) {
    juce::Array<juce::var> prunedModels;
    prunedModels.add(modelsVar.getArray()->getReference(0));
    toneObj->setProperty("models", prunedModels);
  }

  out.toneVar = toneVar;
  out.toneJson = juce::JSON::toString(toneVar);
  out.valid = true;
  return out;
}

juce::var TONE3000Processor::makeToneSummary(const juce::var& toneVar) {
  auto* tone = toneVar.getDynamicObject();
  if (tone == nullptr)
    return {};

  juce::DynamicObject::Ptr out = new juce::DynamicObject();
  out->setProperty("id", tone->getProperty("id"));
  out->setProperty("title", tone->getProperty("title"));
  // Older persisted tone JSON used `platform` instead of `format`.
  juce::var format = tone->getProperty("format");
  if (format.toString().isEmpty())
    format = tone->getProperty("platform");
  out->setProperty("format", format);
  out->setProperty("gear", tone->getProperty("gear"));

  // Drop-loaded local file(s) (see loadLocalTone): no catalog metadata
  // exists, so the UI trims its catalog chrome (share, counts) and feeds the
  // model picker from the summary's model list instead of the API.
  const bool local = static_cast<bool>(tone->getProperty("local"));
  if (local)
    out->setProperty("local", true);

  // Catalog totals for the model picker's "n/N" and the folder stat (only
  // the active model is stored, so the UI can't count the catalog itself).
  // NAM uses the v2-architecture total; IR and other formats use models_count.
  out->setProperty("models_count", tone->getProperty("models_count"));
  out->setProperty("a2_models_count", tone->getProperty("a2_models_count"));
  // Tone-info stats row: downloads, bookmarks, models (same order as the
  // TONE3000 tone card).
  out->setProperty("downloads_count", tone->getProperty("downloads_count"));
  out->setProperty("favorites_count", tone->getProperty("favorites_count"));
  // Signed-in /tones/{id} sync: whether this user has favorited the tone.
  // Omitted when the stored payload predates the field (signed-out loads,
  // older chains) so the UI treats it as unknown rather than false.
  if (tone->hasProperty("is_favorite"))
    out->setProperty("is_favorite", tone->getProperty("is_favorite"));

  // Canonical public page URL (title slug + id); the UI's share action
  // copies it. Skipped when absent (very old stored tone JSON) so the UI
  // never sees a null; it falls back to the plain /tones/{id} path.
  const juce::String url = tone->getProperty("url").toString();
  if (url.isNotEmpty())
    out->setProperty("url", url);

  // Publish time for the creator line's relative timestamp. Omitted when
  // absent (older stored tones) so the UI skips the "· 3d" suffix.
  const juce::String publishedAt = tone->getProperty("published_at").toString();
  if (publishedAt.isNotEmpty())
    out->setProperty("published_at", publishedAt);

  // Only the first image is ever rendered (block artwork).
  juce::Array<juce::var> images;
  if (auto* imgs = tone->getProperty("images").getArray(); imgs != nullptr && !imgs->isEmpty())
    images.add(imgs->getReference(0));
  out->setProperty("images", images);

  // A local folder's own artwork, re-rooted into this machine's stash.
  if (const juce::File artwork = localArtworkFile(tone->getProperty("local_image").toString());
      artwork != juce::File())
    out->setProperty("local_image", juce::URL(artwork).toString(false));

  if (auto* user = tone->getProperty("user").getDynamicObject()) {
    juce::DynamicObject::Ptr u = new juce::DynamicObject();
    u->setProperty("username", user->getProperty("username"));
    u->setProperty("avatar_url", user->getProperty("avatar_url"));
    out->setProperty("user", juce::var(u.get()));
  }

  // Catalog tones store only the active model (see parseToneForLoading /
  // switchModel); the picker pages the full catalog from the API
  // client-side. Local tones store all their models, and the switch call
  // needs each one's stash URL (there is no catalog to fetch it from), so
  // for them model_url ships in the summary too, along with the content hash
  // the UI finds the file's TONE3000 model by.
  juce::Array<juce::var> models;
  if (auto* modelsArr = tone->getProperty("models").getArray()) {
    for (const auto& m : *modelsArr) {
      if (auto* model = m.getDynamicObject()) {
        juce::DynamicObject::Ptr slim = new juce::DynamicObject();
        slim->setProperty("id", model->getProperty("id"));
        slim->setProperty("name", model->getProperty("name"));
        if (local) {
          slim->setProperty("model_url", model->getProperty("model_url"));
          if (model->hasProperty("content_hash"))
            slim->setProperty("content_hash", model->getProperty("content_hash"));
        }
        models.add(juce::var(slim.get()));
      }
    }
  }
  out->setProperty("models", models);

  return out.get();
}

void TONE3000Processor::setToneOnBlock(ChainBlock& block, int toneId, const juce::String& toneJson,
                                       const juce::var& parsedTone) {
  block.toneId = toneId;
  block.toneJson = toneJson;
  block.toneVar = parsedTone;
  block.toneSummary = makeToneSummary(parsedTone);
}

void TONE3000Processor::queueToneLoad(const std::string& blockId, int modelId,
                                      const juce::String& modelUrl,
                                      const juce::String& modelName, ChainBlockType type) {
  struct LoadToneJob : public juce::ThreadPoolJob {
    TONE3000Processor& processor;
    std::string blockId;
    int modelId;
    juce::String modelUrl;
    juce::String modelName;
    ChainBlockType type;

    LoadToneJob(TONE3000Processor& p, const std::string& bid, int mid, const juce::String& url,
                const juce::String& name, ChainBlockType t)
        : ThreadPoolJob("Load Tone"), processor(p), blockId(bid), modelId(mid), modelUrl(url),
          modelName(name), type(t) {}

    JobStatus runJob() override {
      processor.loadToneInBackground(blockId, modelId, modelUrl, modelName, type);
      return jobHasFinished;
    }
  };

  loadingThreadPool.addJob(new LoadToneJob(*this, blockId, modelId, modelUrl, modelName, type),
                           true);
}

// Point `block` at another tone in place: same block id (chain position
// preserved), same user params (enabled/gains/mix). The old engines (and the
// block type they belong to) stay live and keep processing until the new
// model is spliced in by applyPreparedModelToChainBlock (which also stamps
// the new type); `modelLoading` drives the UI's loading state meanwhile.
// The caller queues the load.
void TONE3000Processor::retoneBlock(ChainBlock& block, const ParsedTone& parsed) {
  setToneOnBlock(block, parsed.toneId, parsed.toneJson, parsed.toneVar);
  block.activeModelId = parsed.firstModelId;
  block.modelLoading = true;
  block.loadFailed = false;
  block.modelCache.clear();
}

// A tone block for `parsed`, not yet in a lane and not yet loading its
// model: what loadTone and an audition of an insert slot both land.
std::unique_ptr<ChainBlock> TONE3000Processor::makeToneBlock(const ParsedTone& parsed) {
  // Collision-proof block id (short random ids can collide across
  // long-lived sessions and undo snapshots).
  auto block = std::make_unique<ChainBlock>(juce::Uuid().toString().toStdString(), parsed.type);
  setToneOnBlock(*block, parsed.toneId, parsed.toneJson, parsed.toneVar);
  block->activeModelId = parsed.firstModelId;
  // Fresh blocks load at the machine-wide default A2 size; from here on the
  // size is the block's own (setBlockSlimSize, presets, undo).
  block->namSlimSize = namSlimSizeDefault.load();
  block->loaded = false;
  block->modelLoading = true;
  // The only tone-block creation path that doesn't go through
  // applyBlockSettings, so the block's EQ/analyzer meet the chain rate here.
  // An oversampling change while the model is still loading is covered too:
  // prepareChain walks every block in the lane, loading or not.
  prepareBlockForChainRate(*block);
  // The right default mix depends on the model itself (long IR = half wet),
  // which is only known after download; the first successful apply sets it
  // (see applyPreparedModelToChainBlock).
  block->applyDefaultMixOnLoad = true;
  return block;
}

ChainBlock& TONE3000Processor::placeToneBlock(std::unique_ptr<ChainBlock> block,
                                              const std::string& targetInsertId,
                                              std::unique_ptr<ChainBlock>* displaced) {
  ChainBlock& placed = *block;

  // Resolve the slot the tone lands in: the insert the user clicked (looked
  // up across all lanes; ids are globally unique), or the active lane's
  // first insert when the id is stale/absent (chain edited mid-flow, or an
  // older UI that doesn't send one).
  Lane* targetLane = nullptr;
  Lane::iterator slot;
  if (!targetInsertId.empty()) {
    for (auto& l : lanes) {
      auto it = std::find_if(l.begin(), l.end(), [&](const std::unique_ptr<ChainBlock>& b) {
        return isInsertBlock(b) && b->id == targetInsertId;
      });
      if (it != l.end()) {
        targetLane = &l;
        slot = it;
        break;
      }
    }
  }
  if (targetLane == nullptr) {
    targetLane = &activeChain();
    slot = std::find_if(targetLane->begin(), targetLane->end(), isInsertBlock);
  }

  // The tone takes the slot's position; the consumed insert dies here unless
  // the caller keeps it (it has no engines, so destroying it under the lock
  // is fine). Alignment then re-pads the lane, which appends a fresh
  // trailing insert once every minimum slot holds a tone.
  if (slot != targetLane->end()) {
    std::swap(*slot, block);
    if (displaced != nullptr)
      *displaced = std::move(block);
  } else {
    targetLane->push_back(std::move(block));
  }
  alignLaneLengths();
  return placed;
}

std::string TONE3000Processor::loadTone(const juce::String& toneJsonString,
                                        const std::string& targetInsertId) {
  juce::ScopedLock lock(chainMutex);

  const ParsedTone parsed = parseToneForLoading(toneJsonString);
  if (!parsed.valid)
    return "";

  pushChainHistory();

  const std::string blockId =
      placeToneBlock(makeToneBlock(parsed), targetInsertId).id;
  DBG("Created tone block: " << parsed.toneId << " (block: " << blockId << ")");
  DBG("Queueing first model for background loading: " << parsed.modelName);

  bumpChainRevision();
  queueToneLoad(blockId, parsed.firstModelId, parsed.modelUrl, parsed.modelName, parsed.type);

  return blockId;
}

std::string TONE3000Processor::landToneBlock(std::unique_ptr<ChainBlock> block,
                                             const juce::String& side, int index) {
  const std::string newId = block->id;
  Lane& target = *editableLane(side);  // callers checked it is live
  index = juce::jlimit(0, static_cast<int>(target.size()), index);
  if (index < static_cast<int>(target.size()) && isInsertBlock(target[static_cast<size_t>(index)]))
    target[static_cast<size_t>(index)] = std::move(block);  // paste fills the empty tile
  else
    target.insert(target.begin() + index, std::move(block));
  alignLaneLengths();

  bumpChainRevision();
  queueActiveModelLoad(*findBlockById(newId));
  return newId;
}

std::string TONE3000Processor::duplicateChainBlock(const std::string& sourceBlockId,
                                                   const juce::String& side, int index) {
  // Structural like reorder/move (a whole new block splices into the running
  // chain), so mute-splice instead of relying on one block's wet fade.
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);

  const ChainBlock* source = findBlockById(sourceBlockId);
  if (source == nullptr || source->type == ChainBlockType::INSERT) {
    DBG("duplicateChainBlock: source not a tone block: " << sourceBlockId);
    return "";
  }
  if (editableLane(side) == nullptr) {
    DBG("duplicateChainBlock: the " << side << " lane is not live");
    return "";
  }

  pushChainHistory();

  // The settings ride the same per-block tree the undo/state paths use, so
  // "everything the block remembers" stays defined in exactly one place
  // (serializeBlockSettings/applyBlockSettings: gains, mix, enabled,
  // normalize, A2 size, EQ). Tone identity and model bytes are copied
  // directly: the clone re-loads its model cache-first, so it comes up
  // without a network round trip and sounds identical the moment the engine
  // lands.
  const std::string newId = juce::Uuid().toString().toStdString();
  auto clone = std::make_unique<ChainBlock>(newId, source->type);
  applyBlockSettings(*clone, serializeBlockSettings(*source));
  setToneOnBlock(*clone, source->toneId, source->toneJson, source->toneVar);
  clone->activeModelId = source->activeModelId;
  clone->modelCache = source->modelCache;
  clone->loaded = false;
  clone->modelLoading = true;
  clone->applyDefaultMixOnLoad = false;  // the copied mix is a setting, not a default

  landToneBlock(std::move(clone), side, index);
  DBG("Duplicated block " << sourceBlockId << " -> " << newId << " (" << side << " @ " << index
                          << ")");
  return newId;
}

bool TONE3000Processor::copyChainBlock(const std::string& blockId) {
  juce::ScopedLock lock(chainMutex);

  const ChainBlock* source = findBlockById(blockId);
  if (source == nullptr || source->type == ChainBlockType::INSERT) {
    DBG("copyChainBlock: source not a tone block: " << blockId);
    return false;
  }

  // A self-contained snapshot, not a reference: the same per-block tree the
  // undo/preset paths persist, plus the in-memory model bytes so a later
  // paste comes up offline. Copying never touches the chain, so no history
  // entry; the revision bump only publishes `canPasteBlock` to the UI.
  blockClipboardSettings = serializeBlockSettings(*source);
  blockClipboardModelCache = source->modelCache;

  bumpChainRevision();
  DBG("Copied block " << blockId << " to the block clipboard");
  return true;
}

std::string TONE3000Processor::pasteChainBlock(const juce::String& side, int index) {
  // Structural like duplicate: a whole new block lands in the running chain.
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);

  if (!blockClipboardSettings.isValid()) {
    DBG("pasteChainBlock: clipboard is empty");
    return "";
  }
  if (editableLane(side) == nullptr) {
    DBG("pasteChainBlock: the " << side << " lane is not live");
    return "";
  }

  pushChainHistory();

  // Rebuild from the snapshot the way undo/preset restores do (fresh id: the
  // copied block may still be in the chain, and ids are globally unique).
  // The tone JSON is re-parsed rather than shared so nothing in the live
  // chain can mutate the clipboard behind our back (see switchModel, which
  // edits a block's toneVar in place).
  const std::string newId = juce::Uuid().toString().toStdString();
  const ChainBlockType type =
      chainBlockTypeFromString(blockClipboardSettings.getProperty("type").toString());
  auto block = std::make_unique<ChainBlock>(newId, type);
  applyBlockSettings(*block, blockClipboardSettings);
  const juce::String toneJson = blockClipboardSettings.getProperty("toneJson").toString();
  setToneOnBlock(*block, blockClipboardSettings.getProperty("toneId", 0), toneJson,
                 juce::JSON::parse(toneJson));
  block->activeModelId = blockClipboardSettings.getProperty("activeModelId", 0);
  block->modelCache = blockClipboardModelCache;
  block->loaded = false;
  block->modelLoading = true;
  block->applyDefaultMixOnLoad = false;  // the copied mix is a setting, not a default

  landToneBlock(std::move(block), side, index);
  DBG("Pasted clipboard block -> " << newId << " (" << side << " @ " << index << ")");
  return newId;
}

bool TONE3000Processor::swapTone(const std::string& blockId, const juce::String& toneJsonString) {
  juce::ScopedLock lock(chainMutex);

  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type == ChainBlockType::INSERT) {
    DBG("swapTone: block not found or is insert block: " << blockId);
    return false;
  }

  const ParsedTone parsed = parseToneForLoading(toneJsonString);
  if (!parsed.valid)
    return false;

  pushChainHistory();

  retoneBlock(*block, parsed);
  DBG("Swapped tone on block " << blockId << " -> tone " << parsed.toneId);

  bumpChainRevision();
  queueToneLoad(blockId, parsed.firstModelId, parsed.modelUrl, parsed.modelName, parsed.type);

  return true;
}

// #############################
// AUDITION
// #############################
//
// An audition is an ordinary tone block in a lane, so the audio path, the
// background loader, latency and the tail length treat it like any other;
// what sets it apart is that `audition` remembers what the chain holds at
// its position, and every snapshot stores that instead (committedBlock).
// See beginAudition in Processor.h for the contract.

const ChainBlock* TONE3000Processor::committedBlock(const ChainBlock& live) const {
  return audition && audition->blockId == live.id ? audition->committed.get() : &live;
}

std::unique_ptr<ChainBlock> TONE3000Processor::detachCommittedTone(ChainBlock& block) {
  auto committed = std::make_unique<ChainBlock>(block.id, block.type);
  applyBlockSettings(*committed, serializeBlockSettings(block));  // params and EQ
  setToneOnBlock(*committed, block.toneId, block.toneJson, block.toneVar);
  committed->activeModelId = block.activeModelId;
  // The bytes go along: they are what a save embeds meanwhile, and what the
  // tone reloads from if the audition is cancelled.
  committed->modelCache = std::move(block.modelCache);
  block.modelCache.clear();
  return committed;
}

bool TONE3000Processor::beginAudition(const juce::String& toneJsonString,
                                      const std::string& targetId) {
  juce::ScopedLock lock(chainMutex);

  const ParsedTone parsed = parseToneForLoading(toneJsonString);
  if (!parsed.valid)
    return false;

  ChainBlock* block = audition ? findBlockById(audition->blockId) : nullptr;
  if (block != nullptr) {
    // Already auditioning: the next tone takes over the same block.
    retoneBlock(*block, parsed);
  } else if (ChainBlock* target = findBlockById(targetId);
             target != nullptr && target->type != ChainBlockType::INSERT) {
    audition = Audition{target->id, detachCommittedTone(*target)};
    retoneBlock(*target, parsed);
    block = target;
  } else {
    std::unique_ptr<ChainBlock> slot;
    block = &placeToneBlock(makeToneBlock(parsed), targetId, &slot);
    audition = Audition{block->id, std::move(slot)};
  }

  bumpChainRevision();
  queueToneLoad(block->id, parsed.firstModelId, parsed.modelUrl, parsed.modelName, parsed.type);
  return true;
}

bool TONE3000Processor::commitAudition() {
  juce::ScopedLock lock(chainMutex);
  if (!audition)
    return false;
  if (findBlockById(audition->blockId) == nullptr) {
    audition.reset();
    return false;
  }
  // Snapshots still describe the chain from before the audition, which is
  // exactly the undo step choosing this tone should leave behind.
  pushChainHistory();
  audition.reset();
  bumpChainRevision();
  return true;
}

bool TONE3000Processor::cancelAudition() {
  std::string blockId;
  bool inPlace = false;
  {
    juce::ScopedLock lock(chainMutex);
    if (!audition)
      return false;
    blockId = audition->blockId;
    inPlace = audition->committed != nullptr &&
              audition->committed->type != ChainBlockType::INSERT;
  }

  // Leaving a slot is a removal: glide the block to bypass before it goes
  // (see removeChainBlock). In place, the returning model hands over engine
  // to engine in the loader instead.
  if (!inPlace)
    requestSwapFadeAndWait(blockId);

  std::unique_ptr<ChainBlock> retired;  // destroyed after the lock (engine teardown)
  {
    juce::ScopedLock lock(chainMutex);
    if (!audition || audition->blockId != blockId)
      return false;  // a restore ended it meanwhile
    Audition ended = std::move(*audition);
    audition.reset();
    bumpChainRevision();

    if (inPlace) {
      ChainBlock* block = findBlockById(blockId);
      if (block == nullptr)
        return false;
      ChainBlock& own = *ended.committed;
      setToneOnBlock(*block, own.toneId, own.toneJson, own.toneVar);
      block->activeModelId = own.activeModelId;
      block->modelCache = std::move(own.modelCache);
      block->loadFailed = false;
      block->modelLoading = true;
      queueActiveModelLoad(*block);  // cache-first: the bytes came back with it
      return true;
    }

    for (auto& l : lanes) {
      auto it = std::find_if(l.begin(), l.end(), [&blockId](const std::unique_ptr<ChainBlock>& b) {
        return b->id == blockId;
      });
      if (it == l.end())
        continue;
      retired = std::move(*it);
      if (ended.committed != nullptr)
        *it = std::move(ended.committed);  // the slot is back, under its own id
      else
        l.erase(it);
      alignLaneLengths();
      refreshIrTailLength();
      break;
    }
  }
  return retired != nullptr;
}

bool TONE3000Processor::refreshToneMetadata(const juce::String& toneJsonString) {
  const juce::var freshVar = juce::JSON::parse(toneJsonString);
  juce::DynamicObject* fresh = freshVar.getDynamicObject();
  if (fresh == nullptr)
    return false;
  const int toneId = fresh->getProperty("id");
  if (toneId == 0)
    return false;

  juce::ScopedLock lock(chainMutex);

  bool changed = false;
  for (auto& l : lanes) {
    for (auto& block : l) {
      if (block->type == ChainBlockType::INSERT || block->toneId != toneId)
        continue;
      // Local tones have no catalog behind them; a same-id API tone is a
      // different thing entirely and must never overwrite one.
      if (static_cast<bool>(block->toneVar["local"]))
        continue;

      // Fresh payload wholesale, except the stored models array: native
      // persists only the active model, and queueActiveModelLoad / retry /
      // switchModel resolve the download URL from that entry. The API
      // payload's models list has no such guarantee.
      juce::var mergedVar = freshVar.clone();
      mergedVar.getDynamicObject()->setProperty("models", block->toneVar["models"]);
      const juce::String mergedJson = juce::JSON::toString(mergedVar);
      if (mergedJson == block->toneJson)
        continue;

      setToneOnBlock(*block, toneId, mergedJson, mergedVar);
      changed = true;
    }
  }

  if (changed) {
    DBG("Refreshed metadata for tone " << toneId);
    bumpChainRevision();
  }
  return changed;
}

bool TONE3000Processor::switchModel(const std::string& blockId, int modelId,
                                    const juce::var& modelData) {
  juce::ScopedLock lock(chainMutex);

  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr) {
    DBG("Block not found: " << blockId);
    return false;
  }

  if (!block->toneVar.isObject()) {
    DBG("Block has no parsed tone metadata");
    return false;
  }

  // Native only stores the *active* model (the catalog lives on the API and
  // the UI pages it in), so the switch always carries the full model object.
  juce::DynamicObject* model = modelData.getDynamicObject();
  if (model == nullptr || static_cast<int>(model->getProperty("id")) != modelId ||
      model->getProperty("model_url").toString().isEmpty()) {
    DBG("switchModel: missing or invalid model data for ID: " << modelId);
    return false;
  }

  const juce::String modelUrl = model->getProperty("model_url").toString();
  const juce::String modelName = model->getProperty("name").toString();

  DBG("Queueing model switch: " << modelName << " (ID: " << modelId << ")");

  pushChainHistory();

  // The new model becomes the tone's sole stored model. Local tones keep
  // their full model list instead (the picked model is already in it; see
  // parseToneForLoading), so only the active id moves.
  if (!static_cast<bool>(block->toneVar["local"])) {
    juce::Array<juce::var> models;
    models.add(modelData);
    block->toneVar.getDynamicObject()->setProperty("models", models);
    block->toneJson = juce::JSON::toString(block->toneVar);
    block->toneSummary = makeToneSummary(block->toneVar);
  }

  // The previous engine keeps processing (loaded stays true) while the new
  // model downloads/prepares; the swap itself is spliced in with a fade.
  block->activeModelId = modelId;
  block->modelLoading = true;
  block->loadFailed = false;
  bumpChainRevision();

  struct SwitchModelJob : public juce::ThreadPoolJob {
    TONE3000Processor& processor;
    std::string blockId;
    int modelId;
    juce::String modelUrl;
    juce::String modelName;

    SwitchModelJob(TONE3000Processor& p, const std::string& bid, int mid,
                  const juce::String& url, const juce::String& name)
        : ThreadPoolJob("Switch Model"), processor(p), blockId(bid), modelId(mid), modelUrl(url),
          modelName(name) {}

    JobStatus runJob() override {
      processor.switchModelInBackground(blockId, modelId, modelUrl, modelName);
      return jobHasFinished;
    }
  };

  loadingThreadPool.addJob(new SwitchModelJob(*this, blockId, modelId, modelUrl, modelName), true);

  return true;
}

bool TONE3000Processor::removeChainBlock(const std::string& blockId) {
  // Removal is bypass, so glide the block's wet mix to bypass first; then
  // detaching it is inaudible. Bounded wait (~one fade; skipped when audio
  // is stopped), on the message thread, imperceptible for a click gesture.
  requestSwapFadeAndWait(blockId);

  // Detached under the lock, destroyed after releasing it: engine teardown
  // (NAM graph, convolution state) is heavy and the audio thread may be
  // waiting on chainMutex.
  std::unique_ptr<ChainBlock> removed;
  {
    juce::ScopedLock lock(chainMutex);

    for (auto& chain : lanes) {
      auto it = std::find_if(
          chain.begin(), chain.end(),
          [&blockId](const std::unique_ptr<ChainBlock>& block) { return block->id == blockId; });
      if (it != chain.end()) {
        if (isInsertBlock(*it)) {
          DBG("Cannot remove insert block");
          return false;
        }
        pushChainHistory();
        removed = std::move(*it);
        chain.erase(it);
        // Dropping below the baseline grows the row back to it (at the end).
        alignLaneLengths();
        refreshIrTailLength();  // a long-tailed IR may just have left the chain
        bumpChainRevision();
        break;
      }
    }
  }

  if (removed == nullptr) {
    DBG("Failed to remove chain block: " << blockId << " (not found)");
    return false;
  }

  closeAndReleaseVst3Block(std::move(removed));
  {
    juce::ScopedLock lock(chainMutex);
    refreshVst3LatencyCompensation();
  }
  updateLatency();

  DBG("Removed chain block: " << blockId);
  return true;
}

bool TONE3000Processor::reorderChainBlocks(const std::vector<std::string>& newOrder) {
  // Reordering nonlinear blocks changes the chain's waveform discontinuously
  // (no single block to fade), so mute-splice: glide the chain output to
  // silence, apply, glide back (~25 ms each way; see ChainEditFade).
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);

  // The lane is inferred from the ids themselves: the order must be a
  // permutation of exactly one lane. (Block ids are unique across lanes.)
  auto isPermutationOf = [](const std::vector<std::unique_ptr<ChainBlock>>& chain,
                            const std::vector<std::string>& order) {
    if (order.empty() || order.size() != chain.size())
      return false;
    std::vector<std::string> chainIds, orderIds = order;
    for (const auto& block : chain)
      chainIds.push_back(block->id);
    std::sort(chainIds.begin(), chainIds.end());
    std::sort(orderIds.begin(), orderIds.end());
    return chainIds == orderIds;
  };

  std::vector<std::unique_ptr<ChainBlock>>* target = nullptr;
  for (auto& l : lanes)
    if (isPermutationOf(l, newOrder)) {
      target = &l;
      break;
    }

  if (target == nullptr) {
    DBG("Failed to reorder chain blocks: order is not a permutation of a lane");
    return false;
  }
  auto& chain = *target;

  pushChainHistory();

  std::vector<std::unique_ptr<ChainBlock>> reorderedBlocks;
  reorderedBlocks.reserve(chain.size());
  std::vector<std::unique_ptr<ChainBlock>> originalBlocks = std::move(chain);

  for (const std::string& blockId : newOrder) {
    auto it = std::find_if(
        originalBlocks.begin(), originalBlocks.end(),
        [&blockId](const std::unique_ptr<ChainBlock>& block) {
          return block && block->id == blockId;
        });
    reorderedBlocks.push_back(std::move(*it));
  }

  chain = std::move(reorderedBlocks);
  alignLaneLengths();
  bumpChainRevision();
  DBG("Successfully reordered chain blocks (including insert block)");
  return true;
}

bool TONE3000Processor::moveBlockToChain(const std::string& blockId, const juce::String& side,
                                         int index) {
  // Cross-lane moves change two lanes at once; mute-splice like reorder.
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);

  Lane* const target = editableLane(side);
  if (target == nullptr) {
    DBG("moveBlockToChain: the " << side << " lane is not live");
    return false;
  }

  // From any other live lane (the Right chain is out of the rig in mono).
  Lane* source = nullptr;
  Lane::iterator it;
  for (const ChainSide candidate : kChainSides) {
    Lane& l = lane(candidate);
    it = std::find_if(l.begin(), l.end(), [&blockId](const std::unique_ptr<ChainBlock>& block) {
      return block && block->id == blockId;
    });
    if (it != l.end()) {
      source = laneLive(candidate) ? &l : nullptr;
      break;
    }
  }
  if (source == nullptr || source == target) {
    DBG("moveBlockToChain: block not found in another live lane: " << blockId);
    return false;
  }
  // Unrouted, each chain keeps its own baseline of empty slots, so a slot
  // moved across would be undone on the spot. On a routed rig the lanes
  // next to a branch or merge point hold exactly what the user puts in
  // them, and an empty slot carried across is how room is made there.
  if (isInsertBlock(*it) && !anyChainBranchActive() && !anyChainMergeActive()) {
    DBG("moveBlockToChain: insert slots stay in their lane");
    return false;
  }

  pushChainHistory();

  auto block = std::move(*it);
  source->erase(it);
  index = juce::jlimit(0, static_cast<int>(target->size()), index);
  target->insert(target->begin() + index, std::move(block));

  alignLaneLengths();

  refreshVst3LatencyCompensation();
  bumpChainRevision();
  DBG("Moved block " << blockId << " to the " << side << " lane at index " << index);
  return true;
}

// A background download/prepare failed: leave the block unloaded but flip
// loadFailed (with a revision bump) so the UI swaps its loading dots for a
// retry affordance instead of spinning forever.
void TONE3000Processor::markBlockLoadFailed(const std::string& blockId) {
  // The previous engine kept playing during the download; the UI already
  // shows the new tone/model, so on failure the block drops out of
  // processing to match, glided to bypass first, never spliced.
  requestSwapFadeAndWait(blockId);

  juce::ScopedLock lock(chainMutex);
  if (ChainBlock* block = findBlockById(blockId)) {
    juce::Logger::writeToLog("[ModelLoader] Load failed for block " + juce::String(blockId) +
                             ", showing retry");
    block->loaded = false;
    block->loadFailed = true;
    block->modelLoading = false;
    block->swapFadePending.store(false);  // never leave the block faded out
    bumpChainRevision();
  }
}

// Re-queue the block's active model (retry after a failed download). The
// background loader is cache-first, so this only hits the network for the
// bytes that actually failed to arrive.
bool TONE3000Processor::retryModelLoad(const std::string& blockId) {
  bool isVst3 = false;
  {
    juce::ScopedLock lock(chainMutex);
    ChainBlock* block = findBlockById(blockId);
    if (block == nullptr || block->type == ChainBlockType::INSERT || !block->loadFailed)
      return false;
    if (block->type == ChainBlockType::VST3) {
      isVst3 = true;
    } else {
      block->loadFailed = false;
      block->modelLoading = true;
      bumpChainRevision();  // back to the loading state in the UI
      queueActiveModelLoad(*block);
      return true;
    }
  }
  return isVst3 ? reloadVst3Plugin(blockId) : false;
}

void TONE3000Processor::loadToneInBackground(const std::string& blockId, int firstModelId,
                                             const juce::String& modelUrl,
                                             const juce::String& modelName, ChainBlockType type) {
  DBG("[Background] Loading tone for block: " << blockId);

  std::vector<uint8_t> modelData = fetchModelFromUrl(modelUrl);
  if (modelData.empty()) {
    DBG("[Background] Failed to fetch model from URL");
    markBlockLoadFailed(blockId);
    return;
  }

  const juce::String filename =
      modelName + (type == ChainBlockType::NAM ? ".nam" : ".wav");

  double namSlimSize = 0.0;
  {
    juce::ScopedLock lock(chainMutex);
    ChainBlock* block = findBlockById(blockId);
    if (block == nullptr) {
      juce::Logger::writeToLog("[Background] Tone load dropped, block not found: " +
                               juce::String(blockId));
      return;
    }

    block->modelCache[firstModelId] = modelData;
    namSlimSize = block->namSlimSize;
  }

  PreparedBlockModel prepared = prepareBlockModelOffThread(type, modelData, filename, namSlimSize);
  const bool applied = prepared.success;

  // A swapped tone's previous engine may still be audibly processing; let
  // the audio thread fade it out before the outcome is applied. On success
  // the wet path mutes in place (the dry input is never exposed, see
  // ChainBlock.h); on failure the block is dropped from processing, so it
  // glides to bypass, which is what plays afterwards.
  requestSwapFadeAndWait(blockId, prepared.success);

  {
    juce::ScopedLock lock(chainMutex);

    ChainBlock* block = findBlockById(blockId);
    if (block == nullptr) {
      DBG("[Background] Block not found after prepare: " << blockId);
      return;
    }

    if (!applied)
      block->modelCache.erase(firstModelId);

    if (block->activeModelId != firstModelId) {
      // Superseded by a newer switch/swap while this one loaded; that job
      // owns the block's loading state now; just make sure the block isn't
      // left faded out.
      block->swapFadePending.store(false);
      return;
    }

    applyPreparedModelToChainBlock(*block, type, prepared);
  }
  // `prepared` now holds the block's *previous* engines (if any); they are
  // destroyed here, after the lock; teardown is too heavy to hold it.

  if (applied) {
    DBG("[Background] Successfully loaded tone for block: " << blockId);
  }
}

void TONE3000Processor::switchModelInBackground(const std::string& blockId, int modelId,
                                                const juce::String& modelUrl,
                                                const juce::String& modelName) {
  DBG("[Background] Switching model for block: " << blockId << " to model ID: " << modelId);

  std::vector<uint8_t> modelData;
  bool needsFetch = false;
  ChainBlockType blockTypeForPrepare = ChainBlockType::NAM;
  double namSlimSize = 0.0;

  {
    juce::ScopedLock lock(chainMutex);

    ChainBlock* block = findBlockById(blockId);
    if (block == nullptr) {
      juce::Logger::writeToLog("[Background] Load dropped, block not found: " + juce::String(blockId));
      return;
    }

    if (block->activeModelId != modelId) {
      juce::Logger::writeToLog("[Background] Load for model " + juce::String(modelId) +
                               " superseded before it started (block " + juce::String(blockId) + ")");
      return;
    }

    // Key the prepare off the *tone's* format, not block->type: during an
    // in-flight tone swap the block keeps its previous type (that engine is
    // still processing) while this job builds the new tone's engine.
    blockTypeForPrepare = toneEngineType(block->toneVar, block->type);
    namSlimSize = block->namSlimSize;
    auto cacheIt = block->modelCache.find(modelId);

    if (cacheIt != block->modelCache.end()) {
      DBG("[Background] Using cached model data");
      modelData = cacheIt->second;
    } else {
      needsFetch = true;
    }
  }

  if (needsFetch) {
    DBG("[Background] Fetching model from URL: " << modelUrl);
    modelData = fetchModelFromUrl(modelUrl);

    if (modelData.empty()) {
      DBG("[Background] Failed to fetch model from URL");
      markBlockLoadFailed(blockId);
      return;
    }
  } else {
    // Local-model stash upkeep for cache-hit loads (fetches do their own in
    // fetchModelFromUrl); no-op for catalog URLs.
    refreshLocalStashCopy(modelUrl, modelData);
  }

  const juce::String filename =
      modelName + (blockTypeForPrepare == ChainBlockType::NAM ? ".nam" : ".wav");

  PreparedBlockModel prepared =
      prepareBlockModelOffThread(blockTypeForPrepare, modelData, filename, namSlimSize);
  const bool applied = prepared.success;

  // The outgoing model keeps processing until this moment; fade it out on
  // the audio thread so the outcome can't click. On success the wet path
  // mutes in place (an engine swap must never expose the block's dry input:
  // at 100% mix that's a burst of the un-cabbed/un-ampped signal, see
  // ChainBlock.h); on a failed prepare the block is dropped, so it glides
  // to bypass instead.
  requestSwapFadeAndWait(blockId, prepared.success);

  {
    juce::ScopedLock lock(chainMutex);

    ChainBlock* block = findBlockById(blockId);
    if (block == nullptr) {
      DBG("[Background] Block was removed during fetch/install");
      return;
    }

    // States saved before the HTTP status check carry cached error bodies.
    if (!applied)
      block->modelCache.erase(modelId);
    else if (needsFetch)
      block->modelCache[modelId] = modelData;

    if (block->activeModelId != modelId) {
      // Superseded by a newer switch/swap while this one downloaded; that
      // job owns the block's loading state now. The bytes stay cached above.
      block->swapFadePending.store(false);
      return;
    }

    applyPreparedModelToChainBlock(*block, blockTypeForPrepare, prepared);
  }
  // `prepared` now holds the block's *previous* engines (if any); they are
  // destroyed here, after the lock; teardown is too heavy to hold it.

  if (applied) {
    DBG("[Background] Successfully switched to model ID: " << modelId);
  }
}

// Promote a settled continuous gesture (knob/EQ drag) into a real revision
// bump. Mid-gesture edits only record a timestamp (deferredRevisionBump);
// once the gesture has been quiet for kGestureSettleMs the next revision
// check converges everyone on the final values with a single full resync.
// Called by the editor's push timer and by getChainState.
juce::uint32 TONE3000Processor::getCurrentChainRevision() const {
  if (const auto pendingAt = pendingParamBumpAt.load(); pendingAt != 0 &&
      juce::Time::currentTimeMillis() - pendingAt >= kGestureSettleMs) {
    pendingParamBumpAt.store(0);
    bumpChainRevision();
  }
  return chainRevision.load();
}

juce::var TONE3000Processor::getChainState(int knownRevision) const {
  // Per-block copy of everything the payload needs. juce::String and
  // juce::var are refcounted, so a row copy is a handful of pointer bumps.
  // The DynamicObject building (hash-map inserts, many small allocations)
  // is deferred until after chainMutex is released, so a UI resync
  // can't stall the audio thread on lock contention.
  struct BlockRow {
    juce::String id;
    bool isInsert = false;
    juce::var toneSummary;
    int toneId = 0;
    int activeModelId = 0;
    bool loaded = false, loadFailed = false, modelLoading = false, irLong = false;
    bool hasInputDbu = false, hasOutputDbu = false;
    double inputDbu = 0.0, outputDbu = 0.0;
    bool enabled = true, normalize = true;
    double slimSize = 0.0;
    float inputGain = 0.5f, outputGain = 0.5f, mix = 1.0f;
    juce::var eq;
    bool rtFailed = false;
    juce::String irImage;  // loaded IR blocks only
    bool isVst3 = false;
    juce::String vst3Identifier;
    bool vst3Missing = false;
    juce::String vst3Error;
    bool vst3EditorOpen = false;
    int vst3LatencySamples = 0;
    bool vst3HasEditor = false;
  };

  juce::uint32 revision = 0;
  std::vector<BlockRow> left, right, head, tail, parallel;
  std::vector<BlockRow> headRight, tailRight, parallelRight;
  bool stereo = false, canUndo = false, canRedo = false;
  bool branched = false, merged = false, mergeFromParallel = false;
  bool mergeGlobal = false, mergeMono = false;
  juce::String mergeHome = "left";
  bool branchedRight = false, mergedRight = false, mergeFromParallelRight = false;
  float splitBalance = 0.5f, mergeBalance = 0.5f, phaseOffsetMs = 0.0f;
  float splitBalanceRight = 0.5f, mergeBalanceRight = 0.5f, phaseOffsetMsRight = 0.0f;
  bool phaseInverted = false, phaseAligned = false;
  bool phaseInvertedRight = false, phaseAlignedRight = false;
  bool canPaste = false, atDefault = false, stereoIr = false;
  std::string auditionBlockId;
  juce::String presetId, presetName, activeSide;

  {
    juce::ScopedLock lock(chainMutex);

    // Read under the lock so the revision always matches the snapshot:
    // mutators bump the revision while holding chainMutex too. (Also promotes
    // any settled gesture edit into a bump.)
    revision = getCurrentChainRevision();

    // Cheap early-out for the UI poll loop when nothing changed.
    if (knownRevision >= 0 && static_cast<juce::uint32>(knownRevision) == revision) {
      juce::DynamicObject::Ptr unchanged = new juce::DynamicObject();
      unchanged->setProperty("revision", static_cast<int>(revision));
      unchanged->setProperty("unchanged", true);
      return unchanged.get();
    }

    stereo = stereoEnabled.load();

    // What a loaded IR block does with its file, by the audio loop's rule
    // (useStereoIr in processLane). The first mono reason wins.
    const bool stereoOut = stereoOutputDetected.load();
    const bool dualMono = dualMonoEngaged();
    // `onChain`: the block runs on one channel of a stereo rig (a chain or
    // the head), not on the whole buffer (a mono rig, or the tail's bus).
    auto irImageOf = [&](const ChainBlock& block, bool namAfter, bool onChain) {
      if (block.irNumChannels < 2 || block.convolverStereo == nullptr)
        return "mono-file";
      if (!stereoOut)
        return "mono-output";
      if (onChain)
        return "mono-stereo-chains";
      if (dualMono)
        return "mono-dual-mono";
      if (namAfter)
        return "mono-nam-after";
      return block.irStereoEnabled ? "stereo" : "mono-user";
    };

    auto copyLane = [&](ChainSide side, std::vector<BlockRow>& out) {
      const Lane& l = lane(side);
      const ChainSide routeHome = routeHomeOf(side);
      const bool onChain = branchFor(routeHome).active
                               ? stereo
                               : (stereo && side != routeTailSide(routeHome));
      // The same NAM level context the audio loop uses (processLane).
      const int lastNamIndex = midChainLimit(side);

      out.reserve(l.size());
      for (int i = 0; i < static_cast<int>(l.size()); ++i) {
        const auto& block = l[i];
        BlockRow row;
        row.id = juce::String(block->id);
        // Drain the audio thread's failure flag; the RT path can't build
        // strings or write logs, so it gets reported below, outside the lock.
        row.rtFailed = block->rtProcessingFailed.exchange(false);
        if (block->type == ChainBlockType::INSERT) {
          row.isInsert = true;
          out.push_back(std::move(row));
          continue;
        }
        row.toneSummary = block->toneSummary;
        row.toneId = block->toneId;
        row.activeModelId = block->activeModelId;
        row.loaded = block->loaded;
        row.loadFailed = block->loadFailed;
        row.modelLoading = block->modelLoading;
        row.irLong = block->type == ChainBlockType::IR && block->irIsLong;
        if (block->type == ChainBlockType::IR && block->loaded && block->convolverMono != nullptr) {
          row.irImage = irImageOf(*block, i < lastNamIndex, onChain);
          stereoIr = stereoIr || (block->enabled && row.irImage == "stereo");
        }
        // NAM calibration metadata off the loaded engine, absent when the
        // model carries none. Non-finite values never ship: the DSP rejects
        // them and JSON (presets) can't carry them.
        if (block->type == ChainBlockType::NAM && block->namEngine != nullptr) {
          if (block->namEngine->hasInputLevel() &&
              std::isfinite(block->namEngine->getInputLevel())) {
            row.hasInputDbu = true;
            row.inputDbu = block->namEngine->getInputLevel();
          }
          if (block->namEngine->hasOutputLevel() &&
              std::isfinite(block->namEngine->getOutputLevel())) {
            row.hasOutputDbu = true;
            row.outputDbu = block->namEngine->getOutputLevel();
          }
        }
        row.enabled = block->enabled;
        row.normalize = block->normalizeEnabled;
        row.slimSize = block->namSlimSize;
        row.inputGain = block->inputGainNormalized;
        row.outputGain = block->outputGainNormalized;
        row.mix = block->mixNormalized;
        row.eq = block->eq.toVar();
        if (block->type == ChainBlockType::VST3) {
          row.isVst3 = true;
          row.vst3Identifier = block->vst3Identifier;
          row.vst3Missing = block->vst3Missing;
          row.vst3Error = block->vst3Error;
          row.vst3EditorOpen = block->vst3EditorOpen.load();
          row.vst3LatencySamples = block->vst3LatencySamples.load();
          row.vst3HasEditor = block->vst3HasEditor;
        }
        out.push_back(std::move(row));
      }
    };

    branched = chainBranch.active;
    merged = chainMerge.active;
    branchedRight = chainBranchRight.active;
    mergedRight = chainMergeRight.active;
    if (branched) {
      splitBalance = chainBranch.splitBalance;
      mergeBalance = chainBranch.mergeBalance;
      phaseOffsetMs = chainBranch.phaseOffsetMs;
      phaseInverted = chainBranch.phaseInverted;
      phaseAligned = chainBranch.phaseAligned;
      copyLane(ChainSide::Head, head);
      copyLane(ChainSide::Parallel, parallel);
    }
    if (branchedRight) {
      splitBalanceRight = chainBranchRight.splitBalance;
      mergeBalanceRight = chainBranchRight.mergeBalance;
      phaseOffsetMsRight = chainBranchRight.phaseOffsetMs;
      phaseInvertedRight = chainBranchRight.phaseInverted;
      phaseAlignedRight = chainBranchRight.phaseAligned;
      copyLane(ChainSide::HeadRight, headRight);
      copyLane(ChainSide::ParallelRight, parallelRight);
    }
    copyLane(ChainSide::Left, left);
    if (stereo || branchedRight)
      copyLane(ChainSide::Right, right);
    if (merged)
      copyLane(ChainSide::Tail, tail);
    if (mergedRight)
      copyLane(ChainSide::TailRight, tailRight);
    mergeFromParallel = chainMerge.mergeFromParallel;
    mergeGlobal = chainMerge.stereoMerge;
    mergeHome = chainSideName(chainMerge.home);
    mergeMono = mergeGlobal && (!stereoOut || mergeTailHasNam(chainMerge.home));
    mergeFromParallelRight = chainMergeRight.mergeFromParallel;

    canUndo = chainHistory.canUndo();
    canRedo = chainHistory.canRedo();
    if (audition)
      auditionBlockId = audition->blockId;
    canPaste = blockClipboardSettings.isValid();
    atDefault = isChainAtDefault();
    presetId = activePresetId;
    presetName = activePresetName;
    activeSide = chainSideName(activeEditSide());
  }

  // Lock released; build the payload.
  auto serializeChain = [](const std::vector<BlockRow>& rows) {
    juce::Array<juce::var> chainArray;
    for (const auto& row : rows) {
      if (row.rtFailed)
        juce::Logger::writeToLog("[NAM] Processing failed for block " + row.id +
                                 "; block disabled");

      juce::DynamicObject::Ptr item = new juce::DynamicObject();
      item->setProperty("blockId", row.id);

      if (row.isInsert) {
        item->setProperty("kind", "insert");
        chainArray.add(juce::var(item.get()));
        continue;
      }

      item->setProperty("kind", "tone");

      // Slim tone summary, nested (not spread) so runtime fields never
      // collide with tone fields. Built once when the tone was set (see
      // makeToneSummary) and shipped by reference.
      juce::var toneVar = row.toneSummary;
      if (!toneVar.isObject()) {
        // Corrupt toneJson: emit a minimal stand-in so the UI's `tone`
        // field is always an object.
        juce::DynamicObject::Ptr fallback = new juce::DynamicObject();
        fallback->setProperty("id", row.toneId);
        fallback->setProperty("title", "Tone " + juce::String(row.toneId));
        fallback->setProperty("models", juce::Array<juce::var>());
        toneVar = juce::var(fallback.get());
      }
      item->setProperty("tone", toneVar);

      item->setProperty("activeModelId", row.activeModelId);
      item->setProperty("loaded", row.loaded);
      item->setProperty("loadFailed", row.loadFailed);
      item->setProperty("modelLoading", row.modelLoading);
      // Long (reverb-like) IR: drives the UI's Mix knob default/Alt-click
      // reset and the Out knob help (long IRs carry no -18 dB pad).
      item->setProperty("irLong", row.irLong);
      // How an IR block runs its file: "stereo", or "mono-<why>". The block
      // card shows it and offers the stereo/mono choice where there is one.
      if (row.irImage.isNotEmpty())
        item->setProperty("irImage", row.irImage);

      if (row.hasInputDbu)
        item->setProperty("inputLevelDbu", row.inputDbu);
      if (row.hasOutputDbu)
        item->setProperty("outputLevelDbu", row.outputDbu);

      if (row.isVst3) {
        item->setProperty("vst3Identifier", row.vst3Identifier);
        item->setProperty("vst3Missing", row.vst3Missing);
        if (row.vst3Error.isNotEmpty())
          item->setProperty("vst3Error", row.vst3Error);
        item->setProperty("vst3EditorOpen", row.vst3EditorOpen);
        item->setProperty("vst3LatencySamples", row.vst3LatencySamples);
        item->setProperty("vst3HasEditor", row.vst3HasEditor);
      }

      juce::DynamicObject::Ptr params = new juce::DynamicObject();
      params->setProperty("enabled", row.enabled);
      params->setProperty("normalize", row.normalize);
      params->setProperty("slimSize", row.slimSize);
      params->setProperty("inputGain", row.inputGain);
      params->setProperty("outputGain", row.outputGain);
      params->setProperty("mix", row.mix);
      params->setProperty("eq", row.eq);
      item->setProperty("params", juce::var(params.get()));

      chainArray.add(juce::var(item.get()));
    }
    return chainArray;
  };

  juce::DynamicObject::Ptr state = new juce::DynamicObject();
  state->setProperty("revision", static_cast<int>(revision));
  state->setProperty("chain", serializeChain(left));
  // A Right-origin route can remain the active mono graph after stereo mode
  // is disabled. Publish its Main lane so the gallery can render and edit it.
  if (stereo || branchedRight || mergedRight)
    state->setProperty("chainRight", serializeChain(right));
  if (branched) {
    state->setProperty("chainHead", serializeChain(head));
    state->setProperty("chainParallel", serializeChain(parallel));
  }
  if (merged)
    state->setProperty("chainTail", serializeChain(tail));
  if (branchedRight) {
    state->setProperty("chainHeadRight", serializeChain(headRight));
    state->setProperty("chainParallelRight", serializeChain(parallelRight));
  }
  if (mergedRight)
    state->setProperty("chainTailRight", serializeChain(tailRight));
  // History flags ride along with the chain state: they only ever change
  // together with a revision bump (mutation, undo/redo or a state load).
  state->setProperty("canUndo", canUndo);
  state->setProperty("canRedo", canRedo);
  // Whether the in-app block clipboard holds a copied block (Paste enabled
  // on insert slots). The clipboard snapshot is self-contained, so this
  // stays true across preset switches and after the source block is gone.
  state->setProperty("canPasteBlock", canPaste);
  // True when nothing distinguishes this state from a fresh instance (see
  // isChainAtDefault); the top bar's New button greys out on it.
  state->setProperty("atDefault", atDefault);
  if (presetId.isNotEmpty()) {
    juce::DynamicObject::Ptr preset = new juce::DynamicObject();
    preset->setProperty("id", presetId);
    preset->setProperty("name", presetName);
    state->setProperty("preset", juce::var(preset.get()));
  }
  state->setProperty("stereoEnabled", stereo);
  // The block playing an auditioned tone, while one is up (see
  // beginAudition): a tone block of the lanes below that is not part of the
  // chain until it is committed.
  if (!auditionBlockId.empty())
    state->setProperty("auditionBlockId", juce::String(auditionBlockId));
  // Routing. `branch` identifies the selected source channel and its
  // split/merge balances plus route-specific phase correction. `chainHead`
  // feeds Main and Parallel; an explicit `merge` moves the post-join suffix
  // into `chainTail`. The unselected stereo channel is never part of this join.
  if (branched) {
    juce::DynamicObject::Ptr branch = new juce::DynamicObject();
    branch->setProperty("home", "left");
    branch->setProperty("splitBalance", splitBalance);
    branch->setProperty("mergeBalance", mergeBalance);
    branch->setProperty("phaseOffsetMs", phaseOffsetMs);
    branch->setProperty("phaseInverted", phaseInverted);
    branch->setProperty("phaseAligned", phaseAligned);
    state->setProperty("branch", juce::var(branch.get()));
  }
  if (merged) {
    juce::DynamicObject::Ptr merge = new juce::DynamicObject();
    merge->setProperty("fromParallel", mergeFromParallel);
    merge->setProperty("global", mergeGlobal);
    merge->setProperty("mono", mergeMono);
    merge->setProperty("home", mergeHome);
    state->setProperty("merge", juce::var(merge.get()));
  }
  if (branchedRight) {
    juce::DynamicObject::Ptr branch = new juce::DynamicObject();
    branch->setProperty("home", "right");
    branch->setProperty("splitBalance", splitBalanceRight);
    branch->setProperty("mergeBalance", mergeBalanceRight);
    branch->setProperty("phaseOffsetMs", phaseOffsetMsRight);
    branch->setProperty("phaseInverted", phaseInvertedRight);
    branch->setProperty("phaseAligned", phaseAlignedRight);
    state->setProperty("branchRight", juce::var(branch.get()));
  }
  if (mergedRight) {
    juce::DynamicObject::Ptr merge = new juce::DynamicObject();
    merge->setProperty("fromParallel", mergeFromParallelRight);
    state->setProperty("mergeRight", juce::var(merge.get()));
  }
  state->setProperty("activeSide", juce::String(activeSide));
  // True when a real stereo source feeds the plugin (stereo host bus or a
  // stereo standalone input device); drives the faceplate input-mode button
  // and the dual input meters.
  state->setProperty("stereoInput", stereoInputDetected.load());
  // Output-side twin: false on a mono rig (mono host bus, or a one-channel
  // standalone output device). Spread is idle then (the UI greys it out),
  // and stereo chains are summed to mono (see processImageStage): the UI
  // dims the pans and shows the MONO chip on the pan rail.
  state->setProperty("stereoOutput", stereoOutputDetected.load());
  // True in the standalone app; gates standalone-only settings.
  state->setProperty("standalone", isStandalone());
  state->setProperty("inputMode", inputModeToString(getInputMode()));
  // True while dual mono is actually running (mode selected on a mono chain
  // with a stereo source *and* a stereo rig; see dualMonoEngaged). The UI
  // shows stereo output meters and the Balance control, and dims Spread.
  state->setProperty("dualMonoActive", dualMonoEngaged());
  // Spread's placement on a mono chain: before the chain (two voices, one
  // per side of the double) or after it (see setSpreadPre).
  state->setProperty("spreadPre", isSpreadPre());
  // True while an enabled IR block runs in true stereo, so a mono chain puts
  // two different channels out. The UI shows stereo output meters.
  state->setProperty("stereoIrActive", stereoIr);
  // Machine-wide settings ride this payload because they change together
  // with a revision bump, like everything else Settings displays.
  state->setProperty("namSlimSizeDefault", namSlimSizeDefault.load());
  state->setProperty("multiCore", multiCoreEnabled.load());
  // The EQ editor mirrors the biquad math client-side; block EQs run in the
  // chain domain, so the drawn curve must use the live chain rate (48 kHz x
  // oversampling factor), not the host rate (see ChainDomain.h).
  state->setProperty("sampleRate", chainSampleRate());
  state->setProperty("vst3HostingEnabled", isVst3HostingEnabled());
  return state.get();
}

juce::var TONE3000Processor::getMeterLevels() const {
  juce::DynamicObject::Ptr root = new juce::DynamicObject();
  // Main meters ship as [L, R] pairs (mono sources report L == R). The UI
  // store derives the combined mono value as max(L, R).
  auto channelPair = [](float l, float r) {
    juce::Array<juce::var> pair;
    pair.add(l);
    pair.add(r);
    return juce::var(pair);
  };
  root->setProperty("input", channelPair(inputMeterLevelL.load(), inputMeterLevelR.load()));
  root->setProperty("output", channelPair(outputMeterLevelL.load(), outputMeterLevelR.load()));
  // Audio-callback load as a 0..1 proportion (the hint bar shows it as a %).
  root->setProperty("cpu", loadMeasurer.getLoadAsProportion());
  // Stereo-image output correlation (-1..1, 1 when the engine is idle) for
  // the mono-compatibility meter: whichever image engine the mode runs
  // (Spread in mono, the Align deck in stereo; on a merged rig Align runs
  // at the merge point). Riding this poll costs no extra call.
  juce::DynamicObject::Ptr blocks = new juce::DynamicObject();
  {
    // Meter values are atomics; the lock only guards chain iteration and
    // the routing state. Hold time is a few property writes, so contention
    // with the audio thread is negligible even at per-frame polling rates.
    juce::ScopedLock lock(chainMutex);
    const ChainSide correlationHome = routeHomeOf(activeEditSide());
    const float branchCorrelation =
        chainMerge.active && chainMerge.stereoMerge
            ? mergeMixer.correlation()
            : correlationHome == ChainSide::Right ? mergeMixerRight.correlation()
                                                   : mergeMixer.correlation();
    root->setProperty("correlation", mergeMixing() ? branchCorrelation
                                     : !stereoEnabled.load() ? spreadCorrelation.value()
                                                             : stereoOffset.correlation());
    for (const auto& chain : lanes) {
      for (const auto& block : chain) {
        if (block->type == ChainBlockType::INSERT)
          continue;
        juce::DynamicObject::Ptr levels = new juce::DynamicObject();
        levels->setProperty("in", block->inputMeterDb.load());
        // "out" is the louder channel; "outLR" keeps the two apart.
        const float outL = block->outputMeterDbL.load(), outR = block->outputMeterDbR.load();
        levels->setProperty("out", std::max(outL, outR));
        levels->setProperty("outLR", channelPair(outL, outR));
        blocks->setProperty(juce::String(block->id), juce::var(levels.get()));
      }
    }
  }
  root->setProperty("blocks", juce::var(blocks.get()));
  return root.get();
}

// ####################
// STEREO MODE
// ####################
void TONE3000Processor::setStereoMode(bool enabled) {
  if (stereoEnabled.load() == enabled)
    return;

  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);
  if (stereoEnabled.load() == enabled)
    return;

  pushChainHistory();

  // The stereo Left/Right merge is a stereo-only topology. Put its chosen
  // suffix back on its source channel before entering mono mode, so the
  // dormant second channel is never accidentally replaced by a shared tail.
  if (!enabled && chainMerge.active && chainMerge.stereoMerge) {
    // Mono mode processes the Left lane. If the user made the global merge
    // from Right, promote that complete source route before appending Tail;
    // the former Left source remains on Right for a later Stereo switch.
    if (chainMerge.home == ChainSide::Right)
      std::swap(lane(ChainSide::Left), lane(ChainSide::Right));

    Lane& source = lane(ChainSide::Left);
    Lane& tail = lane(ChainSide::Tail);
    source.insert(source.end(), std::make_move_iterator(tail.begin()),
                  std::make_move_iterator(tail.end()));
    tail.clear();
    chainMerge.active = false;
    chainMerge.stereoMerge = false;
    chainMerge.mergeFromParallel = false;
    chainMerge.home = ChainSide::Left;
  }

  stereoEnabled.store(enabled);
  if (!enabled)
    pendingAddSide = ChainSide::Left;

  alignLaneLengths();

  // A mode switch changes the channel shape seen by every route lane.
  // Re-prepare Left in either direction, and Right whenever it will be
  // audible in stereo or retained as the selected mono route.
  prepareRoute(ChainSide::Left);
  if (enabled || chainBranchRight.active)
    prepareRoute(ChainSide::Right);

  refreshVst3LatencyCompensation();
  triggerAsyncUpdate();

  if (requeueNamEnginesForVoiceCount())
    editFade.releaseWhenChainLoadsSettle();

  bumpChainRevision();
  DBG("Stereo mode " << (enabled ? "enabled" : "disabled"));
}

// ####################
// CHAIN ROUTING
// ####################

// Shape two independent channel-local graphs. Each side owns its own
// prefix, Main/Parallel pair and optional post-merge suffix.
//
// Pure bookkeeping: callers own history/revision/fade.
void TONE3000Processor::alignLaneLengths() {
  const auto keepOneSlot = [](Lane& current) {
    if (current.empty())
      current.push_back(makeInsertBlock());
  };
  const auto normalizeRoute = [&](ChainSide home) {
    SharedLane& branch = branchFor(home);
    SharedLane& merge = mergeFor(home);
    Lane& head = lane(routeHeadSide(home));
    Lane& main = lane(home);
    Lane& parallel = lane(routeParallelSide(home));
    Lane& tail = lane(routeTailSide(home));

    if (!merge.active && !tail.empty()) {
      Lane& destination = branch.active && merge.mergeFromParallel ? parallel : main;
      destination.insert(destination.end(), std::make_move_iterator(tail.begin()),
                         std::make_move_iterator(tail.end()));
      tail.clear();
    }
    if (!branch.active) {
      if (!head.empty()) {
        main.insert(main.begin(), std::make_move_iterator(head.begin()),
                    std::make_move_iterator(head.end()));
        head.clear();
      }
      if (!parallel.empty()) {
        main.insert(main.end(), std::make_move_iterator(parallel.begin()),
                    std::make_move_iterator(parallel.end()));
        parallel.clear();
      }
      normalizeLaneInserts(main);
      return;
    }

    keepOneSlot(head);
    keepOneSlot(parallel);
    const int headColumns = static_cast<int>(head.size());
    if (merge.active) {
      keepOneSlot(main);
      const int pathColumns = static_cast<int>(std::max(main.size(), parallel.size()));
      normalizeLaneInserts(tail, headColumns + pathColumns);
    } else {
      normalizeLaneInserts(main, headColumns);
      normalizeLaneInserts(parallel, headColumns);
    }
  };

  // Keep the dormant Right graph structurally valid too. This matters when
  // a Right-origin route is flattened while mono, then stereo is enabled
  // again and the original Left chain must still be available.
  normalizeRoute(ChainSide::Left);
  normalizeRoute(ChainSide::Right);

  // The restored stereo merge uses the same shared Tail as the channel-local
  // graphs, but it follows both complete source channels rather than a
  // Main/Parallel pair on one channel.
  if (chainMerge.active && chainMerge.stereoMerge) {
    keepOneSlot(lane(ChainSide::Tail));
    const int pathColumns = static_cast<int>(
        std::max(lane(ChainSide::Left).size(), lane(ChainSide::Right).size()));
    normalizeLaneInserts(lane(ChainSide::Tail), pathColumns);
  }
}

// Add a split after the selected channel's slot. Left and Right are separate
// graphs, so each may have a split at a different point at the same time.
bool TONE3000Processor::setChainBranch(const juce::String& side,
                                       const std::string& afterBlockId) {
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);
  const auto home = chainSideFromName(side);
  if (!home || (*home != ChainSide::Left && *home != ChainSide::Right) ||
      (*home == ChainSide::Right && !stereoEnabled.load()) ||
      (chainMerge.active && chainMerge.stereoMerge) || branchFor(*home).active)
    return false;

  Lane& source = lane(*home);
  const int after = slotIndexIn(source, afterBlockId);
  if (after < 0)
    return false;

  pushChainHistory();
  auto cut = source.begin() + after + 1;
  Lane& head = lane(routeHeadSide(*home));
  Lane& parallel = lane(routeParallelSide(*home));
  head.assign(std::make_move_iterator(source.begin()), std::make_move_iterator(cut));
  source.erase(source.begin(), cut);
  parallel.clear();
  parallel.push_back(makeInsertBlock());

  SharedLane& branch = branchFor(*home);
  SharedLane& merge = mergeFor(*home);
  branch.active = true;
  branch.home = *home;
  branch.splitBalance = 0.5f;
  branch.mergeBalance = 0.5f;
  branch.phaseOffsetMs = 0.0f;
  branch.phaseInverted = false;
  branch.phaseAligned = false;
  merge.active = false;
  merge.home = *home;
  merge.mergeFromParallel = false;

  // Make the newly created route the selected one for route-specific
  // operations such as Auto Align when both stereo branches are active.
  pendingAddSide = *home;
  alignLaneLengths();
  refreshVst3LatencyCompensation();
  if (*home == ChainSide::Right)
    mergeMixerRightSnapPending = true;
  else
    mergeMixerSnapPending = true;
  triggerAsyncUpdate();
  bumpChainRevision();
  return true;
}

bool TONE3000Processor::setChainMerge(const juce::String& side,
                                      const std::string& afterBlockId) {
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);
  const auto sourceSide = chainSideFromName(side);
  if (!sourceSide)
    return false;
  const ChainSide home = routeHomeOf(*sourceSide);

  // With no channel-local split, the familiar Stereo-mode Merge joins the
  // Left and Right source chains and runs a shared Tail after their sum.
  // It is intentionally exclusive with the newer per-channel parallel
  // graphs: the two topologies have different signal-flow meanings.
  if (!branchFor(home).active) {
    if (!stereoEnabled.load() || anyChainBranchActive() || anyChainMergeActive() ||
        (*sourceSide != ChainSide::Left && *sourceSide != ChainSide::Right))
      return false;

    Lane& source = lane(*sourceSide);
    const int after = slotIndexIn(source, afterBlockId);
    if (after < 0)
      return false;

    pushChainHistory();
    Lane& tail = lane(ChainSide::Tail);
    auto cut = source.begin() + after + 1;
    tail.assign(std::make_move_iterator(cut), std::make_move_iterator(source.end()));
    source.erase(cut, source.end());
    for (const ChainSide channel : {ChainSide::Left, ChainSide::Right}) {
      Lane& current = lane(channel);
      while (current.size() > 1 && isInsertBlock(current.back()))
        current.pop_back();
    }

    chainMerge.active = true;
    chainMerge.home = *sourceSide;
    chainMerge.mergeFromParallel = false;
    chainMerge.stereoMerge = true;
    alignLaneLengths();
    refreshVst3LatencyCompensation();
    mergeMixerSnapPending = true;
    triggerAsyncUpdate();
    bumpChainRevision();
    return true;
  }

  if ((*sourceSide != home && *sourceSide != routeParallelSide(home)) ||
      mergeFor(home).active)
    return false;

  Lane& source = lane(*sourceSide);
  const int after = slotIndexIn(source, afterBlockId);
  if (after < 0)
    return false;

  const ChainSide otherPathSide =
      *sourceSide == home ? routeParallelSide(home) : home;
  Lane& otherPath = lane(otherPathSide);
  if (after + 1 < static_cast<int>(otherPath.size())) {
    for (auto it = otherPath.begin() + after + 1; it != otherPath.end(); ++it)
      if (!isInsertBlock(*it))
        return false;
  }

  pushChainHistory();
  Lane& tail = lane(routeTailSide(home));
  auto cut = source.begin() + after + 1;
  tail.assign(std::make_move_iterator(cut), std::make_move_iterator(source.end()));
  source.erase(cut, source.end());
  if (after + 1 < static_cast<int>(otherPath.size()))
    otherPath.erase(otherPath.begin() + after + 1, otherPath.end());

  SharedLane& merge = mergeFor(home);
  merge.active = true;
  merge.home = home;
  merge.mergeFromParallel = *sourceSide == routeParallelSide(home);
  for (const ChainSide pathSide : {home, routeParallelSide(home)}) {
    Lane& current = lane(pathSide);
    while (current.size() > 1 && isInsertBlock(current.back()))
      current.pop_back();
  }
  alignLaneLengths();
  refreshVst3LatencyCompensation();
  if (home == ChainSide::Right)
    mergeMixerRightSnapPending = true;
  else
    mergeMixerSnapPending = true;
  triggerAsyncUpdate();
  bumpChainRevision();
  return true;
}

bool TONE3000Processor::clearChainMerge(const juce::String& side) {
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);

  // The global stereo merge owns one shared Tail and is always cleared as a
  // whole, regardless of which channel's merge gap originally created it.
  if (chainMerge.active && chainMerge.stereoMerge) {
    pushChainHistory();
    Lane& source = lane(chainMerge.home);
    Lane& tail = lane(ChainSide::Tail);
    source.insert(source.end(), std::make_move_iterator(tail.begin()),
                  std::make_move_iterator(tail.end()));
    tail.clear();
    chainMerge.active = false;
    chainMerge.stereoMerge = false;
    chainMerge.mergeFromParallel = false;
    alignLaneLengths();
    refreshVst3LatencyCompensation();
    mergeMixerSnapPending = true;
    triggerAsyncUpdate();
    bumpChainRevision();
    return true;
  }

  const ChainSide home = side.isEmpty()
                             ? (chainMergeRight.active && !chainMerge.active
                                    ? ChainSide::Right : ChainSide::Left)
                             : routeHomeOf(chainSideFromName(side).value_or(ChainSide::Left));
  SharedLane& merge = mergeFor(home);
  if (!merge.active)
    return false;
  pushChainHistory();
  merge.active = false;
  alignLaneLengths();
  refreshVst3LatencyCompensation();
  if (home == ChainSide::Right)
    mergeMixerRightSnapPending = true;
  else
    mergeMixerSnapPending = true;
  triggerAsyncUpdate();
  bumpChainRevision();
  return true;
}

bool TONE3000Processor::clearChainBranch(const juce::String& side) {
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);
  const ChainSide home = side.isEmpty()
                             ? (chainBranchRight.active && !chainBranch.active
                                    ? ChainSide::Right : ChainSide::Left)
                             : routeHomeOf(chainSideFromName(side).value_or(ChainSide::Left));
  SharedLane& branch = branchFor(home);
  SharedLane& merge = mergeFor(home);
  if (!branch.active)
    return false;
  pushChainHistory();

  // A split is one removable routing graph. If its Main/Parallel paths
  // were already joined, first put the post-join suffix back on the path it
  // originally followed, then flatten Head + Main + Parallel into the
  // source channel below. Keep mergeFromParallel until that first reflow
  // has consumed it.
  if (merge.active) {
    merge.active = false;
    alignLaneLengths();
    merge.mergeFromParallel = false;
  }
  branch.active = false;

  // If Right is the selected mono rig, promote its complete path into the
  // ordinary Left lane before removing the split. Keep the former Left
  // channel on Right so a later stereo switch restores both channels.
  const bool promoteRightMonoRoute =
      home == ChainSide::Right && !stereoEnabled.load() && !chainBranch.active;
  if (promoteRightMonoRoute) {
    std::swap(lane(ChainSide::Left), lane(ChainSide::Right));
    std::swap(lane(ChainSide::Head), lane(ChainSide::HeadRight));
    std::swap(lane(ChainSide::Parallel), lane(ChainSide::ParallelRight));
    std::swap(lane(ChainSide::Tail), lane(ChainSide::TailRight));
    pendingAddSide = ChainSide::Left;
  } else if (pendingAddSide == routeParallelSide(home) ||
             pendingAddSide == routeHeadSide(home) ||
             pendingAddSide == routeTailSide(home)) {
    pendingAddSide = home;
  }

  alignLaneLengths();
  refreshVst3LatencyCompensation();
  mergeMixerSnapPending = true;
  mergeMixerRightSnapPending = true;
  triggerAsyncUpdate();
  bumpChainRevision();
  return true;
}

bool TONE3000Processor::setChainBranchBalance(float balance, const juce::String& side) {
  if (!std::isfinite(balance))
    return false;
  balance = juce::jlimit(0.0f, 1.0f, balance);
  const ChainSide home = routeHomeOf(chainSideFromName(side).value_or(ChainSide::Left));
  juce::ScopedLock lock(chainMutex);
  SharedLane& branch = branchFor(home);
  if (!branch.active || std::abs(branch.splitBalance - balance) < 0.0005f)
    return false;
  pushChainHistory("branch-split-balance:" + juce::String(chainSideName(home)));
  branch.splitBalance = balance;
  deferredRevisionBump();
  return true;
}

bool TONE3000Processor::setChainMergeBalance(float balance, const juce::String& side) {
  if (!std::isfinite(balance))
    return false;
  balance = juce::jlimit(0.0f, 1.0f, balance);
  const ChainSide home = routeHomeOf(chainSideFromName(side).value_or(ChainSide::Left));
  juce::ScopedLock lock(chainMutex);
  SharedLane& branch = branchFor(home);
  if (!branch.active || std::abs(branch.mergeBalance - balance) < 0.0005f)
    return false;
  pushChainHistory("branch-merge-balance:" + juce::String(chainSideName(home)));
  branch.mergeBalance = balance;
  deferredRevisionBump();
  return true;
}

void TONE3000Processor::setActiveEditChain(const juce::String& side) {
  juce::ScopedLock lock(chainMutex);
  if (const auto named = chainSideFromName(side))
    pendingAddSide = *named;
  bumpChainRevision();
}

bool TONE3000Processor::swapChains() {
  // Both chains change output channel at once; mute-splice like reorder.
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);

  if (!stereoEnabled.load())
    return false;

  pushChainHistory();
  // Insert slots travel with their lane (ids are lane-agnostic UUIDs, so
  // global uniqueness is preserved); each lane's slot invariant moves
  // wholesale with its blocks.
  std::swap(lane(ChainSide::Left), lane(ChainSide::Right));
  std::swap(lane(ChainSide::Head), lane(ChainSide::HeadRight));
  std::swap(lane(ChainSide::Parallel), lane(ChainSide::ParallelRight));
  const bool globalStereoMerge = chainMerge.active && chainMerge.stereoMerge;
  if (globalStereoMerge) {
    // The shared stereo Tail stays shared; only the source channel chosen
    // as its merge point changes sides.
    chainMerge.home = otherSide(chainMerge.home);
  } else {
    std::swap(lane(ChainSide::Tail), lane(ChainSide::TailRight));
    std::swap(chainMerge, chainMergeRight);
    chainMerge.home = ChainSide::Left;
    chainMergeRight.home = ChainSide::Right;
  }
  std::swap(chainBranch, chainBranchRight);
  chainBranch.home = ChainSide::Left;
  chainBranchRight.home = ChainSide::Right;
  if (pendingAddSide == ChainSide::Left || pendingAddSide == ChainSide::Right)
    pendingAddSide = otherSide(pendingAddSide);
  else if (pendingAddSide == ChainSide::Head) pendingAddSide = ChainSide::HeadRight;
  else if (pendingAddSide == ChainSide::HeadRight) pendingAddSide = ChainSide::Head;
  else if (pendingAddSide == ChainSide::Parallel) pendingAddSide = ChainSide::ParallelRight;
  else if (pendingAddSide == ChainSide::ParallelRight) pendingAddSide = ChainSide::Parallel;
  else if (!globalStereoMerge && pendingAddSide == ChainSide::Tail)
    pendingAddSide = ChainSide::TailRight;
  else if (pendingAddSide == ChainSide::TailRight)
    pendingAddSide = ChainSide::Tail;
  alignLaneLengths();
  refreshVst3LatencyCompensation();
  triggerAsyncUpdate();

  // Polarity flips describe the captures, so they travel with their lanes
  // (pans stay put: they're image placement, not chain state).
  auto* invLeft = parameters.getParameter("chainInvertLeft");
  auto* invRight = parameters.getParameter("chainInvertRight");
  if (invLeft != nullptr && invRight != nullptr && invLeft->getValue() != invRight->getValue()) {
    const float left = invLeft->getValue();
    invLeft->setValueNotifyingHost(invRight->getValue());
    invRight->setValueNotifyingHost(left);
  }

  bumpChainRevision();
  DBG("Swapped Left/Right chains");
  return true;
}

bool TONE3000Processor::setBlockParam(const std::string& blockId, const juce::String& param,
                                      double value) {
  juce::ScopedLock lock(chainMutex);
  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type == ChainBlockType::INSERT)
    return false;

  // Validate before recording history, so failed calls never leave an entry.
  const bool isContinuous = param == "inputGain" || param == "outputGain" || param == "mix";
  const bool isKnown = isContinuous || param == "enabled" || param == "normalize";
  if (!isKnown) {
    DBG("setBlockParam: unknown param: " << param);
    return false;
  }

  // Continuous params coalesce a whole knob drag into one undo step.
  pushChainHistory(isContinuous ? "param:" + juce::String(blockId) + ":" + param
                                : juce::String());

  if (param == "enabled") {
    block->enabled = value > 0.5;
    if (block->type == ChainBlockType::VST3) {
      refreshVst3LatencyCompensation();
      triggerAsyncUpdate();
    }
  } else if (param == "normalize") {
    block->normalizeEnabled = value > 0.5;
  } else if (param == "inputGain") {
    block->inputGainNormalized = juce::jlimit(0.0f, 1.0f, static_cast<float>(value));
  } else if (param == "outputGain") {
    block->outputGainNormalized = juce::jlimit(0.0f, 1.0f, static_cast<float>(value));
  } else if (param == "mix") {
    block->mixNormalized = juce::jlimit(0.0f, 1.0f, static_cast<float>(value));
  }

  // Continuous drags settle into one bump after the gesture ends; discrete
  // toggles resync immediately.
  if (isContinuous)
    deferredRevisionBump();
  else
    bumpChainRevision();
  return true;
}

bool TONE3000Processor::setBlockSlimSize(const std::string& blockId, double slimSize) {
  slimSize = juce::jlimit(0.0, 1.0, slimSize);

  // Cheap early-out first: no fade (and no history entry) when nothing
  // changes.
  {
    juce::ScopedLock lock(chainMutex);
    const ChainBlock* block = findBlockById(blockId);
    if (block == nullptr || block->type != ChainBlockType::NAM) {
      DBG("setBlockSlimSize: not a NAM block: " << blockId);
      return false;
    }
    if (block->namSlimSize == slimSize)
      return true;
  }

  // Retiering swaps the running engine's weights discontinuously and can
  // prewarm the new submodel while holding chainMutex, so mute-splice like
  // a structural edit; the fade keeps the audio thread off the lock (see
  // processBlock's try-lock) while the swap runs.
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);

  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type != ChainBlockType::NAM)
    return false;
  if (block->namSlimSize == slimSize)
    return true;

  pushChainHistory();
  block->namSlimSize = slimSize;
  // A still-loading block only records the size here: the in-flight prepare
  // read the old value, and applyPreparedModelToChainBlock re-asserts the
  // block's size when that engine lands.
  if (block->namEngine != nullptr)
    block->namEngine->setSlimmableSize(slimSize);

  bumpChainRevision();
  return true;
}

bool TONE3000Processor::setBlockIrStereo(const std::string& blockId, bool stereo) {
  {
    juce::ScopedLock lock(chainMutex);
    const ChainBlock* block = findBlockById(blockId);
    if (block == nullptr || block->type != ChainBlockType::IR)
      return false;
    if (block->irStereoEnabled == stereo)
      return true;
  }

  // The two convolvers differ on the right channel, so switching mid-signal
  // would click: mute-splice like a structural edit.
  ChainEditFade editFade(*this);
  juce::ScopedLock lock(chainMutex);

  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type != ChainBlockType::IR)
    return false;
  if (block->irStereoEnabled == stereo)
    return true;

  pushChainHistory();
  block->irStereoEnabled = stereo;
  // The convolver coming back in last ran a while ago; drop its old tail.
  block->resetIr();

  bumpChainRevision();
  return true;
}

bool TONE3000Processor::toggleBlockPower(int position, bool rightLane) {
  // The Right chain only processes in stereo mode; a mapped right-block
  // stomp outside it must not edit chain state the user can't see.
  if (rightLane && !isStereoMode())
    return false;

  // Resolve the position to a block id under the lock, then route through
  // setBlockParam so a MIDI stomp is exactly a UI power click: undoable,
  // revision-bumped, same validation. Positions count the tone blocks of
  // that side's signal path: the head, the chain, the tail.
  std::string blockId;
  bool enabled = false;
  {
    juce::ScopedLock lock(chainMutex);
    int seen = 0;
    const ChainSide home = rightLane ? ChainSide::Right : ChainSide::Left;
    for (const ChainSide side :
         {routeHeadSide(home), home, routeTailSide(home)}) {
      for (const auto& block : lane(side)) {
        if (block->type == ChainBlockType::INSERT || seen++ != position)
          continue;
        blockId = block->id;
        enabled = block->enabled;
      }
    }
  }
  if (blockId.empty())
    return false;  // path shorter than the mapped slot
  return setBlockParam(blockId, "enabled", enabled ? 0.0 : 1.0);
}

// ####################
// PER-BLOCK EQ
// ####################
bool TONE3000Processor::setBlockEqBand(const std::string& blockId, int bandIndex,
                                       const juce::var& bandVar) {
  juce::ScopedLock lock(chainMutex);
  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type == ChainBlockType::INSERT)
    return false;
  if (!bandVar.isObject() || bandIndex < 0 || bandIndex >= BlockEq::kNumBands)
    return false;

  // A whole dot/slider drag coalesces into one undo step.
  pushChainHistory("eq:" + juce::String(blockId) + ":" + juce::String(bandIndex));

  if (!block->eq.setBandFromVar(bandIndex, bandVar))
    return false;

  // Band edits arrive at drag rate; converge pollers after the gesture ends.
  deferredRevisionBump();
  return true;
}

bool TONE3000Processor::setBlockEqEnabled(const std::string& blockId, bool enabled) {
  juce::ScopedLock lock(chainMutex);
  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type == ChainBlockType::INSERT)
    return false;
  if (block->eq.isEnabled() == enabled)
    return true;

  pushChainHistory();
  block->eq.setEnabled(enabled);
  bumpChainRevision();
  return true;
}

bool TONE3000Processor::setBlockEqPre(const std::string& blockId, bool pre) {
  juce::ScopedLock lock(chainMutex);
  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type == ChainBlockType::INSERT)
    return false;
  if (block->eq.isPre() == pre)
    return true;

  pushChainHistory();
  block->eq.setPre(pre);
  bumpChainRevision();
  return true;
}

bool TONE3000Processor::resetBlockEq(const std::string& blockId) {
  juce::ScopedLock lock(chainMutex);
  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type == ChainBlockType::INSERT)
    return false;

  pushChainHistory();
  block->eq.resetToDefault();
  bumpChainRevision();
  return true;
}

bool TONE3000Processor::setBlockSpectrumEnabled(const std::string& blockId, bool enabled) {
  juce::ScopedLock lock(chainMutex);
  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type == ChainBlockType::INSERT)
    return false;

  block->spectrum.setEnabled(enabled);
  return true;
}

juce::var TONE3000Processor::getBlockSpectrum(const std::string& blockId) {
  // getSpectrum does the FFT on this (message) thread over a lock-free ring,
  // so the chain lock is only held for the block lookup + analysis.
  juce::ScopedLock lock(chainMutex);
  ChainBlock* block = findBlockById(blockId);
  if (block == nullptr || block->type == ChainBlockType::INSERT)
    return {};

  return block->spectrum.getSpectrum();
}

void TONE3000Processor::disableAllBlockSpectrums() {
  juce::ScopedLock lock(chainMutex);
  for (auto& chain : lanes)
    for (auto& block : chain)
      block->spectrum.setEnabled(false);
}

void TONE3000Processor::setAccessToken(const juce::String& token, const juce::String& apiOrigin) {
  juce::ScopedLock lock(accessTokenMutex);
  accessToken = token;
  accessTokenOrigin = apiOrigin;
  DBG("TONE3000 access token updated (" << token.length() << " chars)");
}

juce::String TONE3000Processor::getAccessToken() const {
  juce::ScopedLock lock(accessTokenMutex);
  return accessToken;
}

// #############################
// NATIVE VST3 EFFECT HOSTING
// #############################

namespace {

class Vst3LatencyListener : public juce::AudioProcessorListener {
public:
  Vst3LatencyListener(ChainBlock& block, std::function<void()> onLatencyChanged)
      : block_(block), onLatencyChanged_(std::move(onLatencyChanged)) {}

  void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override {
    block_.vst3StateDirty.store(true, std::memory_order_relaxed);
  }

  void audioProcessorChanged(juce::AudioProcessor* proc, const ChangeDetails& details) override {
    if (proc == nullptr)
      return;
    block_.vst3StateDirty.store(true, std::memory_order_relaxed);
    if (details.latencyChanged) {
      block_.vst3LatencySamples.store(juce::jmax(0, proc->getLatencySamples()));
      if (onLatencyChanged_)
        onLatencyChanged_();
    }
  }

private:
  ChainBlock& block_;
  std::function<void()> onLatencyChanged_;
};

}  // namespace

bool TONE3000Processor::isVst3HostingEnabled() const {
#if T3K_VST3_HOSTING && JUCE_PLUGINHOST_VST3
  return vst3Host_ != nullptr &&
         (wrapperType == wrapperType_Standalone || wrapperType == wrapperType_Undefined);
#else
  return false;
#endif
}

juce::var TONE3000Processor::getVst3PluginList() const {
  if (vst3Host_ == nullptr)
    return juce::Array<juce::var>();
  return vst3Host_->getPluginsVar(/*effectsOnly=*/true);
}

void TONE3000Processor::startVst3Scan() {
  if (vst3Host_ == nullptr)
    return;
  vst3Host_->startScan([this] { bumpChainRevision(); });
}

void TONE3000Processor::cancelVst3Scan() {
  if (vst3Host_ != nullptr)
    vst3Host_->cancelScan();
}

juce::var TONE3000Processor::getVst3ScanState() const {
  juce::DynamicObject::Ptr obj = new juce::DynamicObject();
  if (vst3Host_ == nullptr) {
    obj->setProperty("scanning", false);
    obj->setProperty("progress", 0.0);
    obj->setProperty("foundCount", 0);
    obj->setProperty("failedCount", 0);
    obj->setProperty("currentPlugin", "");
    obj->setProperty("lastError", "VST3 hosting unavailable");
    obj->setProperty("customFolders", juce::Array<juce::var>());
    return obj.get();
  }
  const auto s = vst3Host_->getScanState();
  obj->setProperty("scanning", s.scanning);
  obj->setProperty("progress", s.progress);
  obj->setProperty("foundCount", s.foundCount);
  obj->setProperty("failedCount", s.failedCount);
  obj->setProperty("currentPlugin", s.currentPlugin);
  obj->setProperty("lastError", s.lastError);
  obj->setProperty("customFolders", s.customFolders);
  return obj.get();
}

bool TONE3000Processor::addVst3SearchFolder(const juce::File& folder) {
  if (vst3Host_ == nullptr)
    return false;
  return vst3Host_->addCustomFolder(folder);
}

bool TONE3000Processor::removeVst3SearchFolder(const juce::File& folder) {
  if (vst3Host_ == nullptr)
    return false;
  return vst3Host_->removeCustomFolder(folder);
}

void TONE3000Processor::setVst3Favorite(const juce::String& identifier, bool favorite) {
  if (vst3Host_ != nullptr)
    vst3Host_->setFavorite(identifier, favorite);
}

void TONE3000Processor::applyVst3MetadataToSummary(ChainBlock& block) {
  juce::DynamicObject::Ptr summary = new juce::DynamicObject();
  summary->setProperty("id", 0);
  summary->setProperty("title", block.vst3Name.isNotEmpty() ? block.vst3Name : "VST3 Effect");
  summary->setProperty("format", "vst3");
  summary->setProperty("gear", "plugin");
  summary->setProperty("local", true);
  summary->setProperty("models", juce::Array<juce::var>());
  if (block.vst3Manufacturer.isNotEmpty()) {
    juce::DynamicObject::Ptr user = new juce::DynamicObject();
    user->setProperty("username", block.vst3Manufacturer);
    summary->setProperty("user", juce::var(user.get()));
  }
  block.toneSummary = juce::var(summary.get());
}

void TONE3000Processor::attachVst3LatencyListener(ChainBlock& block) {
  if (block.vst3Instance == nullptr)
    return;
  if (block.vst3Listener != nullptr)
    block.vst3Instance->removeListener(block.vst3Listener.get());
  block.vst3Listener = std::make_unique<Vst3LatencyListener>(block, [this] {
    triggerAsyncUpdate();
  });
  block.vst3Instance->addListener(block.vst3Listener.get());
}

void TONE3000Processor::prepareVst3Block(ChainBlock& block) {
  const int baseBlockSize = juce::jmax(1, chainBaseBlockSize());
  block.vst3BaseRateIsland.prepare(chainOversampleFactor.load(), baseBlockSize);

  if (block.vst3Instance == nullptr) {
    block.vst3LatencySamples.store(0);
    return;
  }

  const int numIn = juce::jmax(1, block.vst3Instance->getTotalNumInputChannels());
  const int numOut = juce::jmax(1, block.vst3Instance->getTotalNumOutputChannels());
  const int scratchCh = juce::jmax(2, juce::jmax(numIn, numOut));
  block.vst3NumInChannels = numIn;
  block.vst3NumOutChannels = numOut;
  block.vst3Scratch.setSize(scratchCh, baseBlockSize, false, true, true);
  block.vst3MidiBuffer.ensureSize(2048);

  block.vst3Instance->setRateAndBufferSizeDetails(kChainBaseSampleRate, baseBlockSize);
  block.vst3Instance->prepareToPlay(kChainBaseSampleRate, baseBlockSize);
  block.vst3LatencySamples.store(juce::jmax(0, block.vst3Instance->getLatencySamples()));
}

void TONE3000Processor::refreshVst3LatencyCompensation() {
  const auto laneLatencyBase = [](const Lane& current) {
    int sum = 0;
    for (const auto& block : current)
      if (block && block->type == ChainBlockType::VST3 && block->loaded &&
          block->enabled && block->vst3Instance != nullptr)
        sum += juce::jmax(0, block->vst3LatencySamples.load());
    return sum;
  };

  const auto routeLatency = [&](ChainSide home) {
    if (!branchFor(home).active)
      return laneLatencyBase(lane(home));
    const int head = laneLatencyBase(lane(routeHeadSide(home)));
    const int main = laneLatencyBase(lane(home));
    const int parallel = laneLatencyBase(lane(routeParallelSide(home)));
    const int tail = mergeFor(home).active
                         ? laneLatencyBase(lane(routeTailSide(home)))
                         : 0;
    return head + std::max(main, parallel) + tail;
  };

  // Plugin latency is reported in base-rate samples, whereas these rings
  // process the oversampled chain buffers. Convert before comparing/applying
  // the per-lane and final Left/Right compensation.
  const int oversampleFactor = juce::jmax(1, chainOversampleFactor.load());
  const auto toChainSamples = [oversampleFactor](int baseRateSamples) {
    return vst3_latency_compensation::toChainSamples(baseRateSamples, oversampleFactor);
  };
  const auto setPairDelays = [](int mainLatency, int parallelLatency,
                                LaneDelayLine& mainDelay,
                                LaneDelayLine& parallelDelay) {
    mainDelay.setDelay(juce::jmax(0, parallelLatency - mainLatency));
    parallelDelay.setDelay(juce::jmax(0, mainLatency - parallelLatency));
  };

  if (chainBranch.active) {
    const int main = laneLatencyBase(lane(ChainSide::Left));
    const int parallel = laneLatencyBase(lane(ChainSide::Parallel));
    setPairDelays(toChainSamples(main), toChainSamples(parallel),
                  vst3CompDelayL, vst3CompDelayR);
    setPairDelays(toChainSamples(main), toChainSamples(parallel),
                  vst3CompDelayMonoL, vst3CompDelayMonoR);
  } else {
    vst3CompDelayL.setDelay(0);
    vst3CompDelayR.setDelay(0);
    vst3CompDelayMonoL.setDelay(0);
    vst3CompDelayMonoR.setDelay(0);
  }

  if (chainBranchRight.active) {
    const int mainRight = laneLatencyBase(lane(ChainSide::Right));
    const int parallelRight = laneLatencyBase(lane(ChainSide::ParallelRight));
    setPairDelays(toChainSamples(mainRight), toChainSamples(parallelRight),
                  vst3CompDelayMainRight, vst3CompDelayParallelRight);
    setPairDelays(toChainSamples(mainRight), toChainSamples(parallelRight),
                  vst3CompDelayMainRight2, vst3CompDelayParallelRight2);
  } else {
    vst3CompDelayMainRight.setDelay(0);
    vst3CompDelayParallelRight.setDelay(0);
    vst3CompDelayMainRight2.setDelay(0);
    vst3CompDelayParallelRight2.setDelay(0);
  }

  const bool stereo = stereoEnabled.load();
  const int leftLatency = routeLatency(ChainSide::Left);
  const int rightLatency = routeLatency(ChainSide::Right);
  if (stereo) {
    vst3CompDelayOther.setDelay(toChainSamples(juce::jmax(0, rightLatency - leftLatency)));
    vst3CompDelaySelected.setDelay(toChainSamples(juce::jmax(0, leftLatency - rightLatency)));
  } else {
    vst3CompDelayOther.setDelay(0);
    vst3CompDelaySelected.setDelay(0);
  }

  const ChainSide monoHome =
      chainBranchRight.active && !chainBranch.active ? ChainSide::Right : ChainSide::Left;
  const int totalBase = stereo ? std::max(leftLatency, rightLatency)
                               : routeLatency(monoHome);
  const double ratio = hostSampleRate > 0.0
                           ? hostSampleRate / kChainBaseSampleRate
                           : 1.0;
  vst3TotalLatencyHostSamples.store(static_cast<int>(std::lround(totalBase * ratio)));
}

int TONE3000Processor::computeVst3LatencySamples() const {
  return vst3TotalLatencyHostSamples.load();
}

void TONE3000Processor::captureVst3StatesUnderLock() {
  for (const auto& l : lanes) {
    for (const auto& b : l) {
      if (b && b->type == ChainBlockType::VST3 && b->vst3Instance != nullptr) {
        juce::MemoryBlock state;
        try {
          b->vst3Instance->getStateInformation(state);
          b->vst3StateData = std::move(state);
          b->vst3StateDirty.store(false, std::memory_order_relaxed);
        } catch (...) {
          juce::Logger::writeToLog("[VST3] Failed to capture state for '" + b->vst3Name + "'");
        }
      }
    }
  }
}

void TONE3000Processor::closeAndReleaseVst3Block(std::unique_ptr<ChainBlock> block) {
  if (block == nullptr)
    return;
  if (block->type == ChainBlockType::VST3) {
    if (vst3Host_ != nullptr)
      vst3Host_->closeEditor(block->id);
    block->vst3EditorOpen.store(false);
    if (block->vst3Instance != nullptr && block->vst3Listener != nullptr) {
      block->vst3Instance->removeListener(block->vst3Listener.get());
      block->vst3Listener.reset();
    }
  }
  block.reset();
}

std::string TONE3000Processor::loadVst3Plugin(const juce::String& identifier,
                                              const std::string& targetInsertId) {
  if (vst3Host_ == nullptr)
    return {};

  t3k::vst3::PluginEntry entry;
  if (!vst3Host_->findByIdentifier(identifier, entry)) {
    juce::Logger::writeToLog("[VST3] Cannot load unknown plugin: " + identifier);
    return {};
  }

  juce::String error;
  const int baseBlock = juce::jmax(1, chainBaseBlockSize());
  auto instance = vst3Host_->createInstance(entry, kChainBaseSampleRate, baseBlock, error);
  if (instance == nullptr) {
    juce::Logger::writeToLog("[VST3] Failed to load '" + entry.name + "': " + error);
    return {};
  }

  auto block = std::make_unique<ChainBlock>(juce::Uuid().toString().toStdString(),
                                            ChainBlockType::VST3);
  block->vst3Identifier = entry.identifier;
  block->vst3Name = entry.name;
  block->vst3Manufacturer = entry.manufacturer;
  block->vst3Version = entry.version;
  block->vst3Category = entry.category;
  block->vst3FilePath = entry.filePath;
  block->vst3PluginXml = entry.pluginXml;
  block->vst3HasEditor = instance->hasEditor();
  block->vst3Missing = false;
  block->vst3Error.clear();
  block->vst3Instance = std::move(instance);
  block->vst3StateDirty.store(false, std::memory_order_relaxed);
  block->loaded = true;
  block->loadFailed = false;
  block->modelLoading = false;
  block->enabled = true;
  block->mixNormalized = 1.0f;
  applyVst3MetadataToSummary(*block);
  attachVst3LatencyListener(*block);

  std::string newId;
  {
    juce::ScopedLock lock(chainMutex);
    prepareVst3Block(*block);
    prepareBlockForChainRate(*block);
    const double chainRate = chainSampleRate();
    block->inputGainSmoother.reset(chainRate, 0.05f);
    block->outputGainSmoother.reset(chainRate, 0.05f);
    block->mixSmoother.reset(chainRate, 0.05f);
    block->inputGainSmoother.setCurrentAndTargetValue(1.0f);
    block->outputGainSmoother.setCurrentAndTargetValue(1.0f);
    block->mixSmoother.setCurrentAndTargetValue(1.0f);
    block->wetFadeGain.reset(chainRate, kWetFadeSeconds);
    block->wetFadeGain.setCurrentAndTargetValue(0.0f);
    block->swapWetMuteGain.reset(chainRate, kSwitchFadeSeconds);
    block->swapWetMuteGain.setCurrentAndTargetValue(1.0f);

    pushChainHistory();
    ChainBlock& placed = placeToneBlock(std::move(block), targetInsertId);
    newId = placed.id;
    alignLaneLengths();
    refreshVst3LatencyCompensation();
    bumpChainRevision();
  }

  updateLatency();
  return newId;
}

bool TONE3000Processor::swapVst3Plugin(const std::string& blockId,
                                       const juce::String& identifier) {
  if (vst3Host_ == nullptr)
    return false;

  t3k::vst3::PluginEntry entry;
  if (!vst3Host_->findByIdentifier(identifier, entry))
    return false;

  juce::String error;
  const int baseBlock = juce::jmax(1, chainBaseBlockSize());
  auto newInstance = vst3Host_->createInstance(entry, kChainBaseSampleRate, baseBlock, error);
  if (newInstance == nullptr) {
    juce::Logger::writeToLog("[VST3] Swap failed for '" + entry.name + "': " + error);
    return false;
  }

  vst3Host_->closeEditor(blockId);
  requestSwapFadeAndWait(blockId, true);

  std::unique_ptr<juce::AudioPluginInstance> oldInstance;
  std::unique_ptr<juce::AudioProcessorListener> oldListener;
  {
    juce::ScopedLock lock(chainMutex);
    ChainBlock* block = findBlockById(blockId);
    if (block == nullptr || block->type != ChainBlockType::VST3)
      return false;

    pushChainHistory();
    if (block->vst3Instance != nullptr && block->vst3Listener != nullptr)
      block->vst3Instance->removeListener(block->vst3Listener.get());
    oldInstance = std::move(block->vst3Instance);
    oldListener = std::move(block->vst3Listener);

    block->vst3Identifier = entry.identifier;
    block->vst3Name = entry.name;
    block->vst3Manufacturer = entry.manufacturer;
    block->vst3Version = entry.version;
    block->vst3Category = entry.category;
    block->vst3FilePath = entry.filePath;
    block->vst3PluginXml = entry.pluginXml;
    block->vst3StateData.reset();
    block->vst3HasEditor = newInstance->hasEditor();
    block->vst3Missing = false;
    block->vst3Error.clear();
    block->vst3EditorOpen.store(false);
    block->vst3Instance = std::move(newInstance);
    block->vst3StateDirty.store(false, std::memory_order_relaxed);
    block->loaded = true;
    block->loadFailed = false;
    block->modelLoading = false;
    block->swapFadePending.store(false);
    applyVst3MetadataToSummary(*block);
    attachVst3LatencyListener(*block);
    prepareVst3Block(*block);
    refreshVst3LatencyCompensation();
    bumpChainRevision();
  }

  oldListener.reset();
  oldInstance.reset();
  updateLatency();
  return true;
}

bool TONE3000Processor::reloadVst3Plugin(const std::string& blockId) {
  if (vst3Host_ == nullptr)
    return false;

  juce::String id, xml, filePath;
  juce::MemoryBlock stateCopy;
  {
    juce::ScopedLock lock(chainMutex);
    ChainBlock* block = findBlockById(blockId);
    if (block == nullptr || block->type != ChainBlockType::VST3)
      return false;
    id = block->vst3Identifier;
    xml = block->vst3PluginXml;
    filePath = block->vst3FilePath;
    stateCopy = block->vst3StateData;
  }

  bool missing = false;
  juce::String error;
  const int baseBlock = juce::jmax(1, chainBaseBlockSize());
  auto instance = vst3Host_->createInstanceByIdentifier(
      id, xml, filePath, kChainBaseSampleRate, baseBlock, missing, error);

  if (instance == nullptr) {
    juce::ScopedLock lock(chainMutex);
    if (ChainBlock* block = findBlockById(blockId)) {
      block->loaded = false;
      block->modelLoading = false;
      block->loadFailed = true;
      block->vst3Missing = missing;
      block->vst3Error = error;
      bumpChainRevision();
    }
    juce::Logger::writeToLog("[VST3] Reload failed for block " + juce::String(blockId) + ": " +
                             error);
    return false;
  }

  if (stateCopy.getSize() > 0) {
    try {
      instance->setStateInformation(stateCopy.getData(), static_cast<int>(stateCopy.getSize()));
    } catch (...) {
      juce::Logger::writeToLog("[VST3] Failed to restore state for '" + instance->getName() + "'");
    }
  }

  vst3Host_->closeEditor(blockId);
  std::unique_ptr<juce::AudioPluginInstance> oldInstance;
  std::unique_ptr<juce::AudioProcessorListener> oldListener;
  {
    juce::ScopedLock lock(chainMutex);
    ChainBlock* block = findBlockById(blockId);
    if (block == nullptr || block->type != ChainBlockType::VST3)
      return false;

    if (block->vst3Instance != nullptr && block->vst3Listener != nullptr)
      block->vst3Instance->removeListener(block->vst3Listener.get());
    oldInstance = std::move(block->vst3Instance);
    oldListener = std::move(block->vst3Listener);

    block->vst3HasEditor = instance->hasEditor();
    block->vst3Missing = false;
    block->vst3Error.clear();
    block->vst3Instance = std::move(instance);
    block->loaded = true;
    block->loadFailed = false;
    block->modelLoading = false;
    block->swapFadePending.store(false);
    applyVst3MetadataToSummary(*block);
    attachVst3LatencyListener(*block);
    prepareVst3Block(*block);
    // The instance has just been restored from its saved slot state. Any
    // notifications raised while preparing it are not user edits.
    block->vst3StateDirty.store(false, std::memory_order_relaxed);
    refreshVst3LatencyCompensation();
    bumpChainRevision();
    if (quickSlotBaselineRefreshPending)
      refreshQuickSlotActiveRevision();
  }

  oldListener.reset();
  oldInstance.reset();
  updateLatency();
  return true;
}

bool TONE3000Processor::openVst3Editor(const std::string& blockId) {
  if (vst3Host_ == nullptr)
    return false;

  juce::AudioPluginInstance* instance = nullptr;
  juce::String title;
  {
    juce::ScopedLock lock(chainMutex);
    ChainBlock* block = findBlockById(blockId);
    if (block == nullptr || block->type != ChainBlockType::VST3 || block->vst3Instance == nullptr)
      return false;
    instance = block->vst3Instance.get();
    title = block->vst3Name.isNotEmpty() ? block->vst3Name : instance->getName();
  }

  const bool opened = vst3Host_->openEditor(blockId, title, instance, [this, blockId] {
    juce::ScopedLock lock(chainMutex);
    if (ChainBlock* block = findBlockById(blockId)) {
      block->vst3EditorOpen.store(false);
      bumpChainRevision();
      if (quickSlotBaselineRefreshPending || quickSlotActiveRevisionValid)
        refreshQuickSlotActiveRevision();
    }
  });
  if (opened) {
    juce::ScopedLock lock(chainMutex);
    if (ChainBlock* block = findBlockById(blockId)) {
      block->vst3EditorOpen.store(true);
      bumpChainRevision();
    }
  }
  return opened;
}

bool TONE3000Processor::queueHideVst3Editor(const std::string& blockId) {
  if (vst3Host_ == nullptr)
    return false;

  // Queue the native window operation, but mark the block as no longer
  // editor-open now so the outgoing rig can qualify for Quick Slot parking.
  const bool queued = vst3Host_->hideEditorAsync(blockId);
  if (queued) {
    juce::ScopedLock lock(chainMutex);
    if (ChainBlock* block = findBlockById(blockId)) {
      block->vst3EditorOpen.store(false);
      bumpChainRevision();
      if (quickSlotBaselineRefreshPending || quickSlotActiveRevisionValid)
        refreshQuickSlotActiveRevision();
    }
  }
  return queued;
}

bool TONE3000Processor::closeVst3Editor(const std::string& blockId) {
  if (vst3Host_ == nullptr)
    return false;
  const bool closed = vst3Host_->closeEditor(blockId);
  if (closed) {
    juce::ScopedLock lock(chainMutex);
    if (ChainBlock* block = findBlockById(blockId)) {
      block->vst3EditorOpen.store(false);
      bumpChainRevision();
      if (quickSlotBaselineRefreshPending || quickSlotActiveRevisionValid)
        refreshQuickSlotActiveRevision();
    }
  }
  return closed;
}

void TONE3000Processor::closeAllVst3Editors() {
  if (vst3Host_ == nullptr)
    return;

  // The batch uses a temporary editor too; stop it before dismissing every
  // hosted window so its instance is released cleanly and it cannot continue.
  vst3Host_->cancelThumbnailCaptureBatch();
  vst3Host_->closeAllEditors();

  bool stateChanged = false;
  {
    juce::ScopedLock lock(chainMutex);
    for (auto& laneBlocks : lanes) {
      for (auto& block : laneBlocks) {
        if (block != nullptr && block->vst3EditorOpen.exchange(false))
          stateChanged = true;
      }
    }
    if (stateChanged) {
      bumpChainRevision();
      if (quickSlotBaselineRefreshPending || quickSlotActiveRevisionValid)
        refreshQuickSlotActiveRevision();
    }
  }
}

juce::Image TONE3000Processor::getVst3Thumbnail(const juce::String& identifier) const {
  if (vst3Host_ == nullptr)
    return {};
  return vst3Host_->getThumbnail(identifier);
}

void TONE3000Processor::deleteVst3Thumbnail(const juce::String& identifier) {
  if (vst3Host_ != nullptr)
    vst3Host_->deleteThumbnail(identifier);
}

bool TONE3000Processor::isVst3EditorOpen(const std::string& blockId) const {
  return vst3Host_ != nullptr && vst3Host_->isEditorOpen(blockId);
}
