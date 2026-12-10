#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <spawn.h>
#include <sys/wait.h>
extern char** environ;

#include <sqlite3.h>

#include "homepi/log.hpp"
#include "homepi/usb-devices/artifact-writer.hpp"
#include "homepi/usb-devices/assignment-repository.hpp"
#include "homepi/usb-devices/audio-profile-service.hpp"
#include "homepi/usb-devices/audio-profile-writer.hpp"
#include "homepi/usb-devices/alsa-capability-probe.hpp"
#include "homepi/usb-devices/config-loader.hpp"
#include "homepi/usb-devices/device-scanner.hpp"
#include "homepi/usb-devices/host-recovery.hpp"
#include "homepi/usb-devices/json-utils.hpp"
#include "homepi/usb-devices/post-assignment-hook.hpp"
#include "homepi/usb-devices/udev-monitor.hpp"
#include "homepi/usb-devices/service-health-emitter.hpp"
#include "homepi/usb-devices/unix-api-server.hpp"
#include "homepi/usb-devices/usb-event-emitter.hpp"

namespace {

std::atomic<bool> g_running{true};
std::mutex g_state_mutex;
homepi::usb_devices::ServiceHealth g_health;
homepi::usb_devices::AssignmentRepository* g_repository = nullptr;
homepi::usb_devices::ArtifactWriter* g_artifacts = nullptr;
homepi::usb_devices::AudioProfileService* g_audio_profiles = nullptr;
homepi::usb_devices::UnixApiServer* g_server = nullptr;
homepi::usb_devices::ServiceConfig g_config;
homepi::logging::Logger* g_logger = nullptr;

void emit_health_event(const std::string& event_name, const std::string& correlation_id);
homepi::usb_devices::PrimaryAudioRecovery g_primary_recovery;
std::mutex g_recovery_mutex;

/**
 * Runs the one-shot xHCI reset helper.
 * @param host Platform name such as xhci-hcd.0.
 * @return Process exit code, or -1 when the helper could not be started.
 */
int run_host_reset(const std::string& host) {
  const char* script = "/opt/homepi/services/usb-devices/scripts/reset-usb-host.sh";
  char* argv[] = {const_cast<char*>("sudo"), const_cast<char*>("-n"), const_cast<char*>(script),
                  const_cast<char*>(host.c_str()), nullptr};
  pid_t pid = 0;
  if (posix_spawnp(&pid, "sudo", nullptr, nullptr, argv, environ) != 0) {
    return -1;
  }
  int status = 0;
  if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status)) {
    return -1;
  }
  return WEXITSTATUS(status);
}

/**
 * Finds the assigned speaker in a scan.
 * @param scanned Devices currently on the bus.
 * @param device_id Assigned primary audio id.
 * @param present Set true when that id is in the scan.
 * @param host_name Set to the xHCI name when the path contains one.
 */
void find_primary_audio(const std::vector<homepi::usb_devices::UsbDevice>& scanned,
                        const std::string& device_id, bool& present, std::string& host_name) {
  present = false;
  host_name.clear();
  for (const auto& device : scanned) {
    if (device.device_id != device_id) {
      continue;
    }
    present = device.present;
    host_name = homepi::usb_devices::host_name_from_devpath(device.devpath);
    return;
  }
}

/**
 * Stores the speaker-cable sentence under the state lock.
 * @param message Empty clears the fault.
 * @param assigned True when a primary speaker role exists.
 * @param present True when that speaker is on the bus.
 */
void set_primary_message(const std::string& message, bool assigned, bool present) {
  std::lock_guard lock(g_state_mutex);
  g_health.user_message = message;
  g_health.primary_audio_assigned = assigned;
  g_health.primary_audio_present = present;
}

/**
 * Applies one speaker-cable decision. Reset runs off the scan path and never repeats
 * the same absence.
 * @param decision Result of PrimaryAudioRecovery::on_scan.
 * @param assigned True when a primary speaker is assigned.
 * @param present True when that speaker is on the bus.
 */
