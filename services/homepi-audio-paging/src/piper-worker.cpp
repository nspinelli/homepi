#include "homepi/audio-paging/piper-worker.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <string_view>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

namespace fs = std::filesystem;

namespace homepi::audio_paging {

namespace {

constexpr int kWarmIdleMs = 300;
constexpr int kSynthTimeoutMs = 15000;
constexpr std::size_t kStderrLimit = 800;

void set_nonblocking(int fd) {
  const int flags = fcntl(fd, F_GETFL, 0);
  if (flags >= 0) {
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  }
}

bool write_all(int fd, const std::string& data) {
  std::size_t offset = 0;
  while (offset < data.size()) {
    const ssize_t written = write(fd, data.data() + offset, data.size() - offset);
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

std::string single_line(std::string text) {
  for (char& ch : text) {
    if (ch == '\n' || ch == '\r') {
      ch = ' ';
    }
  }
  return text;
}

}  // namespace

PiperWorker::PiperWorker(std::string piper_binary, std::string default_voice_model,
                         std::string default_voice_config)
    : piper_binary_(std::move(piper_binary)),
      default_voice_model_(std::move(default_voice_model)),
      default_voice_config_(std::move(default_voice_config)),
      loaded_voice_model_(default_voice_model_),
      loaded_voice_config_(default_voice_config_) {}

PiperWorker::~PiperWorker() { stop_process(); }

bool PiperWorker::warm(const std::string& voice_model_path, const std::string& voice_config_path) {
  std::lock_guard lock(mutex_);
  const std::string model = voice_model_path.empty() ? default_voice_model_ : voice_model_path;
  const std::string config = voice_config_path.empty() ? default_voice_config_ : voice_config_path;
  if (warm_ && process_alive() && model == loaded_voice_model_ && config == loaded_voice_config_) {
    return true;
  }
  stop_process();
  last_failure_ = {};
  last_failure_.voice_model = model;
  if (!fs::exists(model) || !fs::exists(config) || !fs::exists(piper_binary_)) {
    last_failure_.message = "piper_files_missing";
    last_failure_.stderr_tail = "missing piper binary or voice files";
    warm_ = false;
    return false;
  }
  sample_rate_hz_ = read_sample_rate(config);
  if (!start_process(model, config)) {
    warm_ = false;
    return false;
  }
  loaded_voice_model_ = model;
  loaded_voice_config_ = config;
  warm_ = true;
  last_failure_ = {};
  return true;
}

void PiperWorker::cool_down() {
  std::lock_guard lock(mutex_);
  stop_process();
}

bool PiperWorker::is_warm() const {
  std::lock_guard lock(mutex_);
  return warm_;
}

std::string PiperWorker::loaded_voice_model() const {
  std::lock_guard lock(mutex_);
  return loaded_voice_model_;
}

PiperFailure PiperWorker::last_failure() const {
  std::lock_guard lock(mutex_);
  return last_failure_;
}

std::optional<PiperOutput> PiperWorker::synthesize(const std::string& text,
                                                   const std::string& voice_model_path,
                                                   const std::string& voice_config_path,
                                                   bool keep_debug_copy) {
  if (!warm(voice_model_path, voice_config_path)) {
    return std::nullopt;
  }
  std::lock_guard lock(mutex_);
  const std::string line = single_line(text);
  if (line.empty()) {
    last_failure_.message = "empty_text";
    last_failure_.voice_model = loaded_voice_model_;
    return std::nullopt;
  }
  if (!process_alive() || stdin_fd_ < 0 || stdout_fd_ < 0) {
    last_failure_.message = "piper_not_running";
    last_failure_.voice_model = loaded_voice_model_;
    warm_ = false;
    return std::nullopt;
  }

  std::array<char, 512> discard{};
  while (read(stdout_fd_, discard.data(), discard.size()) > 0) {
  }
  while (read(stderr_fd_, discard.data(), discard.size()) > 0) {
  }

  if (!write_all(stdin_fd_, line + "\n")) {
    last_failure_.message = "piper_write_failed";
    last_failure_.voice_model = loaded_voice_model_;
    last_failure_.exit_code = 1;
    warm_ = false;
    stop_process();
    return std::nullopt;
  }

  std::string pcm;
  std::string stderr_chunk;
  bool saw_factor = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kSynthTimeoutMs);
  while (std::chrono::steady_clock::now() < deadline) {
    pollfd fds[2]{};
    fds[0].fd = stdout_fd_;
    fds[0].events = POLLIN;
    fds[1].fd = stderr_fd_;
    fds[1].events = POLLIN;
    const int ready = poll(fds, stderr_fd_ >= 0 ? 2 : 1, 50);
    if (ready < 0 && errno == EINTR) {
      continue;
    }
    std::array<char, 4096> buffer{};
    if (ready > 0 && (fds[0].revents & (POLLIN | POLLHUP)) != 0) {
      while (true) {
        const ssize_t count = read(stdout_fd_, buffer.data(), buffer.size());
        if (count > 0) {
          pcm.append(buffer.data(), static_cast<std::size_t>(count));
          continue;
        }
        break;
      }
    }
    if (ready > 0 && stderr_fd_ >= 0 && (fds[1].revents & (POLLIN | POLLHUP)) != 0) {
      while (true) {
        const ssize_t count = read(stderr_fd_, buffer.data(), buffer.size());
        if (count > 0) {
          stderr_chunk.append(buffer.data(), static_cast<std::size_t>(count));
          append_stderr(std::string_view(buffer.data(), static_cast<std::size_t>(count)));
          continue;
        }
        break;
      }
      if (stderr_chunk.find("Real-time factor") != std::string::npos) {
        saw_factor = true;
      }
    }
    if (!process_alive()) {
      last_failure_.message = "piper_exited";
      last_failure_.voice_model = loaded_voice_model_;
      warm_ = false;
      return std::nullopt;
    }
    if (saw_factor) {
      pollfd drain{};
      drain.fd = stdout_fd_;
      drain.events = POLLIN;
      if (poll(&drain, 1, 30) <= 0) {
        break;
      }
    }
  }

  if (!saw_factor || pcm.empty()) {
    last_failure_.message = "piper_failed";
    last_failure_.voice_model = loaded_voice_model_;
    last_failure_.exit_code = saw_factor ? 0 : 1;
    if (last_failure_.stderr_tail.empty()) {
      last_failure_.stderr_tail = stderr_chunk;
    }
    return std::nullopt;
  }

  PiperOutput output;
  output.pcm.assign(pcm.begin(), pcm.end());
  output.sample_rate_hz = sample_rate_hz_;
  last_failure_ = {};
  if (keep_debug_copy) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path path = fs::path("/tmp") / ("homepi-audio-paging-" + std::to_string(stamp) + ".raw");
    std::ofstream debug(path, std::ios::binary);
    debug.write(reinterpret_cast<const char*>(output.pcm.data()),
                static_cast<std::streamsize>(output.pcm.size()));
  }
  return output;
}

bool PiperWorker::start_process(const std::string& model, const std::string& config) {
  int stdin_pipe[2]{-1, -1};
  int stdout_pipe[2]{-1, -1};
  int stderr_pipe[2]{-1, -1};
  if (pipe(stdin_pipe) != 0 || pipe(stdout_pipe) != 0 || pipe(stderr_pipe) != 0) {
    last_failure_.message = "piper_pipe_failed";
    return false;
  }

  const pid_t child = fork();
  if (child < 0) {
    last_failure_.message = "piper_fork_failed";
    return false;
  }
  if (child == 0) {
    dup2(stdin_pipe[0], STDIN_FILENO);
    dup2(stdout_pipe[1], STDOUT_FILENO);
    dup2(stderr_pipe[1], STDERR_FILENO);
    close(stdin_pipe[0]);
    close(stdin_pipe[1]);
    close(stdout_pipe[0]);
    close(stdout_pipe[1]);
    close(stderr_pipe[0]);
    close(stderr_pipe[1]);

    const auto slash = piper_binary_.find_last_of('/');
    if (slash != std::string::npos) {
      const std::string dir = piper_binary_.substr(0, slash);
      const char* existing = std::getenv("LD_LIBRARY_PATH");
      std::string library_path = dir;
      if (existing != nullptr && existing[0] != '\0') {
        library_path += ":";
        library_path += existing;
      }
      setenv("LD_LIBRARY_PATH", library_path.c_str(), 1);
    }

    if (access("/usr/bin/stdbuf", X_OK) == 0) {
      execl("/usr/bin/stdbuf", "stdbuf", "-o0", "-eL", piper_binary_.c_str(), "--model",
            model.c_str(), "--config", config.c_str(), "--output_raw", static_cast<char*>(nullptr));
    } else {
      execl(piper_binary_.c_str(), piper_binary_.c_str(), "--model", model.c_str(), "--config",
            config.c_str(), "--output_raw", static_cast<char*>(nullptr));
    }
    _exit(127);
  }

  close(stdin_pipe[0]);
  close(stdout_pipe[1]);
  close(stderr_pipe[1]);
  pid_ = child;
  stdin_fd_ = stdin_pipe[1];
  stdout_fd_ = stdout_pipe[0];
  stderr_fd_ = stderr_pipe[0];
  set_nonblocking(stdout_fd_);
  set_nonblocking(stderr_fd_);

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(8000);
  auto last_stderr = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() < deadline) {
    if (!process_alive()) {
      last_failure_.message = "piper_exited";
      stop_process();
      return false;
    }
    pollfd fd{};
    fd.fd = stderr_fd_;
    fd.events = POLLIN;
    if (poll(&fd, 1, 50) > 0) {
      std::array<char, 1024> buffer{};
      const ssize_t count = read(stderr_fd_, buffer.data(), buffer.size());
      if (count > 0) {
        append_stderr(std::string_view(buffer.data(), static_cast<std::size_t>(count)));
        last_stderr = std::chrono::steady_clock::now();
      }
    }
    const auto idle = std::chrono::steady_clock::now() - last_stderr;
    const auto elapsed = std::chrono::steady_clock::now() - (deadline - std::chrono::milliseconds(8000));
    if (elapsed > std::chrono::milliseconds(200) && idle > std::chrono::milliseconds(kWarmIdleMs)) {
      return true;
    }
  }
  return process_alive();
}

