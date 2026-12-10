import { deriveAudioFaults } from "@/lib/derive-audio-faults.js";
import type { AudioSnapshot } from "@/types/audio-types.js";

/**
 * Props for the audio fault banner.
 */
interface AudioFaultBannerProps {
  /** Live audio snapshot. Null before the first successful load. */
  snapshot: AudioSnapshot | null;
}

/**
 * Lists current audio faults. Hidden when there are none.
 * @param props - Snapshot to inspect.
 * @returns Banner, or null.
 */
export function AudioFaultBanner({ snapshot }: AudioFaultBannerProps): React.JSX.Element | null {
  const faults = deriveAudioFaults(snapshot);
  if (faults.length === 0) {
    return null;
  }

  return (
    <div className="mb-6 rounded-lg border border-destructive/40 bg-destructive/10 px-4 py-3" role="alert">
      <p className="text-sm font-medium text-foreground">Audio needs attention</p>
      <ul className="mt-2 space-y-1">
        {faults.map((fault) => (
          <li key={fault.code} className="text-sm text-foreground">
            {fault.message}
          </li>
        ))}
      </ul>
    </div>
  );
}
