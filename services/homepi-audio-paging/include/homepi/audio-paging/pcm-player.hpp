#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace homepi::audio_paging {

/** Lazy ALSA playback wrapper for paging DAC output. */
class PcmPlayer {
 public:
  /** Creates player bound to the paging ALSA device. */
  explicit PcmPlayer(std::string alsa_device);

  /** Sets ALSA card index used to pick a hardware device and normalize volume. */
  void set_alsa_card_index(int card_index);

  /**
   * Plays signed 16-bit mono PCM.
   * Resamples with SOXR when the DAC rate differs from the voice rate.
   * @param pcm Raw S16_LE mono samples.
   * @param sample_rate_hz Voice sample rate.
   * @param detail Receives the ALSA or aplay error text on failure.
   * @returns True when playback finishes.
   */
  bool play_pcm(const std::vector<std::uint8_t>& pcm, int sample_rate_hz, std::string* detail);

  /** Plays a wav file via aplay (used by chimes). */
  bool play_wav_file(const std::string& wav_path);

  /**
   * Returns the configured ALSA playback device.
   * @returns Device string such as plug:AudioPaging.
   */
  std::string alsa_device() const;

  /** Returns true while playback is active. */
  bool is_open() const;

  /** Sets callbacks fired when playback opens and closes the DAC. */
  void set_state_callbacks(std::function<void()> on_open, std::function<void()> on_close);

 private:
  bool run_aplay(const std::string& command);
  std::string playback_device() const;
  int output_rate_for(int voice_rate) const;
  std::vector<std::uint8_t> resample(const std::vector<std::uint8_t>& pcm, int from_rate,
                                     int to_rate, std::string* detail) const;

  std::string alsa_device_;
  int alsa_card_index_ = -1;
  bool open_ = false;
  std::function<void()> on_open_;
  std::function<void()> on_close_;
};

}  // namespace homepi::audio_paging
