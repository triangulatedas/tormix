#pragma once
// A test tone: a sine with short fades in and out (no clicks), for checking where audio
// goes. Realtime-safe; pure, tested.

namespace tormix::audio {

double dbToGain(double db);

class Tone {
 public:
  Tone(double rate, double hz, double dbfs, double seconds, double fadeSeconds = 0.02);
  // Adds the next `frames` frames to both outputs of the pair starting at `first`
  // (interleaved, `channels` wide). Nothing once done().
  void render(float* out, int channels, int frames, int first);
  [[nodiscard]] bool done() const { return pos_ >= length_; }

 private:
  double step_;    // radians per frame
  double gain_;
  long length_;    // frames
  long fade_;      // frames
  long pos_ = 0;
  double phase_ = 0.0;
};

}  // namespace tormix::audio