void apply_primary_decision(const homepi::usb_devices::HostRecoveryDecision& decision,
                            bool assigned, bool present) {
  using homepi::usb_devices::HostRecoveryAction;
  switch (decision.action) {
    case HostRecoveryAction::None:
    case HostRecoveryAction::NoteRecovered:
      return;
    case HostRecoveryAction::NoteUnplugged:
      set_primary_message(
          "The speaker USB cable is unplugged. HomePi already handled this disconnect.",
          assigned, present);
      return;
    case HostRecoveryAction::NoteExhausted:
      set_primary_message(
          "The speaker USB controller failed again before it stayed up. Leave the cable "
          "connected for a minute before another automatic reset.",
          assigned, present);
      if (g_logger != nullptr) {
        g_logger->log(homepi::logging::LogLevel::ERROR, "usb.devices", "usb_reset_exhausted",
                      "hotplug", "Speaker USB reset budget is exhausted");
      }
      return;
    case HostRecoveryAction::ResetHost: {
      set_primary_message(
          "The speaker USB controller stopped. HomePi is resetting that USB port once.",
          assigned, present);
      const std::string host = decision.host_name;
      if (g_logger != nullptr) {
        g_logger->log(homepi::logging::LogLevel::WARN, "usb.devices", "usb_host_reset", "hotplug",
                      "Resetting speaker USB controller once",
                      "{\"host\":\"" + homepi::usb_devices::json_escape(host) + "\"}");
      }
      std::thread([host, assigned]() {
        const int code = run_host_reset(host);
        if (code == 3) {
          std::lock_guard lock(g_recovery_mutex);
          g_primary_recovery.cancel_reset();
          set_primary_message(
              "The speaker USB cable is unplugged. HomePi does not reset the port for a "
              "normal unplug.",
              assigned, false);
          if (g_logger != nullptr) {
            g_logger->log(homepi::logging::LogLevel::INFO, "usb.devices", "usb_unplugged",
                          "hotplug", "Speaker USB cable is unplugged");
          }
          emit_health_event("assignments_degraded", "hotplug");
          return;
        }
        if (code != 0 && g_logger != nullptr) {
          g_logger->log(homepi::logging::LogLevel::ERROR, "usb.devices", "usb_host_reset_failed",
                        "hotplug", "Speaker USB reset failed and will not be retried",
                        "{\"code\":" + std::to_string(code) + "}");
        }
      }).detach();
      return;
    }
  }
}

void emit_health_event(const std::string& event_name, const std::string& correlation_id) {
  if (g_server == nullptr) {
    return;
  }
  homepi::usb_devices::ServiceHealth health;
  {
    std::lock_guard lock(g_state_mutex);
    health = g_health;
  }
  homepi::usb_devices::emit_service_health(*g_server, health, event_name, correlation_id);
}

/**
 * Handles termination signals.
 * @param signal Signal number.
 */
void handle_signal(int /*signal*/) { g_running = false; }

/**
 * Reads a migration SQL file from disk.
 * @param path File path.
 * @return SQL contents.
 */
std::string read_migration(const std::string& path) {
  std::ifstream input(path);
  std::ostringstream buffer;
  buffer << input.rdbuf();
  return buffer.str();
}

/**
 * Refreshes device inventory and regenerates artifacts.
 */
void refresh_devices() {
  if (g_repository == nullptr || g_artifacts == nullptr) {
    return;
  }
  if (homepi::usb_devices::post_assignment_hook_active()) {
    return;
  }

  try {
    const auto scanned = homepi::usb_devices::scan_usb_devices();
    g_repository->upsert_devices(scanned);
    auto assignments = g_repository->get_assignments();
    const auto devices = g_repository->list_devices();
    if (homepi::usb_devices::AssignmentRepository::heal_assignments(assignments, devices)) {
      g_repository->persist_healed_assignments(assignments, devices);
    }
    if (g_audio_profiles != nullptr) {
      g_audio_profiles->refresh_audio_capabilities(devices);
      g_audio_profiles->validate_active_profile(assignments, "hotplug");
    }
    g_artifacts->regenerate(assignments, devices);

    bool primary_assigned = false;
    bool primary_present = false;
    std::string host_name;
    if (assignments.audio_primary.has_value()) {
      primary_assigned = true;
      find_primary_audio(scanned, *assignments.audio_primary, primary_present, host_name);
    }
    homepi::usb_devices::HostRecoveryDecision decision;
    {
      std::lock_guard lock(g_recovery_mutex);
      decision = g_primary_recovery.on_scan(primary_present, host_name,
                                            std::chrono::steady_clock::now());
    }
    bool degraded = false;
    {
      std::lock_guard lock(g_state_mutex);
      g_health.connected_device_count = static_cast<int>(scanned.size());
      g_health.assignments_degraded =
          homepi::usb_devices::AssignmentRepository::assignments_degraded(assignments, devices);
      g_health.primary_audio_assigned = primary_assigned;
      g_health.primary_audio_present = primary_present;
      g_health.last_scan_at = "now";
      if (primary_present) {
        g_health.user_message.clear();
      }
      degraded = g_health.assignments_degraded;
    }
    apply_primary_decision(decision, primary_assigned, primary_present);
    emit_health_event(degraded ? "assignments_degraded" : "assignments_recovered", "hotplug");
  } catch (const std::exception& ex) {
    std::cerr << "refresh_devices failed: " << ex.what() << "\n";
  }
}

}  // namespace

