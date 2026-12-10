# HomePi Service Health

## Layered health model

Every service reports three layers where applicable:

| Layer | Meaning |
|-------|---------|
| `process` | systemd unit state |
| `readiness` | socket available, service accepting commands |
| `domain` | feature actually usable (device present, controller responding) |

Do not treat `systemd active` as equivalent to feature availability.

## Health observer

`homepi-health` owns systemd/D-Bus observation, registry loading, socket checks, and domain probes via `getHealth` / `getSnapshot`.

Socket: `/run/homepi/health/health.sock`

Commands:

- `health.snapshot` — full system snapshot
- `health.module.get` — single client module
- `health.service.get` — single service with layered status
- `ping`

## Schema

System snapshot: [`core/health/schema/health-snapshot.schema.json`](../../core/health/schema/health-snapshot.schema.json)

Example service entry:

```json
{
  "service": "homepi-pcm-router",
  "process": "active",
  "readiness": "not_ready",
  "domain": "missing_device",
  "userMessage": "Playback routing is unavailable because the primary audio DAC is not connected."
}
```

## Module rollup

The audio module aggregates capability health from internal services. Each module includes `displayName`, `icon`, and `capabilities[]` for the status UI.

## C++ native services

Native daemons may continue using legacy `{method, correlationId}` NDJSON until migrated. Health probes accept both legacy and v1 messaging envelopes where documented.

## Backend proxy

`GET /api/health` and `GET /api/core/status` proxy `homepi-health`. When unreachable, backend returns `degraded` with an explicit user message — never fake `healthy`.

The probe reads `data.status`, `data.degraded`, `data.assignmentsDegraded`, and `data.userMessage` from legacy `getHealth` replies. Those sentences are what the status page shows.

## Audio recovery

Speaker, amplifier, and AirPlay recovery are event-driven. Nothing retries on a timer.

- USB hotplug is the speaker event. The first time the assigned speaker disappears, HomePi may reset that xHCI port once, and only when the kernel has just reported the host controller died. A normal unplug is shown and not reset. A fault that returns before the speaker has stayed present for 60 seconds stops further resets until it comes back and stays up.
- A tty remove, or a serial write to a deleted device node, opens `/dev/vHifi` once. The same node is not opened again until it is removed. A restored link publishes `modules.hifi.link` / `amplifier_link_recovered`, and the orchestrator sends power and AirPlay source once for zones that are already playing.
- Eight seconds with a playback owner and no copied frames publishes `modules.pcm` / `playback_stalled` once. The orchestrator restarts that AirPlay zone once. The latch stays through an owner bounce and clears only when frames are copied.

The audio page and home page show `speaker-cable`, `amplifier-link`, `zone-power`, and `playback-stall`. The same sentences are logged and appear on the status module.
