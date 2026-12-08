#include "homepi/audio-paging/dac-volume.hpp"
#include "homepi/audio-paging/pcm-player.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sstream>

#if defined(HOMEPI_AUDIO_PAGING_HAS_ALSA)
#include <alsa/asoundlib.h>
#endif

#if defined(HOMEPI_AUDIO_PAGING_HAS_SOXR)
#include <soxr.h>
#endif

namespace homepi::audio_paging {

namespace {

bool write_all(int fd, const std::uint8_t* data, std::size_t size) {
  std::size_t offset = 0;
  while (offset < size) {
    const ssize_t written = write(fd, data + offset, size - offset);
    if (written < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    if (written == 0) {
      return false;
    }
    offset += static_cast<std::size_t>(written);
  }
  return true;
}

}  // namespace

PcmPlayer::PcmPlayer(std::string alsa_device) : alsa_device_(std::move(alsa_device)) {}

void PcmPlayer::set_alsa_card_index(int card_index) { alsa_card_index_ = card_index; }

std::string PcmPlayer::alsa_device() const { return alsa_device_; }

bool PcmPlayer::run_aplay(const std::string& command) {
  if (alsa_card_index_ >= 0) {
    ensure_dac_playback_volume(alsa_card_index_);
  }
  open_ = true;
  if (on_open_) {
    on_open_();
  }
  const int rc = std::system(command.c_str());
  open_ = false;
  if (on_close_) {
    on_close_();
  }
  return rc == 0;
}

std::string PcmPlayer::playback_device() const {
  if (alsa_card_index_ >= 0) {
    return "hw:" + std::to_string(alsa_card_index_) + ",0";
  }
  return alsa_device_;
}

int PcmPlayer::output_rate_for(int voice_rate) const {
#if defined(HOMEPI_AUDIO_PAGING_HAS_ALSA)
  if (alsa_card_index_ < 0 || voice_rate <= 0) {
    return voice_rate;
  }
  const std::string device = playback_device();
  snd_pcm_t* handle = nullptr;
  if (snd_pcm_open(&handle, device.c_str(), SND_PCM_STREAM_PLAYBACK, 0) < 0) {
    return voice_rate;
  }
  const int candidates[] = {voice_rate, 48000, 44100, 22050, 16000};
  int chosen = voice_rate;
  for (const int candidate : candidates) {
    snd_pcm_hw_params_t* params = nullptr;
    snd_pcm_hw_params_alloca(&params);
    snd_pcm_hw_params_any(handle, params);
    snd_pcm_hw_params_set_access(handle, params, SND_PCM_ACCESS_RW_INTERLEAVED);
    snd_pcm_hw_params_set_format(handle, params, SND_PCM_FORMAT_S16_LE);
    snd_pcm_hw_params_set_channels(handle, params, 1);
    unsigned int rate = static_cast<unsigned int>(candidate);
    if (snd_pcm_hw_params_set_rate(handle, params, rate, 0) >= 0 &&
        snd_pcm_hw_params(handle, params) >= 0) {
      chosen = candidate;
      break;
    }
  }
  snd_pcm_close(handle);
  return chosen;
#else
  return voice_rate;
#endif
}

std::vector<std::uint8_t> PcmPlayer::resample(const std::vector<std::uint8_t>& pcm, int from_rate,
                                              int to_rate, std::string* detail) const {
  if (from_rate == to_rate) {
    return pcm;
  }
#if defined(HOMEPI_AUDIO_PAGING_HAS_SOXR)
  const std::size_t in_frames = pcm.size() / sizeof(std::int16_t);
  const std::size_t out_frames =
      static_cast<std::size_t>((static_cast<double>(in_frames) * to_rate) / from_rate) + 32;
  std::vector<std::uint8_t> output(out_frames * sizeof(std::int16_t));
  size_t done = 0;
  const soxr_io_spec_t io = soxr_io_spec(SOXR_INT16_I, SOXR_INT16_I);
  const soxr_quality_spec_t quality = soxr_quality_spec(SOXR_HQ, 0);
  const soxr_error_t error = soxr_oneshot(
      from_rate, to_rate, 1, pcm.data(), in_frames, nullptr, output.data(), out_frames, &done,
      &io, &quality, nullptr);
  if (error != nullptr) {
    if (detail != nullptr) {
      *detail = error;
    }
    return {};
  }
  output.resize(done * sizeof(std::int16_t));
  return output;
#else
  if (detail != nullptr) {
    *detail = "libsoxr unavailable for paging resample";
  }
  (void)pcm;
  return {};
#endif
}

bool PcmPlayer::play_pcm(const std::vector<std::uint8_t>& pcm, int sample_rate_hz,
                         std::string* detail) {
  if (pcm.empty() || sample_rate_hz <= 0) {
    if (detail != nullptr) {
      *detail = "empty pcm";
    }
    return false;
  }
  const int output_rate = output_rate_for(sample_rate_hz);
  std::vector<std::uint8_t> samples = pcm;
  if (output_rate != sample_rate_hz) {
    samples = resample(pcm, sample_rate_hz, output_rate, detail);
    if (samples.empty()) {
      return false;
    }
  }

  if (alsa_card_index_ >= 0) {
    ensure_dac_playback_volume(alsa_card_index_);
  }

  int stdin_pipe[2]{-1, -1};
  int stderr_pipe[2]{-1, -1};
  if (pipe(stdin_pipe) != 0 || pipe(stderr_pipe) != 0) {
    if (detail != nullptr) {
      *detail = "aplay pipe failed";
    }
    return false;
  }
  const pid_t child = fork();
  if (child < 0) {
    if (detail != nullptr) {
      *detail = "aplay fork failed";
    }
    return false;
  }
  if (child == 0) {
    dup2(stdin_pipe[0], STDIN_FILENO);
    dup2(stderr_pipe[1], STDERR_FILENO);
    close(stdin_pipe[0]);
    close(stdin_pipe[1]);
    close(stderr_pipe[0]);
    close(stderr_pipe[1]);
    const std::string device = playback_device();
    const std::string rate = std::to_string(output_rate);
    execlp("aplay", "aplay", "-q", "-D", device.c_str(), "-t", "raw", "-f", "S16_LE", "-r",
           rate.c_str(), "-c", "1", static_cast<char*>(nullptr));
    _exit(127);
  }

  close(stdin_pipe[0]);
  close(stderr_pipe[1]);
  open_ = true;
  if (on_open_) {
    on_open_();
  }
  const bool wrote = write_all(stdin_pipe[1], samples.data(), samples.size());
  close(stdin_pipe[1]);

  std::string errors;
  std::array<char, 512> buffer{};
  while (true) {
    const ssize_t count = read(stderr_pipe[0], buffer.data(), buffer.size());
    if (count > 0) {
      errors.append(buffer.data(), static_cast<std::size_t>(count));
      continue;
    }
    break;
  }
  close(stderr_pipe[0]);

  int status = 0;
  waitpid(child, &status, 0);
  open_ = false;
  if (on_close_) {
    on_close_();
  }
  const int exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
  if (!wrote || exit_code != 0) {
    if (detail != nullptr) {
      std::ostringstream message;
      message << "aplay_failed exit=" << exit_code;
      if (!errors.empty()) {
        message << " stderr=" << errors;
      }
      *detail = message.str();
    }
    return false;
  }
  return true;
}

bool PcmPlayer::play_wav_file(const std::string& wav_path) {
  const std::string command = "aplay -q -D \"" + alsa_device_ + "\" \"" + wav_path + "\"";
  return run_aplay(command);
}

bool PcmPlayer::is_open() const { return open_; }

void PcmPlayer::set_state_callbacks(std::function<void()> on_open, std::function<void()> on_close) {
  on_open_ = std::move(on_open);
  on_close_ = std::move(on_close);
}

}  // namespace homepi::audio_paging
