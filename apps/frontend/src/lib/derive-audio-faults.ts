import type { AudioSnapshot } from "@/types/audio-types.js";

/**
 * Fault shown on the audio and home pages.
 */
export interface AudioFault {
  /** Stable code for the fault. */
  code: "speaker-cable" | "amplifier-link" | "zone-power" | "playback-stall";
  /** Sentence describing what HomePi is doing about it. */
  message: string;
}

/**
 * Builds the current audio faults from the live snapshot.
 * A missing serial link field on a connected controller is not a fault.
 * @param snapshot - Current audio snapshot, or null before the first load.
 * @returns Faults in display order.
 */
export function deriveAudioFaults(snapshot: AudioSnapshot | null): AudioFault[] {
  if (!snapshot) {
    return [];
  }

  const faults: AudioFault[] = [];
  const owner = snapshot.pcm.ownerZoneId;
  const playing = snapshot.pcm.playback.playing || owner > 0;
  const dac = snapshot.pcm.dacState;
  const speakerDown =
    dac === "unavailable" || dac === "unassigned" || dac === "closed" || dac === "error";

  if (snapshot.speakerUserMessage && snapshot.speakerUserMessage.trim().length > 0) {
    faults.push({ code: "speaker-cable", message: snapshot.speakerUserMessage });
  } else if (playing && speakerDown) {
    faults.push({
      code: "speaker-cable",
      message:
        "The speaker USB device is not available. HomePi resets that USB port once, and only after the controller itself dies.",
    });
  }

  const link = snapshot.hifiSerialLink;
  const linkDown = link === "stale" || link === "down" || (link !== "live" && !snapshot.hifiConnected);
  if (linkDown) {
    faults.push({
      code: "amplifier-link",
      message:
        snapshot.hifiUserMessage?.trim() ||
        "The amplifier link is down. Zone commands are not reaching the amp.",
    });
  }

  if (snapshot.pcm.playbackStalled) {
    const zoneNumber = snapshot.pcm.playbackStallZone ?? owner;
    const zone = snapshot.zones.find((entry) => entry.zoneNumber === zoneNumber);
    const name = zone?.name?.trim() || (zoneNumber > 0 ? `Zone ${zoneNumber}` : "This zone");
    faults.push({
      code: "playback-stall",
      message: `${name} is connected but no audio samples are arriving. HomePi restarts that AirPlay zone once.`,
    });
  }

  if (snapshot.pcm.playback.playing && owner > 0) {
    const zone = snapshot.zones.find((entry) => entry.zoneNumber === owner);
    if (zone && (zone.power ?? 0) === 0) {
      const name = zone.name?.trim() || `Zone ${owner}`;
      faults.push({
        code: "zone-power",
        message: `${name} is playing, but the amplifier reports the zone is off.`,
      });
    }
  }

  return faults;
}
