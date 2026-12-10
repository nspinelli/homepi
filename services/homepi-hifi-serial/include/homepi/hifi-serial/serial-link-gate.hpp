#pragma once

#include <string>

namespace homepi::hifi_serial {

/**
 * Decides when the amplifier serial port may be opened again.
 *
 * Each distinct device path is opened at most once. A remove event clears that
 * path so the next plug-in can try once. A failed open does not retry until
 * the path is removed and appears again.
 */
class SerialLinkGate {
 public:
  /**
   * Records that the open serial device went away.
   */
  void on_removed() { attempted_path_.clear(); }

  /**
   * Returns true when this path has not been opened since the last removal.
   * @param path Live device path, such as /dev/ttyUSB1.
   * @return True when the caller should open the port once.
   */
  bool consume_available(const std::string& path) {
    if (path.empty() || path == attempted_path_) {
      return false;
    }
    attempted_path_ = path;
    return true;
  }

  /**
   * @return Path of the last open attempt, or empty after a removal.
   */
  const std::string& attempted_path() const { return attempted_path_; }

 private:
  std::string attempted_path_;
};

}  // namespace homepi::hifi_serial
