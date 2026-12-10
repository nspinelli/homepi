import { describe, expect, it } from "vitest";

import type { AudioSnapshot } from "@/types/audio-types.js";

import { deriveAudioFaults } from "./derive-audio-faults.js";

/**
 * Builds a snapshot with the fields a fault test overrides.
 * @param patch - Fields to replace.
 * @returns Snapshot.
 */
function snapshot(patch: Partial<AudioSnapshot> = {}): AudioSnapshot {
  return {
    controller: {},
    zones: [{ zoneNumber: 8, name: "Office", power: 1 }],
    sources: [],
    groups: [],
    shairportZoneSettings: [],
    pcm: {
      ownerZoneId: 0,
      activeStack: [],
      dacState: "running",
      metadata: {},
      playback: { playing: false, positionMs: 0, durationMs: 0 },
    },
    services: {
      hifiSerial: "healthy",
      shairport: "healthy",
      pcmRouter: "healthy",
      nqptp: "healthy",
      metadata: "healthy",
    },
    hifiConnected: true,
    hifiSerialLink: "live",
    ...patch,
  };
}

describe("deriveAudioFaults", () => {
  it("returns nothing for a live system", () => {
    expect(deriveAudioFaults(snapshot())).toEqual([]);
  });

  it("shows the amplifier sentence once", () => {
    const faults = deriveAudioFaults(
      snapshot({
        hifiConnected: false,
        hifiSerialLink: "stale",
        hifiUserMessage: "The amplifier link dropped.",
      })
    );

    expect(faults.map((fault) => fault.code)).toEqual(["amplifier-link"]);
    expect(faults[0]?.message).toBe("The amplifier link dropped.");
  });

  it("shows a zone that is playing while the amp is off", () => {
    const faults = deriveAudioFaults(
      snapshot({
        zones: [{ zoneNumber: 8, name: "Office", power: 0 }],
        pcm: {
          ownerZoneId: 8,
          activeStack: [8],
          dacState: "running",
          metadata: {},
          playback: { playing: true, positionMs: 1, durationMs: 10 },
        },
      })
    );

    expect(faults.map((fault) => fault.code)).toEqual(["zone-power"]);
  });

  it("keeps a playback stall visible without adding a second copy", () => {
    const faults = deriveAudioFaults(
      snapshot({
        pcm: {
          ownerZoneId: 8,
          activeStack: [8],
          dacState: "running",
          playbackStalled: true,
          playbackStallZone: 8,
          metadata: {},
          playback: { playing: true, positionMs: 1, durationMs: 10 },
        },
      })
    );

    expect(faults.filter((fault) => fault.code === "playback-stall")).toHaveLength(1);
  });
});
