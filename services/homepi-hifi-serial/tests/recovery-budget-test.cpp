#include "homepi/runtime/recovery-budget.hpp"

#include <cassert>
#include <chrono>
#include <iostream>

namespace {

using clock = std::chrono::steady_clock;

void test_one_attempt_until_recovery() {
  homepi::runtime::RecoveryBudget budget(std::chrono::seconds(60));
  const auto t0 = clock::now();
  assert(budget.on_fault(t0) == homepi::runtime::RecoveryDecision::Attempt);
  assert(budget.on_fault(t0 + std::chrono::seconds(1)) ==
         homepi::runtime::RecoveryDecision::Ignore);
  budget.on_recovered(t0 + std::chrono::seconds(2));
  assert(!budget.attempt_in_flight());
}

void test_early_repeat_is_exhausted() {
  homepi::runtime::RecoveryBudget budget(std::chrono::seconds(60));
  const auto t0 = clock::now();
  assert(budget.on_fault(t0) == homepi::runtime::RecoveryDecision::Attempt);
  budget.on_recovered(t0 + std::chrono::seconds(1));
  assert(budget.on_fault(t0 + std::chrono::seconds(5)) ==
         homepi::runtime::RecoveryDecision::Exhausted);
  assert(budget.on_fault(t0 + std::chrono::seconds(6)) ==
         homepi::runtime::RecoveryDecision::Exhausted);
}

void test_cancel_allows_a_later_attempt() {
  homepi::runtime::RecoveryBudget budget(std::chrono::seconds(60));
  const auto t0 = clock::now();
  assert(budget.on_fault(t0) == homepi::runtime::RecoveryDecision::Attempt);
  budget.cancel_attempt();
  assert(budget.on_fault(t0 + std::chrono::seconds(1)) ==
         homepi::runtime::RecoveryDecision::Attempt);
}

}  // namespace

int main() {
  test_one_attempt_until_recovery();
  test_early_repeat_is_exhausted();
  test_cancel_allows_a_later_attempt();
  std::cout << "recovery-budget tests passed\n";
  return 0;
}