void PiperWorker::stop_process() {
  if (stdin_fd_ >= 0) {
    close(stdin_fd_);
    stdin_fd_ = -1;
  }
  if (pid_ > 0) {
    kill(pid_, SIGTERM);
    for (int attempt = 0; attempt < 10; ++attempt) {
      int status = 0;
      if (waitpid(pid_, &status, WNOHANG) == pid_) {
        pid_ = -1;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (pid_ > 0) {
      kill(pid_, SIGKILL);
      waitpid(pid_, nullptr, 0);
      pid_ = -1;
    }
  }
  if (stdout_fd_ >= 0) {
    close(stdout_fd_);
    stdout_fd_ = -1;
  }
  if (stderr_fd_ >= 0) {
    close(stderr_fd_);
    stderr_fd_ = -1;
  }
  warm_ = false;
}

bool PiperWorker::process_alive() {
  if (pid_ <= 0) {
    return false;
  }
  int status = 0;
  const pid_t result = waitpid(pid_, &status, WNOHANG);
  if (result == 0) {
    return true;
  }
  if (result == pid_) {
    last_failure_.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
    pid_ = -1;
  }
  return false;
}

void PiperWorker::append_stderr(std::string_view chunk) {
  last_failure_.stderr_tail.append(chunk.data(), chunk.size());
  if (last_failure_.stderr_tail.size() > kStderrLimit) {
    last_failure_.stderr_tail.erase(0, last_failure_.stderr_tail.size() - kStderrLimit);
  }
}

int PiperWorker::read_sample_rate(const std::string& config_path) const {
  std::ifstream input(config_path);
  std::ostringstream buffer;
  buffer << input.rdbuf();
  const std::string content = buffer.str();
  const auto pos = content.find("\"sample_rate\"");
  if (pos == std::string::npos) {
    return 22050;
  }
  const auto colon = content.find(':', pos);
  if (colon == std::string::npos) {
    return 22050;
  }
  const int rate = std::atoi(content.c_str() + colon + 1);
  return rate > 0 ? rate : 22050;
}

}  // namespace homepi::audio_paging
