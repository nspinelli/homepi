/**
 * One completed AirPlay track stored in play history.
 */
export interface PlayHistoryEntry {
  /** Database row id. */
  id: number;
  /** HiFi zone that owned playback. */
  zoneId: number;
  /** Track title when metadata included one. */
  title?: string;
  /** Track artist when metadata included one. */
  artist?: string;
  /** Album name when metadata included one. */
  album?: string;
  /** Track length in milliseconds. */
  durationMs: number;
  /** ISO timestamp when the track finished. */
  playedAt?: string;
  /** Whether a cover image was stored for this row. */
  hasCoverArt?: boolean;
  /** Relative cover URL served by the backend. */
  coverArtUrl?: string;
}

/**
 * Play-history list returned by GET /api/audio/history.
 */
export interface PlayHistoryPayload {
  /** Number of rows returned. */
  limit: number;
  /** Newest tracks first. */
  entries: PlayHistoryEntry[];
}
