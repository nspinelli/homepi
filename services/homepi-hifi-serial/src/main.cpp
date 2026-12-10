#include <atomic>
#include <chrono>
#include <csignal>
#include <cerrno>
#include <cstring>
#include <poll.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/file.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <limits.h>
#include <unistd.h>

#include "homepi/log.hpp"
#include "homepi/hifi-serial/command-dispatcher.hpp"
#include "homepi/hifi-serial/command-queue.hpp"
#include "homepi/hifi-serial/config-loader.hpp"
#include "homepi/hifi-serial/event-publisher.hpp"
#include "homepi/hifi-serial/events-command-subscriber.hpp"
#include "homepi/hifi-serial/json-utils.hpp"
#include "homepi/hifi-serial/protocol-encoder.hpp"
#include "homepi/hifi-serial/protocol-parser.hpp"
#include "homepi/hifi-serial/serial-link-gate.hpp"
#include "homepi/hifi-serial/serial-link-monitor.hpp"
#include "homepi/hifi-serial/serial-path-resolver.hpp"
#include "homepi/hifi-serial/serial-port.hpp"
#include "homepi/hifi-serial/state-repository.hpp"
#include "homepi/hifi-serial/sync-engine.hpp"
#include "homepi/hifi-serial/service-health-emitter.hpp"
#include "homepi/hifi-serial/unix-api-server.hpp"

namespace {

/**
 * Resolves /dev/vHifi to the current tty node.
 * @param virtual_port Symlink path.
 * @return Absolute device node, or the input path when it is not a symlink.
 */
std::string resolve_serial_node(const std::string& virtual_port) {
  char buf[PATH_MAX];
  const ssize_t n = ::readlink(virtual_port.c_str(), buf, sizeof(buf) - 1);
  if (n < 0) {
    return virtual_port;
  }
  buf[n] = '\0';
  if (buf[0] == '/') {
    return buf;
  }
  const auto slash = virtual_port.rfind('/');
  if (slash == std::string::npos) {
    return buf;
  }
  return virtual_port.substr(0, slash + 1) + buf;
}

std::atomic<bool> g_running{true};
int g_instance_lock_fd = -1;
std::mutex g_health_mutex;
homepi::hifi_serial::ServiceHealth g_health;
homepi::hifi_serial::StateRepository* g_repository = nullptr;
homepi::hifi_serial::CommandQueue* g_queue = nullptr;
homepi::hifi_serial::CommandDispatcher* g_dispatcher = nullptr;
homepi::hifi_serial::UnixApiServer* g_server = nullptr;
homepi::hifi_serial::EventPublisher* g_events = nullptr;

void handle_signal(int /*signal*/) { g_running = false; }

void emit_health_event(const std::string& event_name, const std::string& correlation_id) {
  if (g_server == nullptr) {
    return;
  }
  homepi::hifi_serial::ServiceHealth health;
  {
    std::lock_guard lock(g_health_mutex);
    health = g_health;
    if (g_queue) {
      health.queue_depth = g_queue->pending_count();
    }
  }
  homepi::hifi_serial::emit_service_health(*g_server, health, event_name, correlation_id);
}

std::string read_migration(const std::string& path) {
  std::ifstream input(path);
  std::ostringstream buffer;
  buffer << input.rdbuf();
  return buffer.str();
}

/**
 * Ensures only one daemon instance runs (prevents duplicate serial/socket contention).
 * @param lock_path Path to the flock lock file.
 * @returns True when this process acquired the lock.
 */
bool acquire_instance_lock(const std::string& lock_path) {
  g_instance_lock_fd = ::open(lock_path.c_str(), O_RDWR | O_CREAT, 0644);
  if (g_instance_lock_fd < 0) {
    return false;
  }
  if (::flock(g_instance_lock_fd, LOCK_EX | LOCK_NB) != 0) {
    ::close(g_instance_lock_fd);
    g_instance_lock_fd = -1;
    return false;
  }
  return true;
}

}  // namespace

