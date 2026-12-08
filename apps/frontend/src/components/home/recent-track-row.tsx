import { getAppConfig } from "@/config/app-config.js";
import type { PlayHistoryEntry } from "@/types/play-history-types.js";

/**
 * Props for one recent-track row.
 */
export interface RecentTrackRowProps {
  /** Completed track. */
  entry: PlayHistoryEntry;
  /** Display name for the zone that played the track. */
  zoneName: string;
}

/**
 * Formats a play-history timestamp for display.
 * @param playedAt - ISO timestamp from the history row.
 * @returns Locale date and time, or an empty string.
 */
function formatPlayedAt(playedAt: string | undefined): string {
  if (!playedAt) {
    return "";
  }
  const date = new Date(playedAt);
  if (Number.isNaN(date.getTime())) {
    return playedAt;
  }
  return date.toLocaleString(undefined, {
    month: "short",
    day: "numeric",
    hour: "numeric",
    minute: "2-digit",
  });
}

/**
 * One recent track with cover, title, and the zone that played it.
 * @param props - Track row data.
 * @returns Track row.
 */
export function RecentTrackRow({ entry, zoneName }: RecentTrackRowProps): React.JSX.Element {
  const config = getAppConfig();
  const coverSrc =
    entry.hasCoverArt && entry.coverArtUrl ? `${config.apiBaseUrl}${entry.coverArtUrl}` : "";
  const title = entry.title?.trim() || "Unknown track";
  const artist = entry.artist?.trim() || "Unknown artist";
  const album = entry.album?.trim() ?? "";
  const playedAt = formatPlayedAt(entry.playedAt);

  return (
    <li className="flex items-center gap-3 border-b border-border/60 py-3 last:border-b-0">
      {coverSrc ? (
        <img
          src={coverSrc}
          alt=""
          width={56}
          height={56}
          className="h-14 w-14 shrink-0 rounded-md object-cover bg-secondary"
        />
      ) : (
        <div className="h-14 w-14 shrink-0 rounded-md bg-secondary" aria-hidden />
      )}
      <div className="min-w-0 flex-1">
        <p className="truncate text-sm font-medium text-foreground">{title}</p>
        <p className="truncate text-sm text-muted-foreground">
          {artist}
          {album ? ` · ${album}` : ""}
        </p>
        <p className="truncate text-xs text-muted-foreground">
          {zoneName}
          {playedAt ? ` · ${playedAt}` : ""}
        </p>
      </div>
    </li>
  );
}
