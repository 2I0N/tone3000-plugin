#pragma once
#include <juce_audio_basics/juce_audio_basics.h>

#include "ImageGains.h"
#include "StereoOffset.h"

/**
 * Audio-thread mixer used at a channel-local parallel join. Both inputs are
 * versions of the same selected source channel: Main and Parallel. The
 * selected channel is mixed back in place; a second instance handles the
 * second internal channel of a mono chain when a stereo-capable block has
 * produced one.
 *
 * The parallel-path law is a linear crossfade. At centre, each path is 0.5;
 * identical paths therefore reconstruct unity. The optional fractional
 * delay and polarity inversion are applied to Parallel before the sum, as
 * produced by the route-specific Auto Align measurement.
 *
 * All four matrix gains use 20 ms smoothers. The implementation is audio-
 * thread-only after prepare(): no allocation and no locking in process().
 */
struct MergeMixerParams {
  float balance = 0.5f;  // outputBalance, normalized; 0.5 = centered
  float outputGainDb = 0.0f;  // Shared tail level after the two-chain matrix.
  float panLeft = 0.0f;  // chainPanLeft / chainPanRight; 0 = hard left
  float panRight = 1.0f;
  bool soloLeft = false;
  bool soloRight = false;
  bool invertLeft = false;
  bool invertRight = false;
  bool alignEnabled = false;
  float alignOffset = 0.5f;  // alignOffset, normalized bipolar; 0.5 = 0 ms
  bool stereoBus = false;    // false: mono law, pans inert
  bool parallelPaths = false; // true: linear main/parallel crossfade (unity at centre)
};

class MergeMixer {
public:
  void prepare(double chainSampleRate, int maxBlockSize) {
    aligner.prepare(chainSampleRate, maxBlockSize);
    for (auto* gain : {&gainLtoL, &gainLtoR, &gainRtoL, &gainRtoR})
      gain->reset(chainSampleRate, kGainRampSeconds);
    outputGain.reset(chainSampleRate, kGainRampSeconds);
    snapTo({});
  }

  /** Jump straight to `params`: gains land without a ramp and the aligner
      restarts from idle. Only safe while the chain output is silent (the
      chain-edit fade that covers every merge set / clear / restore). */
  void snapTo(const MergeMixerParams& params) {
    const auto g = gainsFor(params);
    gainLtoL.setCurrentAndTargetValue(g.lToL);
    gainLtoR.setCurrentAndTargetValue(g.lToR);
    gainRtoL.setCurrentAndTargetValue(g.rToL);
    gainRtoR.setCurrentAndTargetValue(g.rToR);
    outputGain.setCurrentAndTargetValue(
        juce::Decibels::decibelsToGain(params.outputGainDb));
    aligner.forceIdle();
  }

  /** Mixes the two chain signals in place: on return `left` and `right` hold
      the bus the tail processes (the same signal on both when the bus is
      mono). `numSamples` must not exceed the prepared block size. */
  void process(float* left, float* right, int numSamples, const MergeMixerParams& params) {
    aligner.setTarget(StereoOffsetParams::fromNormalized(params.alignOffset),
                      params.alignEnabled);
    if (aligner.isRunning()) {
      float* chains[2] = {left, right};
      juce::AudioBuffer<float> pair(chains, 2, numSamples);
      aligner.process(pair);
    }

    const auto g = gainsFor(params);
    gainLtoL.setTargetValue(g.lToL);
    gainLtoR.setTargetValue(g.lToR);
    gainRtoL.setTargetValue(g.rToL);
    gainRtoR.setTargetValue(g.rToR);
    outputGain.setTargetValue(juce::Decibels::decibelsToGain(params.outputGainDb));
    for (int i = 0; i < numSamples; ++i) {
      const float chainL = left[i];
      const float chainR = right[i];
      const float lToL = gainLtoL.getNextValue(), rToL = gainRtoL.getNextValue();
      const float lToR = gainLtoR.getNextValue(), rToR = gainRtoR.getNextValue();
      const float mergeGain = outputGain.getNextValue();
      const float busL = (chainL * lToL + chainR * rToL) * mergeGain;
      // Equal rows are one signal: the right side takes the left's value
      // rather than a second sum, which a compiler may round differently
      // (it is free to fuse either product into the add).
      const bool oneSignal = lToR == lToL && rToR == rToL;
      left[i] = busL;
      right[i] = oneSignal ? busL
                           : (chainL * lToR + chainR * rToR) * mergeGain;
    }
  }

  /** Correlation of the two aligned chains just before the mix (-1..1), for
      the align panel's meter; 1 while Align is off. Readable from any
      thread. */
  float correlation() const { return aligner.correlation(); }

private:
  static ImageGains gainsFor(const MergeMixerParams& p) {
    if (p.parallelPaths) {
      const float parallel = juce::jlimit(0.0f, 1.0f, p.balance);
      const float main = 1.0f - parallel;
      const float parallelPolarity = p.invertRight ? -1.0f : 1.0f;
      // This is a linear crossfade, not the old stereo-bus mono fold.
      // Identical main/parallel signals therefore sum to unity at every
      // balance position, including either extreme. Auto Align's polarity
      // result is applied to the parallel route before the sum.
      const float parallelGain = parallel * parallelPolarity;
      return {main, main, parallelGain, parallelGain};
    }
    return imageMatrixGains(p.stereoBus, !p.stereoBus, p.balance, p.panLeft, p.panRight,
                            p.soloLeft, p.soloRight, p.invertLeft, p.invertRight);
  }

  static constexpr double kGainRampSeconds = 0.02;

  StereoOffset aligner;
  juce::LinearSmoothedValue<float> gainLtoL{0.5f};
  juce::LinearSmoothedValue<float> gainLtoR{0.5f};
  juce::LinearSmoothedValue<float> gainRtoL{0.5f};
  juce::LinearSmoothedValue<float> gainRtoR{0.5f};
  juce::LinearSmoothedValue<float> outputGain{1.0f};
};