int main(int argc, char* argv[]) {
  std::string config_path = "config/service-config.json";
  if (argc > 1) {
    config_path = argv[1];
  }

  struct sigaction action {};
  action.sa_handler = handle_signal;
  sigemptyset(&action.sa_mask);
  sigaction(SIGINT, &action, nullptr);
  sigaction(SIGTERM, &action, nullptr);

  homepi::hifi_serial::ServiceConfig config;
  try {
    config = homepi::hifi_serial::load_service_config(config_path);
  } catch (const std::exception& ex) {
    std::cerr << "config load failed: " << ex.what() << "\n";
    return 1;
  }

  const auto log_level = config.log_level == "DEBUG"   ? homepi::logging::LogLevel::DEBUG
                         : config.log_level == "WARN" ? homepi::logging::LogLevel::WARN
                         : config.log_level == "ERROR"
                             ? homepi::logging::LogLevel::ERROR
                             : homepi::logging::LogLevel::INFO;

  homepi::logging::Logger logger(config.service, log_level);
  logger.log(log_level, "core.runtime", "lifecycle_starting", "startup",
             "homepi-hifi-serial starting");

  {
    std::error_code ec;
    std::filesystem::create_directories(
        std::filesystem::path(config.database_path).parent_path(), ec);
    std::filesystem::create_directories(config.socket_dir, ec);
    if (ec) {
      logger.log(homepi::logging::LogLevel::ERROR, "core.runtime", "runtime_dir_failed",
                 "startup", "Failed to create runtime directories",
                 std::string("{\"path\":\"") + config.socket_dir + "\",\"error\":\"" +
                     ec.message() + "\"}");
      return 1;
    }
  }

  const std::string instance_lock_path = config.socket_dir + "/hifi-serial.lock";
  if (!acquire_instance_lock(instance_lock_path)) {
    const int err = errno;
    const bool already_running = err == EWOULDBLOCK;
    logger.log(
        homepi::logging::LogLevel::ERROR, "core.runtime",
        already_running ? "instance_already_running" : "instance_lock_failed", "startup",
        already_running ? "Another homepi-hifi-serial instance is already running"
                        : "Failed to acquire instance lock",
        std::string("{\"lockPath\":\"") + instance_lock_path + "\",\"errno\":" +
            std::to_string(err) + ",\"error\":\"" + std::string(std::strerror(err)) + "\"}");
    return 1;
  }

  const std::string migration_path = "storage/migrations/002-hifi-serial.sql";

  homepi::hifi_serial::StateRepository repository(config.database_path,
                                                  read_migration(migration_path));
  {
    const std::string shairport_migration = read_migration("storage/migrations/003-shairport-sync.sql");
    if (!shairport_migration.empty()) {
      try {
        repository.apply_migration(shairport_migration);
      } catch (const std::exception& ex) {
        logger.log(homepi::logging::LogLevel::WARN, "hifi.serial", "shairport_migration_failed",
                   "startup", ex.what());
      }
    }
  }
  g_repository = &repository;

  const auto serial_resolution = homepi::hifi_serial::resolve_serial_path(
      config.database_path, config.virtual_port);
  const std::string& serial_path = serial_resolution.path;

  homepi::hifi_serial::SerialPort port;
  homepi::hifi_serial::CommandQueue queue(port, config.command_interval_ms);
  g_queue = &queue;

  homepi::hifi_serial::UnixApiServer server(homepi::hifi_serial::ApiContext{
      .config = config,
      .health_fn = []() {
        std::lock_guard lock(g_health_mutex);
        if (g_queue) {
          g_health.queue_depth = g_queue->pending_count();
        }
        return g_health;
      },
      .handle_rpc_fn = [&](const std::string& line) -> std::string {
        const std::string method = homepi::hifi_serial::json_get_string(line, "method");
        const std::string correlation_id =
            homepi::hifi_serial::json_get_string(line, "correlationId");

        auto ok = [&](const std::string& data) {
          std::ostringstream out;
          out << "{\"ok\":true,\"correlationId\":\""
              << homepi::hifi_serial::json_escape(
                     correlation_id.empty() ? "hifi-serial" : correlation_id)
              << "\",\"data\":" << data << "}";
          return out.str();
        };
        auto err = [&](const std::string& message) {
          std::ostringstream out;
          out << "{\"ok\":false,\"correlationId\":\""
              << homepi::hifi_serial::json_escape(
                     correlation_id.empty() ? "hifi-serial" : correlation_id)
              << "\",\"error\":{\"code\":\"HIFI_SERIAL_ERROR\",\"message\":\""
              << homepi::hifi_serial::json_escape(message) << "\"}}";
          return out.str();
        };

        if (method == "getHealth") {
          homepi::hifi_serial::ServiceHealth health;
          {
            std::lock_guard lock(g_health_mutex);
            health = g_health;
          }
          std::ostringstream data;
          data << "{"
               << "\"lifecycle\":\"" << homepi::hifi_serial::json_escape(health.lifecycle)
               << "\","
               << "\"connected\":" << (health.connected ? "true" : "false") << ","
               << "\"serialPath\":"
               << (health.serial_path.empty()
                       ? "null"
                       : "\"" + homepi::hifi_serial::json_escape(health.serial_path) + "\"")
               << ","
               << "\"serialAssigned\":" << (health.serial_assigned ? "true" : "false") << ","
               << "\"syncInProgress\":" << (health.sync_in_progress ? "true" : "false") << ","
               << "\"degraded\":" << (health.degraded ? "true" : "false") << ","
               << "\"lastFullSyncAt\":"
               << (health.last_full_sync_at.empty()
                       ? "null"
                       : "\"" + homepi::hifi_serial::json_escape(health.last_full_sync_at) +
                             "\"")
               << ",\"queueDepth\":" << health.queue_depth
               << ",\"status\":\"" << homepi::hifi_serial::json_escape(
                      homepi::hifi_serial::dashboard_status(health))
               << "\""
               << ",\"serialLink\":\"" << homepi::hifi_serial::json_escape(health.serial_link)
               << "\""
               << ",\"userMessage\":\"" << homepi::hifi_serial::json_escape(health.user_message)
               << "\"}";
          return ok(data.str());
        }

        if (method == "syncController") {
          {
            std::lock_guard lock(g_health_mutex);
            g_health.sync_in_progress = true;
          }
          emit_health_event("sync_started", correlation_id);
          homepi::hifi_serial::SyncEngine::run_full_sync(queue);
          repository.mark_full_sync_complete();
          {
            std::lock_guard lock(g_health_mutex);
            g_health.sync_in_progress = false;
            g_health.last_full_sync_at = "now";
            g_health.degraded = false;
          }
          emit_health_event("sync_completed", correlation_id);
          emit_health_event("service_recovered", correlation_id);
          return ok("{\"synced\":true}");
        }

        if (method == "getSnapshot") {
          return ok(repository.snapshot_json());
        }

        if (method == "getController") {
          return ok(repository.controller_json());
        }

        if (method == "getZones") {
          return ok("{\"zones\":" + repository.zones_json() + "}");
        }

        if (method == "getSources") {
          return ok("{\"sources\":" + repository.sources_json() + "}");
        }

        if (method == "getGroups") {
          return ok("{\"groups\":" + repository.groups_json() + "}");
        }

        if (method == "getLanguageStrings") {
          std::ostringstream out;
          out << "{\"languageStrings\":[";
          const auto strings = repository.get_language_strings();
          for (std::size_t i = 0; i < strings.size(); ++i) {
            if (i > 0) {
              out << ",";
            }
            out << "{\"stringNumber\":" << strings[i].string_number;
            if (strings[i].value) {
              out << ",\"value\":\"" << homepi::hifi_serial::json_escape(*strings[i].value) << "\"";
            }
            out << "}";
          }
          out << "]}";
          return ok(out.str());
        }

        if (method == "sendCommand") {
          const std::string command = homepi::hifi_serial::json_get_string(line, "command");
          if (command.empty()) {
            return err("command required");
          }
          queue.enqueue(homepi::hifi_serial::cmd_raw(command));
          return ok("{\"queued\":true}");
        }

        if (method == "executeHifiCommand") {
          if (g_dispatcher == nullptr) {
            return err("command dispatcher unavailable");
          }
          const std::string event = homepi::hifi_serial::json_get_string(line, "event");
          if (event.empty()) {
            return err("event required");
          }
          const int queued_count =
              g_dispatcher->dispatch(event, line, correlation_id.empty() ? "hifi-serial" : correlation_id);
          return ok("{\"queued\":true,\"queuedCount\":" + std::to_string(queued_count) + "}");
        }

        if (method == "patchZoneController") {
          const int zone_number = homepi::hifi_serial::json_get_int(line, "zoneNumber");
          if (zone_number < 1 || zone_number > 16) {
            return err("zoneNumber must be between 1 and 16");
          }
          repository.patch_zone_controller(zone_number, line);
          return ok("{\"patched\":true}");
        }

        if (method == "patchSource") {
          const int source_number = homepi::hifi_serial::json_get_int(line, "sourceNumber");
          if (source_number < 1 || source_number > 8) {
            return err("sourceNumber must be between 1 and 8");
          }
          repository.patch_source(source_number, line);
          return ok("{\"patched\":true}");
        }

        if (method == "patchController") {
          repository.patch_controller(line);
          return ok("{\"patched\":true}");
        }

        if (method == "getAirplaySource") {
          const auto source = repository.airplay_source_number();
          if (!source.has_value()) {
            return ok("{\"sourceNumber\":null}");
          }
          return ok("{\"sourceNumber\":" + std::to_string(*source) + "}");
        }

        if (method == "getShairportZoneSettings") {
          return ok("{\"shairportZoneSettings\":" + repository.shairport_zone_settings_json() +
                    "}");
        }

        if (method == "updateShairportZoneSettings") {
          const int zone_number = homepi::hifi_serial::json_get_int(line, "zoneNumber");
          if (zone_number < 1 || zone_number > 16) {
            return err("zoneNumber must be between 1 and 16");
          }
          const std::string profile =
              homepi::hifi_serial::json_get_string(line, "volumeControlProfile");
          const double active_timeout =
              homepi::hifi_serial::json_get_double(line, "activeStateTimeout");
          const int session_timeout =
              homepi::hifi_serial::json_get_int(line, "sessionTimeout");
          const int log_verbosity = homepi::hifi_serial::json_get_int(line, "logVerbosity");
          repository.update_shairport_zone_settings(
              zone_number, profile,
              active_timeout >= 0 ? active_timeout : -1.0,
              session_timeout >= 0 ? session_timeout : -1,
              log_verbosity >= 0 ? log_verbosity : -1);
          return ok("{\"updated\":true}");
        }

        if (method == "setAirplaySource") {
          const auto colon = line.find("\"sourceNumber\"");
          if (colon == std::string::npos) {
            return err("sourceNumber required");
          }
          const auto value_colon = line.find(':', colon);
          if (value_colon == std::string::npos) {
            return err("sourceNumber required");
          }
          int source_number = 0;
          try {
            source_number = std::stoi(line.substr(value_colon + 1));
          } catch (...) {
            return err("sourceNumber must be an integer");
          }
          if (source_number < 1 || source_number > 8) {
            return err("sourceNumber must be between 1 and 8");
          }
          repository.set_airplay_source(source_number);
          if (g_events) {
            homepi::hifi_serial::ParsedUpdate update{
                .event_name = "source_airplay_changed",
                .topic = "modules.audio.source",
                .payload_json =
                    "{\"sourceNumber\":" + std::to_string(source_number) + "}",
            };
            g_events->publish(update, correlation_id);
          }
          return ok("{\"sourceNumber\":" + std::to_string(source_number) + "}");
        }

        if (method == "subscribe") {
          return ok("{\"subscribed\":true}");
        }

        return err("unknown method");
      },
      .snapshot_json_fn = [&]() { return repository.snapshot_json(); },
      .on_subscribe_fn = [&]() { emit_health_event("service_ready", "subscribe"); },
  });

  g_server = &server;

  homepi::hifi_serial::EventPublisher events([&](const std::string& line) {
    if (g_server) {
      g_server->broadcast(line);
    }
  });
  g_events = &events;

  homepi::hifi_serial::CommandDispatcher dispatcher(
      queue, [&](const std::string& event, const std::string& correlation_id, int queued_count) {
        if (g_events != nullptr) {
          g_events->publish_command_status(event, correlation_id, queued_count);
        }
      });
  g_dispatcher = &dispatcher;

  homepi::hifi_serial::EventsCommandSubscriber command_subscriber(config, dispatcher);
  command_subscriber.start();

  port.set_line_callback([&](const std::string& line) {
    const auto updates = homepi::hifi_serial::parse_response_line(line);
    for (const auto& update : updates) {
      repository.apply_parsed_update(update);
      if (g_events) {
        g_events->publish(update, "serial");
      }
    }
  });

  if (!server.start()) {
    logger.log(homepi::logging::LogLevel::ERROR, "hifi.api", "socket_bind_failed", "startup",
               "Failed to bind unix socket",
               std::string("{\"socketPath\":\"") + config.socket_path + "\",\"errno\":" +
                   std::to_string(errno) + ",\"error\":\"" +
                   homepi::hifi_serial::json_escape(std::strerror(errno)) + "\"}");
    return 1;
  }

  logger.log(log_level, "core.runtime", "service_started", "startup",
             "homepi-hifi-serial running",
             std::string("{\"socketPath\":\"") + config.socket_path + "\"}");
  emit_health_event("service_started", "startup");

  const bool serial_opened =
      !serial_path.empty() && port.open(serial_path, config.baud_rate);
  if (serial_opened) {
    {
      std::lock_guard lock(g_health_mutex);
      g_health.connected = true;
      g_health.serial_assigned = true;
      g_health.serial_path = serial_path;
      g_health.serial_link = "live";
      g_health.user_message.clear();
      g_health.lifecycle = "running";
    }
    repository.set_serial_metadata(serial_resolution.device_id, serial_path);
    logger.log(log_level, "hifi.serial", "serial_connected", "startup",
               "Serial port opened", "{\"path\":\"" + serial_path + "\"}");
    emit_health_event("hardware_connected", "startup");
  } else {
    {
      std::lock_guard lock(g_health_mutex);
      g_health.degraded = true;
      g_health.serial_link = "down";
      g_health.user_message =
          "The amplifier serial port is not open. Zone power commands cannot reach the amp.";
      g_health.lifecycle = "running";
    }
    logger.log(homepi::logging::LogLevel::WARN, "hifi.serial", "serial_unavailable",
               "startup", "Serial port not available");
    emit_health_event("service_degraded", "startup");
  }

  if (serial_opened) {
    std::thread([&repository, &queue, &logger, log_level]() {
      {
        std::lock_guard lock(g_health_mutex);
        g_health.sync_in_progress = true;
      }
      emit_health_event("sync_started", "startup");
      logger.log(log_level, "hifi.serial", "sync_started", "startup",
                 "Running startup controller sync");
      homepi::hifi_serial::SyncEngine::run_full_sync(queue);
      repository.mark_full_sync_complete();
      {
        std::lock_guard lock(g_health_mutex);
        g_health.sync_in_progress = false;
        g_health.last_full_sync_at = "now";
        if (g_health.serial_link == "live") {
          g_health.degraded = false;
          g_health.connected = true;
        }
      }
      emit_health_event("sync_completed", "startup");
      emit_health_event("controller_connected", "startup");
      emit_health_event("service_recovered", "startup");
      logger.log(log_level, "hifi.serial", "sync_completed", "startup",
                 "Startup controller sync finished");
    }).detach();
  }

  homepi::hifi_serial::SerialLinkGate link_gate;
  if (serial_opened) {
    link_gate.consume_available(resolve_serial_node(config.virtual_port));
  }

  std::mutex link_mu;
  enum class LinkRequest { None, Lost, Available, Stale };
  LinkRequest link_request = LinkRequest::None;

  auto request_link = [&](LinkRequest request, const std::string& /*node*/) {
    std::lock_guard lock(link_mu);
    if (request == LinkRequest::Available || link_request != LinkRequest::Available) {
      link_request = request;
    }
  };

  std::atomic<bool> link_fault_latched{false};
  queue.set_write_failure_callback([&]() {
    if (port.endpoint_live()) {
      return;
    }
    if (link_fault_latched.exchange(true)) {
      return;
    }
    request_link(LinkRequest::Stale, {});
  });

  auto mark_link = [&](const std::string& link, const std::string& message, bool degraded) {
    std::lock_guard lock(g_health_mutex);
    g_health.serial_link = link;
    g_health.user_message = message;
    g_health.degraded = degraded;
    g_health.connected = link == "live";
  };

  auto publish_link_recovered = [&]() {
    command_subscriber.publish(
        "{\"version\":1,\"source\":\"homepi-hifi-serial\",\"topic\":\"modules.hifi.link\","
        "\"event\":\"amplifier_link_recovered\",\"correlationId\":\"serial-link\",\"payload\":{}}");
  };

  auto reopen_link = [&]() {
    const std::string node = resolve_serial_node(config.virtual_port);
    if (!link_gate.consume_available(node)) {
      return;
    }
    if (!port.open(config.virtual_port, config.baud_rate)) {
      mark_link("down",
                "The amplifier serial adapter could not be opened. Unplug it and plug it in once.",
                true);
      logger.log(homepi::logging::LogLevel::ERROR, "hifi.serial", "serial_reopen_failed",
                 "serial-link", "Amplifier serial reopen failed",
                 "{\"path\":\"" + node + "\"}");
      emit_health_event("service_degraded", "serial-link");
      return;
    }
    mark_link("live", "", false);
    link_fault_latched.store(false);
    logger.log(log_level, "hifi.serial", "serial_reconnected", "serial-link",
               "Amplifier serial link restored", "{\"path\":\"" + node + "\"}");
    homepi::hifi_serial::SyncEngine::run_full_sync(queue);
    publish_link_recovered();
    emit_health_event("hardware_connected", "serial-link");
  };

  homepi::hifi_serial::SerialLinkMonitor link_monitor;
  link_monitor.start([&](const std::string& action, const std::string& devnode) {
    const std::string ours = resolve_serial_node(config.virtual_port);
    const bool matches = !devnode.empty() && (devnode == ours || devnode == port.opened_path());
    if (!matches) {
      return;
    }
    if (action == "remove") {
      link_fault_latched.store(false);
      request_link(LinkRequest::Lost, devnode);
      return;
    }
    if (action == "add") {
      request_link(LinkRequest::Available, devnode);
    }
  });

  while (g_running.load()) {
    poll(nullptr, 0, 200);
    LinkRequest request = LinkRequest::None;
    {
      std::lock_guard lock(link_mu);
      request = link_request;
      link_request = LinkRequest::None;
    }
    if (request == LinkRequest::Lost || request == LinkRequest::Stale) {
      link_gate.on_removed();
      port.close();
      mark_link("stale",
                "The amplifier link dropped. HomePi reconnects when the serial adapter returns. "
                "Zone commands are not reaching the amp.",
                true);
      logger.log(homepi::logging::LogLevel::WARN, "hifi.serial", "serial_link_lost", "serial-link",
                 "Amplifier serial device is gone");
      emit_health_event("service_degraded", "serial-link");
      if (request == LinkRequest::Stale) {
        reopen_link();
      }
    } else if (request == LinkRequest::Available) {
      reopen_link();
    }
  }

  link_monitor.stop();

  logger.log(log_level, "core.runtime", "lifecycle_stopping", "shutdown",
             "homepi-hifi-serial stopping");
  command_subscriber.stop();
  server.stop();
  queue.stop();
  port.close();
  return 0;
}
