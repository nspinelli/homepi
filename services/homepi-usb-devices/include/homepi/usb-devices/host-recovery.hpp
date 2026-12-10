#pragma once

#include <chrono>
#include <string>

#include "homepi/runtime/recovery-budget.hpp"

namespace homepi::usb_devices {

/**
 * What to do after a primary-audio presence change.
 */
enum class HostRecoveryAction {
  /** No user-visible change. */
  None,
  /** The host controller looks dead. Reset it once. */
  ResetHost,
  /** The cable is gone, but this was not a dead controller. */
  NoteUnplugged,
  /** Automatic reset is stopped until the cable stays connected. */
  NoteExhausted,
  /** The cable came back after a fault. */
  NoteRecovered,
};

/**
 * Decision for one presence sample.
 */
struct HostRecoveryDecision {
  /** Action the caller should take. */
  HostRecoveryAction action = HostRecoveryAction::None;
  /** Platform device name such as xhci-hcd.0. Empty when no reset is requested. */
  std::string host_name;
};

/**
 * Tracks the assigned speaker cable across USB scan events.
 *
 * Call `on_scan` only from a hotplug or startup scan. It does not sleep or retry.
 */
class PrimaryAudioRecovery {
 public:
  /**
   * Creates a tracker.
   * @param stable_window How long the cable must stay present before another reset is allowed.
   */
  explicit PrimaryAudioRecovery(
      std::chrono::milliseconds stable_window = std::chrono::seconds(60));

  /**
   * Updates presence from one device scan.
   * @param present True when the assigned primary audio device is on the bus.
   * @param host_name Controller name from the device path, such as xhci-hcd.0.
   * @param now Monotonic time of this scan.
   * @return The single action for this transition.
   */
  HostRecoveryDecision on_scan(bool present, const std::string& host_name,
                               std::chrono::steady_clock::time_point now);

  /**
   * Drops an in-flight reset when the controller was not actually dead.
   */
  void cancel_reset();

 private:
  homepi::runtime::RecoveryBudget budget_;
  bool was_present_ = false;
  bool absence_handled_ = false;
  bool had_fault_ = false;
  std::string last_host_;
};

/**
 * Extracts an xHCI platform device name from a sysfs or udev path.
 * @param devpath Path that may contain `xhci-hcd.N`.
 * @return `xhci-hcd.N`, or empty when the path has no host name.
 */
std::string host_name_from_devpath(const std::string& devpath);

}  // namespace homepi::usb_devices
