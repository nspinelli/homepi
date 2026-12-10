#include "homepi/usb-devices/host-recovery.hpp"

namespace homepi::usb_devices {

PrimaryAudioRecovery::PrimaryAudioRecovery(std::chrono::milliseconds stable_window)
    : budget_(stable_window) {}

HostRecoveryDecision PrimaryAudioRecovery::on_scan(
    bool present, const std::string& host_name, std::chrono::steady_clock::time_point now) {
  if (present) {
    const bool came_back = had_fault_;
    was_present_ = true;
    absence_handled_ = false;
    had_fault_ = false;
    if (!host_name.empty()) {
      last_host_ = host_name;
    }
    if (came_back) {
      budget_.on_recovered(now);
      return HostRecoveryDecision{HostRecoveryAction::NoteRecovered, {}};
    }
    return HostRecoveryDecision{};
  }

  if (!was_present_ || absence_handled_) {
    was_present_ = false;
    return HostRecoveryDecision{};
  }

  was_present_ = false;
  absence_handled_ = true;
  had_fault_ = true;
  const auto decision = budget_.on_fault(now);
  if (decision == homepi::runtime::RecoveryDecision::Attempt) {
    return HostRecoveryDecision{HostRecoveryAction::ResetHost, last_host_};
  }
  if (decision == homepi::runtime::RecoveryDecision::Exhausted) {
    return HostRecoveryDecision{HostRecoveryAction::NoteExhausted, last_host_};
  }
  return HostRecoveryDecision{HostRecoveryAction::NoteUnplugged, last_host_};
}

void PrimaryAudioRecovery::cancel_reset() {
  budget_.cancel_attempt();
  had_fault_ = false;
}

std::string host_name_from_devpath(const std::string& devpath) {
  const std::string marker = "xhci-hcd.";
  const auto pos = devpath.find(marker);
  if (pos == std::string::npos) {
    return {};
  }
  const auto end = devpath.find('/', pos);
  if (end == std::string::npos) {
    return devpath.substr(pos);
  }
  return devpath.substr(pos, end - pos);
}

}  // namespace homepi::usb_devices
