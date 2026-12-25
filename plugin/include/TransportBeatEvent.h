#pragma once

// A beat emitted by the host-rate transport for one audio callback.
// sampleOffset is relative to the beginning of that callback.
struct TransportBeatEvent {
  int sampleOffset = 0;
  bool isDownbeat = false;
  bool isCountIn = false;
};
