// NOT USED: how many players are searching and playing. No page shows it any more.

import './LobbyPopulation.css';
import { useT } from '../i18n/i18n';

/**
 * The two live population figures the lobby card always shows: how many players
 * are searching for a match anywhere, and how many are currently in a match.
 *
 * Both come straight from the coordinator's snapshot (playersSearching /
 * playersInGame), which sends them in every phase -- so this renders whether or
 * not the viewer is queueing. It decides nothing; it only labels the two numbers
 * it is handed. Queue time is deliberately NOT here: that is this player's own
 * clock, and it belongs beside the search button, not with the global counts.
 */
interface LobbyPopulationProps {
  searching: number;
  ingame: number;
  /** Game servers in use and in the pool. The figure is hidden when total is 0 (older host, or no pool). */
  serversBusy?: number;
  serversTotal?: number;
  /** Everyone with a launcher open, and matches being played. Hidden when -1 (older host). */
  online?: number;
  matches?: number;
}

function Stat({ value, label, title }: { value: number | string; label: string; title?: string }) {
  return (
    <span className="lobbypop__stat" title={title}>
      <span className="lobbypop__value">{value}</span>
      <span className="overline lobbypop__label">{label}</span>
    </span>
  );
}

export function LobbyPopulation({
  searching,
  ingame,
  serversBusy = 0,
  serversTotal = 0,
  online = -1,
  matches = -1,
}: LobbyPopulationProps) {
  const t = useT();
  // Never negative, even if a snapshot arrives malformed: a "-1 searching" line
  // reads as a bug to the player, and a floor of zero is the honest fallback.
  const searchingSafe = Math.max(0, searching);
  const ingameSafe = Math.max(0, ingame);

  // One row of equal tiles, number over label (8 Oct 2026): five figures
  // side by side wrapped unevenly, three on one line and two on the next.
  return (
    <div className="lobbypop" role="group" aria-label={t('ply.population')}>
      {/* Always shown, first. A host from before this figure existed sends
          nothing (-1): the tile says so with a dash rather than vanishing. */}
      <Stat
        value={online >= 0 ? Math.max(online, searchingSafe + ingameSafe) : '–'}
        label={t('play.online')}
        title={online >= 0 ? undefined : t('play.onlineUnknown')}
      />
      <Stat value={searchingSafe} label={t(searchingSafe === 1 ? 'play.searchingOne' : 'play.searchingMany')} />
      <Stat value={ingameSafe} label={t(ingameSafe === 1 ? 'play.inGameOne' : 'play.inGameMany')} />
      {matches >= 0 && (
        <Stat value={matches} label={t('play.matchesRunning')} />
      )}
      {serversTotal > 0 && (
        <Stat
          value={`${Math.min(Math.max(0, serversBusy), serversTotal)}/${serversTotal}`}
          label={t('play.serversInUse')}
        />
      )}
    </div>
  );
}
