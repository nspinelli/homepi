#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <thread>

namespace homepi::hifi_serial {

/** Callback for a tty add or remove. The path is the devnode, and may be empty. */
using TtyEventCallback = std::function<void(const std::string& action, const std::string& devnode)>;

/**
 * libudev monitor for tty add and remove events.
 * The callback runs on the monitor thread.
 */
class SerialLinkMonitor {
 public:
  SerialLinkMonitor();
  ~SerialLinkMonitor();

  SerialLinkMonitor(const SerialLinkMonitor&) = delete;
  SerialLinkMonitor& operator=(const SerialLinkMonitor&) = delete;

  /**
   * Starts the monitor thread.
   * @param callback Invoked for tty add and remove.
   * @return True when the thread was started.
   */
  bool start(TtyEventCallback callback);

  /** Stops the monitor thread. */
  void stop();

 private:
  void run();

  TtyEventCallback callback_;
  std::thread thread_;
  std::atomic<bool> stop_{false};
};

}  // namespace homepi::hifi_serial
