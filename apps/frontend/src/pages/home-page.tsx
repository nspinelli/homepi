import { AudioBottomNav } from "@/components/audio/audio-bottom-nav.js";
import { AudioFaultBanner } from "@/components/audio/audio-fault-banner.js";
import { RecentTrackRow } from "@/components/home/recent-track-row.js";
import { useAudioModule } from "@/hooks/audio-module-provider.js";
import { usePlayHistory } from "@/hooks/use-play-history.js";
import type { HifiZone } from "@/types/audio-types.js";

/**
 * Resolves a zone display name from the audio snapshot.
 * @param zoneId - HiFi zone number.
 * @param zones - Current zone list.
 * @returns Zone name, or a numbered fallback.
 */
function zoneLabel(zoneId: number, zones: HifiZone[]): string {
  const zone = zones.find((entry) => entry.zoneNumber === zoneId);
  const name = zone?.name?.trim();
  if (name) {
    return name;
  }
  return zoneId > 0 ? `Zone ${zoneId}` : "Zone";
}

/**
 * Homepage showing the latest tracks played through the house.
 */
export function HomePage(): React.JSX.Element {
  const history = usePlayHistory();
  const { state: audioState } = useAudioModule();
  const zones = audioState.snapshot?.zones ?? [];

  return (
    <main className="mx-auto max-w-4xl px-4 pt-8 pb-28">
      <AudioBottomNav asLinks />
      {audioState.snapshotHydrated ? <AudioFaultBanner snapshot={audioState.snapshot} /> : null}
      <div className="mb-6">
        <h1 className="text-2xl font-semibold text-foreground">Recently played</h1>
        <p className="mt-1 text-sm text-muted-foreground">Last 20 tracks</p>
      </div>

      {history.loading ? (
        <p className="text-sm text-muted-foreground">Loading recent tracks…</p>
      ) : history.error ? (
        <p className="text-sm text-destructive">{history.error}</p>
      ) : history.entries.length === 0 ? (
        <p className="text-sm text-muted-foreground">
          No tracks yet. Play something over AirPlay and it will show up here when it finishes.
        </p>
      ) : (
        <ul>
          {history.entries.map((entry) => (
            <RecentTrackRow
              key={entry.id}
              entry={entry}
              zoneName={zoneLabel(entry.zoneId, zones)}
            />
          ))}
        </ul>
      )}
    </main>
  );
}
