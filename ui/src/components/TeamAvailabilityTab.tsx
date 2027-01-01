import { useEffect, useState } from 'react';

import { Panel } from './Panel';
import { TeamAvailabilityGrid } from './TeamAvailabilityGrid';
import { bridge } from '../bridge/bridge';
import type { TeamAvailabilityBlock } from '../bridge/types';
import { useT } from '../i18n/i18n';

/**
 * The Availability tab: the weekly grid, editable on your own team by the
 * owner and managers. `nudge` is the host saying this team is in the top
 * eight with nothing set -- the Major scheduler has nothing to go on.
 */
export function TeamAvailabilityTab({
  teamId,
  editable,
  nudge = false,
  onNotice,
}: {
  teamId: string;
  editable: boolean;
  nudge?: boolean;
  onNotice: (text: string, tone: 'positive' | 'warning' | 'neutral') => void;
}) {
  const t = useT();
  const [blocks, setBlocks] = useState<TeamAvailabilityBlock[] | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [busy, setBusy] = useState(false);

  useEffect(() => {
    let cancelled = false;
    const read = () => {
      bridge
        .invoke('team/availability-get', { teamId })
        .then((result) => {
          if (!cancelled) {
            setBlocks(result.availability);
            setError(null);
          }
        })
        .catch((reason: unknown) => {
          if (!cancelled) setError(reason instanceof Error ? reason.message : String(reason));
        });
    };
    read();
    const stop = bridge.on('team.update', read);
    return () => {
      cancelled = true;
      stop();
    };
  }, [teamId]);

  const save = (next: TeamAvailabilityBlock[]) => {
    setBusy(true);
    bridge
      .invoke('team/availability-set', { blocks: next })
      .then((result) => onNotice(result.message, 'positive'))
      .catch((reason: unknown) => onNotice(reason instanceof Error ? reason.message : String(reason), 'warning'))
      .finally(() => setBusy(false));
  };

  return (
    <Panel
      title={t('tm.avail.title')}
      subtitle={t('tm.avail.subtitle')}
    >
      {/* Only while nothing is saved: the page passes `nudge` from the team's
          rank alone, and the warning sat above a grid that was already filled
          in (8 Oct 2026). */}
      {nudge && blocks !== null && blocks.length === 0 && (
        <p className="notice notice--warning">
          {t('tm.avail.nudge')}
        </p>
      )}
      {blocks === null ? (
        <p className="row__meta">{error ?? t('tm.avail.loading')}</p>
      ) : (
        <TeamAvailabilityGrid blocks={blocks} editable={editable} busy={busy} onSave={save} />
      )}
    </Panel>
  );
}
