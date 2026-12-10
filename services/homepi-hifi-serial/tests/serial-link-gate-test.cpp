#include "homepi/hifi-serial/serial-link-gate.hpp"

#include <cassert>
#include <iostream>

int main() {
  homepi::hifi_serial::SerialLinkGate gate;
  assert(gate.consume_available("/dev/ttyUSB1"));
  assert(!gate.consume_available("/dev/ttyUSB1"));
  gate.on_removed();
  assert(gate.consume_available("/dev/ttyUSB1"));
  assert(!gate.consume_available(""));
  std::cout << "serial-link-gate tests passed\n";
  return 0;
}
