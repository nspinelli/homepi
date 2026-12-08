#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace homepi::audio_paging {

/** In-memory PCM produced by the resident Piper process. */
struct PiperOutput {
  /** Signed 16-bit little-endian mono samples. */
  std::vector<std::uint8_t> pcm;
  /** Sample rate declared by the voice config. */
  int sample_rate_hz = 22050;
};

/** Details from the most recent Piper failure. */
struct PiperFailure {
  /** Child exit code, or 0 when the process is still running. */
  int exit_code = 0;
  /** Tail of Piper stderr. */
  std::string stderr_tail;
  /** Voice model path used for the attempt. */
  std::string voice_model;
  /** Short reason such as piper_failed. */
  std::string message;
};

/**
 * Keeps one Piper process loaded and synthesizes speech into memory.
 */
class PiperWorker {
 public:
  /**
   * Creates a worker manager.
   * @param piper_binary Executable path for piper.
   * @param default_voice_model Default ONNX path.
   * @param default_voice_config Default voice JSON config path.
   */
  PiperWorker(std::string piper_binary, std::string default_voice_model,
              std::string default_voice_config);
  ~PiperWorker();

  PiperWorker(const PiperWorker&) = delete;
  PiperWorker& operator=(const PiperWorker&) = delete;

  /**
   * Starts or restarts the resident Piper process for a voice.
   * @param voice_model_path Voice ONNX path.
   * @param voice_config_path Voice config JSON path.
   * @returns True when the process is loaded and waiting for text.
   */
  bool warm(const std::string& voice_model_path, const std::string& voice_config_path);

  /** Stops the resident Piper process. */
  void cool_down();

  /**
   * Returns true when a Piper process is loaded.
   * @returns Warm state.
   */
  bool is_warm() const;

  /**
   * Returns the loaded voice model path.
   * @returns Model path.
   */
  std::string loaded_voice_model() const;

  /**
   * Returns the last synthesis or warm failure.
   * @returns Failure details. Fields are empty after a successful synthesis.
   */
  PiperFailure last_failure() const;

  /**
   * Synthesizes speech with the resident Piper process.
   * @param text Input text to synthesize.
   * @param voice_model_path Voice ONNX path.
   * @param voice_config_path Voice config JSON path.
   * @param keep_debug_copy When true, also writes a raw PCM file under /tmp.
   * @returns PCM bytes, or nullopt when synthesis fails.
   */
  std::optional<PiperOutput> synthesize(const std::string& text, const std::string& voice_model_path,
                                        const std::string& voice_config_path, bool keep_debug_copy);

 private:
  bool start_process(const std::string& model, const std::string& config);
  void stop_process();
  bool process_alive();
  void append_stderr(std::string_view chunk);
  int read_sample_rate(const std::string& config_path) const;

  std::string piper_binary_;
  std::string default_voice_model_;
  std::string default_voice_config_;
  std::string loaded_voice_model_;
  std::string loaded_voice_config_;
  int sample_rate_hz_ = 22050;
  bool warm_ = false;
  int pid_ = -1;
  int stdin_fd_ = -1;
  int stdout_fd_ = -1;
  int stderr_fd_ = -1;
  PiperFailure last_failure_;
  mutable std::mutex mutex_;
};

}  // namespace homepi::audio_paging