int main(int argc, char* argv[]) {
  std::string config_path = "config/service-config.json";
  if (argc > 1) {
    config_path = argv[1];
  }

  std::signal(SIGINT, handle_signal);
  std::signal(SIGTERM, handle_signal);

  try {
    g_config = homepi::usb_devices::load_service_config(config_path);
  } catch (const std::exception& ex) {
    std::cerr << "config load failed: " << ex.what() << "\n";
    return 1;
  }

  const auto log_level = g_config.log_level == "DEBUG"   ? homepi::logging::LogLevel::DEBUG
                         : g_config.log_level == "WARN" ? homepi::logging::LogLevel::WARN
                         : g_config.log_level == "ERROR"
                             ? homepi::logging::LogLevel::ERROR
                             : homepi::logging::LogLevel::INFO;

  homepi::logging::Logger logger(g_config.service, log_level);
  g_logger = &logger;
  logger.log(log_level, "core.runtime", "lifecycle_starting", "startup",
             "homepi-usb-devices starting");

  const std::string migration_sql = read_migration("storage/migrations/001-usb-devices.sql") +
                                    read_migration("storage/migrations/002-audio-profiles.sql");
  {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(g_config.database_path).parent_path(),
                                      ec);
    std::filesystem::create_directories(g_config.generated_dir, ec);
    std::filesystem::create_directories(g_config.socket_dir, ec);
  }

  homepi::usb_devices::AssignmentRepository repository(g_config.database_path, migration_sql);
  homepi::usb_devices::ArtifactWriter artifacts(g_config);
  homepi::usb_devices::AlsaCapabilityProbe probe;
  homepi::usb_devices::AudioProfileWriter profile_writer(
      static_cast<sqlite3*>(repository.db_handle()), g_config.generated_dir,
      g_config.primary_audio_alsa_id);
  homepi::usb_devices::UsbEventEmitter usb_events(
      [&](const std::string& line) {
        if (g_server != nullptr) {
          g_server->broadcast(line);
        }
      });
  homepi::usb_devices::AudioProfileService audio_profiles(
      repository, profile_writer, probe, usb_events, g_config.database_path, g_config.generated_dir);
  g_repository = &repository;
  g_artifacts = &artifacts;
  g_audio_profiles = &audio_profiles;

  refresh_devices();

  homepi::usb_devices::UdevMonitor monitor;
  monitor.start([&logger](const std::string& action, const std::string& /*devpath*/) {
    if (action == "add" || action == "remove") {
      refresh_devices();
      emit_health_event(action == "add" ? "device_added" : "device_removed", "hotplug");
      logger.log(homepi::logging::LogLevel::INFO, "usb.devices", "device_hotplug", "hotplug",
                 "USB hotplug refresh", std::string("{\"action\":\"") + action + "\"}");
    }
  });

  {
    std::lock_guard lock(g_state_mutex);
    g_health.lifecycle = "running";
    g_health.udev_monitor_active = monitor.active();
    g_health.last_scan_at = "now";
  }

  homepi::usb_devices::UnixApiServer server(homepi::usb_devices::ApiContext{
      .repository = &repository,
      .artifacts = &artifacts,
      .audio_profiles = &audio_profiles,
      .config = g_config,
      .scan_fn = homepi::usb_devices::scan_usb_devices,
      .on_devices_changed = refresh_devices,
      .health_fn = []() {
        std::lock_guard lock(g_state_mutex);
        return g_health;
      },
      .on_subscribe_fn = [&]() { emit_health_event("service_ready", "subscribe"); },
  });

  g_server = &server;

  if (!server.start()) {
    logger.log(homepi::logging::LogLevel::ERROR, "usb.api", "socket_bind_failed", "startup",
               "Failed to bind unix socket");
    return 1;
  }

  logger.log(homepi::logging::LogLevel::INFO, "core.runtime", "service_started", "startup",
             "homepi-usb-devices running",
             std::string("{\"socketPath\":\"") + g_config.socket_path + "\"}");
  emit_health_event("service_started", "startup");

  while (g_running.load()) {
    std::this_thread::sleep_for(std::chrono::seconds(1));
    std::lock_guard lock(g_state_mutex);
    g_health.udev_monitor_active = monitor.active();
  }

  logger.log(homepi::logging::LogLevel::INFO, "core.runtime", "lifecycle_stopping", "shutdown",
             "homepi-usb-devices stopping");
  server.stop();
  monitor.stop();
  return 0;
}
