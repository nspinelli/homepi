#include "homepi/audio-orchestrator/orchestrator.hpp"

#include "homepi/audio-orchestrator/airplay-source-loader.hpp"
#include "homepi/audio-orchestrator/json-utils.hpp"

#include "homepi/events/event-envelope.hpp"
#include "homepi/events/events-client.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <spawn.h>
#include <sys/wait.h>

extern char** environ;

namespace homepi::audio_orchestrator {

namespace {

std::string zone_power_source_payload(int zone_id, int source_number) {
  return "\"zoneNumber\":" + std::to_string(zone_id) + ",\"power\":true,\"sourceNumber\":" +
         std::to_string(source_number);
}

std::string zone_power_payload(int zone_id, bool power) {
  return "\"zoneNumber\":" + std::to_string(zone_id) + ",\"power\":" + (power ? "true" : "false");
}

std::string zone_volume_payload(int zone_id, int volume) {
  return "\"zoneNumber\":" + std::to_string(zone_id) + ",\"volume\":" + std::to_string(volume);
}

}  // namespace

Orchestrator::Orchestrator(ServiceConfig config, ServiceSocketClient client,
                           homepi::events::EventsClient* events_client)
    : config_(std::move(config)),
      client_(std::move(client)),
      events_client_(events_client) {
  refresh_airplay_source();
}

void Orchestrator::publish_hifi_command(const std::string& event,
                                        const std::string& payload_json,
                                        const std::string& correlation_id) const {
  // Use the Hi-Fi command socket directly. Publishing back through the broker from
  // inside the broker subscribe callback is unreliable on the shared connection.
  client_.execute_hifi_command_async(event, payload_json, correlation_id);
}

void Orchestrator::refresh_airplay_source() {
  AirplaySourceLoader loader(config_.database_path);
  if (const auto source = loader.load_from_database()) {
    airplay_source_ = *source;
    return;
  }
  airplay_source_ = config_.default_airplay_source;
}

void Orchestrator::handle_event_line(const std::string& line) {
  if (line.find("\"topic\"") == std::string::npos) {
    return;
  }

  const std::string topic_start = "\"topic\":\"";
  const auto topic_pos = line.find(topic_start);
  if (topic_pos == std::string::npos) {
    return;
  }
  const auto topic_value_start = topic_pos + topic_start.size();
  const auto topic_value_end = line.find('"', topic_value_start);
  if (topic_value_end == std::string::npos) {
    return;
  }
  const std::string topic = line.substr(topic_value_start, topic_value_end - topic_value_start);
  const std::string event = parse_event_name(line);
  const std::string payload = parse_payload_json(line);
  const std::string correlation_id = parse_string_field(line, "correlationId");

  if (topic == "modules.shairport.session") {
    handle_session_event(event, payload, correlation_id);
    return;
  }
  if (topic == "modules.shairport.volume") {
    handle_volume_event(payload, correlation_id);
    return;
  }
  if (topic == "modules.zone.config") {
    handle_zone_config_event(event, payload);
    return;
  }
  if (topic == "modules.audio.system") {
    handle_system_event(event, payload);
    return;
  }
  if (topic == "modules.hifi.link" && event == "amplifier_link_recovered") {
    resync_active_zones("link-recovered");
    return;
  }
  if (topic == "modules.pcm" && event == "playback_stalled") {
    restart_stalled_shairport(parse_int_field(payload, "zoneId"));
  }
}

void Orchestrator::handle_session_event(const std::string& event,
                                        const std::string& payload_json,
                                        const std::string& correlation_id) {
  const int zone_id = parse_int_field(payload_json, "zoneId");
  if (zone_id <= 0) {
    return;
  }

  if (event == "active_begin") {
    on_active_begin(zone_id, correlation_id);
  } else if (event == "play_begin") {
    on_play_begin(zone_id, correlation_id);
  } else if (event == "play_end") {
    on_play_end(zone_id);
  } else if (event == "active_end") {
    on_active_end(zone_id, correlation_id);
  }
}

void Orchestrator::handle_volume_event(const std::string& payload_json,
                                       const std::string& correlation_id) {
  const int zone_id = parse_int_field(payload_json, "zoneId");
  const std::string volume_db = parse_string_field(payload_json, "volumeDb");
  if (zone_id <= 0 || volume_db.empty()) {
    return;
  }
  on_volume_changed(zone_id, volume_db, correlation_id);
}

void Orchestrator::handle_zone_config_event(const std::string& event,
                                            const std::string& payload_json) {
  if (event.find("airplay") != std::string::npos ||
      parse_int_field(payload_json, "sourceNumber") > 0) {
    refresh_airplay_source();
  }
}

void Orchestrator::handle_system_event(const std::string& event,
                                       const std::string& payload_json) {
  if (event != "page_state_changed") {
    return;
  }
  if (parse_int_field(payload_json, "page") == 0) {
    resync_airplay_after_page_end();
  }
}

std::string session_correlation(const std::string& correlation_id, const std::string& fallback) {
  return correlation_id.empty() ? fallback : correlation_id;
}

void Orchestrator::on_active_begin(int zone_id, const std::string& correlation_id) {
  const std::string id =
      session_correlation(correlation_id, "active-begin-z" + std::to_string(zone_id));
  active_airplay_zones_.insert(zone_id);
  client_.pcm_route("prewarm_capture", zone_id, id);
  publish_hifi_command("set_zone_power_source",
                       zone_power_source_payload(zone_id, airplay_source()), id);
}

void Orchestrator::on_play_begin(int zone_id, const std::string& correlation_id) {
  const std::string id =
      session_correlation(correlation_id, "play-begin-z" + std::to_string(zone_id));
  client_.pcm_route("route_start", zone_id, id);
  // Resetting NQPTP while another zone is already streaming glitches the DAC
  // feed. Only announce play-begin to NQPTP for the first active session.
  if (active_airplay_zones_.size() <= 1) {
    client_.nqptp_play_begin();
  }
  publish_hifi_command("set_zone_power_source",
                       zone_power_source_payload(zone_id, airplay_source()), id);
}

void Orchestrator::on_play_end(int /*zone_id*/) {
  // Track boundaries must not tear down PCM routing.
}

void Orchestrator::on_active_end(int zone_id, const std::string& incoming_correlation_id) {
  active_airplay_zones_.erase(zone_id);
  const std::string correlation_id =
      session_correlation(incoming_correlation_id, "active-end-z" + std::to_string(zone_id));
  // Power off immediately so zones turn off even when PCM router is slow or unavailable.
  publish_hifi_command("set_zone_power", zone_power_payload(zone_id, false), correlation_id);

  const std::string response = client_.pcm_route("route_end", zone_id, correlation_id);
  const int fallback_owner = client_.pcm_owner_from_response(response);
  if (fallback_owner > 0 && fallback_owner != zone_id) {
    client_.nqptp_play_begin();
    publish_hifi_command("set_zone_power_source",
                         zone_power_source_payload(fallback_owner, airplay_source()),
                         correlation_id);
  }
}

void Orchestrator::on_volume_changed(int zone_id, const std::string& volume_db,
                                     const std::string& correlation_id) {
  const int percent = volume_db_to_percent(volume_db);
  publish_hifi_command(
      "set_zone_volume", zone_volume_payload(zone_id, percent),
      session_correlation(correlation_id, "volume-z" + std::to_string(zone_id)));
}

void Orchestrator::resync_airplay_after_page_end() { resync_active_zones("page-resync"); }

void Orchestrator::resync_active_zones(const std::string& correlation_prefix) {
  if (active_airplay_zones_.empty()) {
    return;
  }

  std::vector<int> zones(active_airplay_zones_.begin(), active_airplay_zones_.end());
  std::sort(zones.begin(), zones.end());

  bool first = true;
  for (const int zone_id : zones) {
    const std::string correlation = correlation_prefix + "-z" + std::to_string(zone_id);
    if (first) {
      on_play_begin(zone_id, correlation);
      first = false;
      continue;
    }
    client_.pcm_route("route_join", zone_id, correlation);
    publish_hifi_command("set_zone_power_source",
                         zone_power_source_payload(zone_id, airplay_source()), correlation);
  }
}

void Orchestrator::restart_stalled_shairport(int zone_id) {
  if (zone_id < 1 || zone_id > 16) {
    return;
  }
  const std::string unit = "homepi-shairport@" + std::to_string(zone_id) + ".service";
  std::thread([unit]() {
    char* argv[] = {const_cast<char*>("sudo"),
                    const_cast<char*>("-n"),
                    const_cast<char*>("/bin/systemctl"),
                    const_cast<char*>("restart"),
                    const_cast<char*>(unit.c_str()),
                    nullptr};
    pid_t pid = 0;
    if (posix_spawnp(&pid, "sudo", nullptr, nullptr, argv, environ) != 0) {
      return;
    }
    int status = 0;
    waitpid(pid, &status, 0);
  }).detach();
}

int Orchestrator::airplay_source() const { return airplay_source_; }

int Orchestrator::volume_db_to_percent(const std::string& volume_db) const {
  const double db = std::atof(volume_db.c_str());
  double percent = ((db + 30.0) / 30.0) * 100.0;
  if (percent < 0.0) {
    percent = 0.0;
  }
  if (percent > 100.0) {
    percent = 100.0;
  }
  return static_cast<int>(std::lround(percent));
}

}  // namespace homepi::audio_orchestrator
