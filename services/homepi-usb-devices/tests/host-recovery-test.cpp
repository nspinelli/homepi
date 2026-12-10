#include "homepi/usb-devices/host-recovery.hpp"

#include <cassert>
#include <chrono>
#include <iostream>

namespace {

using clock = std::chrono::steady_clock;

void test_unplug_then_return_can_reset_once() {
  homepi::usb_devices::PrimaryAudioRecovery recovery(std::chrono::seconds(60));
  const auto t0 = clock::now();
  assert(recovery.on_scan(true, "xhci-hcd.0", t0).action ==
         homepi::usb_devices::HostRecoveryAction::None);

  const auto gone = recovery.on_scan(false, "", t0 + std::chrono::seconds(10));
  assert(gone.action == homepi::usb_devices::HostRecoveryAction::ResetHost);
  assert(gone.host_name == "xhci-hcd.0");

  const auto again = recovery.on_scan(false, "", t0 + std::chrono::seconds(11));
  assert(again.action == homepi::usb_devices::HostRecoveryAction::None);
}

void test_flap_inside_window_is_exhausted() {
  homepi::usb_devices::PrimaryAudioRecovery recovery(std::chrono::seconds(60));
  const auto t0 = clock::now();
  recovery.on_scan(true, "xhci-hcd.0", t0);
  assert(recovery.on_scan(false, "", t0 + std::chrono::seconds(1)).action ==
         homepi::usb_devices::HostRecoveryAction::ResetHost);
  assert(recovery.on_scan(true, "xhci-hcd.0", t0 + std::chrono::seconds(2)).action ==
         homepi::usb_devices::HostRecoveryAction::NoteRecovered);
  assert(recovery.on_scan(false, "", t0 + std::chrono::seconds(10)).action ==
         homepi::usb_devices::HostRecoveryAction::NoteExhausted);
  assert(recovery.on_scan(false, "", t0 + std::chrono::seconds(11)).action ==
         homepi::usb_devices::HostRecoveryAction::None);
}

void test_stable_window_rearms_one_attempt() {
  homepi::usb_devices::PrimaryAudioRecovery recovery(std::chrono::seconds(60));
  const auto t0 = clock::now();
  recovery.on_scan(true, "xhci-hcd.1", t0);
  recovery.on_scan(false, "", t0 + std::chrono::seconds(1));
  recovery.on_scan(true, "xhci-hcd.1", t0 + std::chrono::seconds(2));
  const auto later = recovery.on_scan(false, "", t0 + std::chrono::seconds(120));
  assert(later.action == homepi::usb_devices::HostRecoveryAction::ResetHost);
  assert(later.host_name == "xhci-hcd.1");
}

void test_host_name_parse() {
  assert(homepi::usb_devices::host_name_from_devpath(
             "/devices/platform/usb/xhci-hcd.0/usb1/1-2") == "xhci-hcd.0");
  assert(homepi::usb_devices::host_name_from_devpath("/dev/ttyUSB0").empty());
}

}  // namespace

int main() {
  test_unplug_then_return_can_reset_once();
  test_flap_inside_window_is_exhausted();
  test_stable_window_rearms_one_attempt();
  test_host_name_parse();
  std::cout << "host-recovery tests passed\n";
  return 0;
}
