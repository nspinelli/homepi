import { useCallback, useEffect, useState } from "react";

import { getAppConfig } from "@/config/app-config.js";
import type { AudioApiResponse } from "@/types/audio-types.js";
import type { EventEnvelope } from "@/types/dashboard-types.js";
import type { PlayHistoryEntry, PlayHistoryPayload } from "@/types/play-history-types.js";

/** Maximum completed tracks kept on the homepage. */
export const PLAY_HISTORY_LIMIT = 20;

/**
 * Live play-history state for the homepage.
 */
export interface PlayHistoryState {
  /** Newest tracks first, capped at 20. */
  entries: PlayHistoryEntry[];
  /** True during the initial REST load. */
  loading: boolean;
  /** Load error message, when the history request failed. */
  error: string | null;
}

/**
 * Reads a history row from a loosely typed JSON object.
 * @param value - Raw history object.
 * @returns Parsed row, or null when the id is missing.
 */
function parseHistoryEntry(value: unknown): PlayHistoryEntry | null {
  if (!value || typeof value !== "object") {
    return null;
  }
  const row = value as Record<string, unknown>;
  const id = typeof row.id === "number" ? row.id : 0;
  if (id <= 0) {
    return null;
  }
  return {
    id,
    zoneId: typeof row.zoneId === "number" ? row.zoneId : 0,
    title: typeof row.title === "string" ? row.title : undefined,
    artist: typeof row.artist === "string" ? row.artist : undefined,
    album: typeof row.album === "string" ? row.album : undefined,
    durationMs: typeof row.durationMs === "number" ? row.durationMs : 0,
    playedAt: typeof row.playedAt === "string" ? row.playedAt : undefined,
    hasCoverArt: row.hasCoverArt === true,
    coverArtUrl: typeof row.coverArtUrl === "string" ? row.coverArtUrl : undefined,
  };
}

/**
 * Inserts a finished track at the front and keeps the newest 20 rows.
 * @param entries - Current history.
 * @param latest - Track that just finished.
 * @returns Updated history.
 */
export function prependPlayHistory(
  entries: PlayHistoryEntry[],
  latest: PlayHistoryEntry
): PlayHistoryEntry[] {
  return [latest, ...entries.filter((entry) => entry.id !== latest.id)].slice(0, PLAY_HISTORY_LIMIT);
}

/**
 * Loads recent play history and prepends tracks as they finish.
 * @returns History state.
 */
export function usePlayHistory(): PlayHistoryState {
  const [state, setState] = useState<PlayHistoryState>({
    entries: [],
    loading: true,
    error: null,
  });

  const refresh = useCallback(async () => {
    const config = getAppConfig();
    try {
      const response = await fetch(`${config.apiBaseUrl}/api/audio/history?limit=${PLAY_HISTORY_LIMIT}`);
      const body = (await response.json()) as AudioApiResponse<PlayHistoryPayload>;
      if (!body.ok || body.data === undefined) {
        throw new Error(body.error?.message ?? "Failed to load play history");
      }
      const entries = (body.data.entries ?? [])
        .map((entry) => parseHistoryEntry(entry))
        .filter((entry): entry is PlayHistoryEntry => entry !== null)
        .slice(0, PLAY_HISTORY_LIMIT);
      setState({ entries, loading: false, error: null });
    } catch (error) {
      setState((current) => ({
        ...current,
        loading: false,
        error: error instanceof Error ? error.message : "Failed to load play history",
      }));
    }
  }, []);

  useEffect(() => {
    void refresh();
  }, [refresh]);

  useEffect(() => {
    const config = getAppConfig();
    const source = new EventSource(config.eventsUrl);
    source.addEventListener("envelope", (event) => {
      try {
        const envelope = JSON.parse(event.data) as EventEnvelope;
        if (envelope.event !== "play_history_updated") {
          return;
        }
        const latest = parseHistoryEntry(envelope.payload.latest);
        if (!latest) {
          void refresh();
          return;
        }
        setState((current) => ({
          ...current,
          entries: prependPlayHistory(current.entries, latest),
          loading: false,
          error: null,
        }));
      } catch {
        /* ignore malformed events */
      }
    });
    return () => {
      source.close();
    };
  }, [refresh]);

  return state;
}
