#pragma once

#include <chrono>

namespace homepi::runtime {

/**
 * Result of asking whether an automatic recovery may run.
 */
enum class RecoveryDecision {
  /** Another attempt is already running, or this call is a duplicate. */
  Ignore,
  /** One recovery action may run for this episode. */
  Attempt,
  /** This episode must not recover again until the device has come back and stayed up. */
  Exhausted,
};

/**
 * Allows one recovery attempt per hardware episode.
 *
 * A new attempt is armed only after a successful recovery has stayed up for the
 * stable window. A fault that returns before that window exhausts recovery so a
 * flapping device cannot reset itself forever. There is no timer thread.
 */
class RecoveryBudget {
 public:
  /**
   * Creates a budget.
   * @param stable_window How long a recovery must stay healthy before another attempt is allowed.
   */
  explicit RecoveryBudget(std::chrono::milliseconds stable_window = std::chrono::seconds(60))
      : stable_window_(stable_window) {}

  /**
   * Records a fault event such as a device disappearing.
   * @param now Monotonic time of the event.
   * @return Whether the caller may run one recovery action.
   */
  RecoveryDecision on_fault(std::chrono::steady_clock::time_point now) {
    if (in_flight_) {
      return RecoveryDecision::Ignore;
    }
    if (recovered_) {
      if (now - recovered_at_ < stable_window_) {
        exhausted_ = true;
        recovered_ = false;
        return RecoveryDecision::Exhausted;
      }
      recovered_ = false;
      exhausted_ = false;
    }
    if (exhausted_) {
      return RecoveryDecision::Exhausted;
    }
    in_flight_ = true;
    return RecoveryDecision::Attempt;
  }

  /**
   * Records that the device came back after a fault.
   * @param now Monotonic time of the add event.
   */
  void on_recovered(std::chrono::steady_clock::time_point now) {
    in_flight_ = false;
    recovered_ = true;
    recovered_at_ = now;
    exhausted_ = false;
  }

  /**
   * Drops an in-flight attempt without exhausting the budget.
   * Used when the event was not actually a recoverable host failure.
   */
  void cancel_attempt() { in_flight_ = false; }

  /**
   * @return True when automatic recovery is stopped until the device returns and stays up.
   */
  bool exhausted() const { return exhausted_; }

  /**
   * @return True while a recovery action has been granted and the device has not returned.
   */
  bool attempt_in_flight() const { return in_flight_; }

 private:
  std::chrono::milliseconds stable_window_;
  bool in_flight_ = false;
  bool exhausted_ = false;
  bool recovered_ = false;
  std::chrono::steady_clock::time_point recovered_at_{};
};

}  // namespace homepi::runtime
