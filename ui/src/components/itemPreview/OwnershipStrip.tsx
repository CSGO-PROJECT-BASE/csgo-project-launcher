import { useEffect, useMemo, useState } from 'react';

import { Avatar } from '../Avatar';
import { bridge } from '../../bridge/bridge';
import type { ItemHistory, ItemHistoryPlayer } from '../../bridge/types';
import { useT } from '../../i18n/i18n';
import type { MessageKey } from '../../i18n/catalog';
import { useProfileNav } from '../../pages/profileNav';

/**
 * Who has held the item, in the corner of the 3D preview.
 *
 * Folded, it is the present owner's face. Hovering (or focusing) it unfolds
 * the chain of hands the item went through, newest nearest, each face
 * saying who, when and how it came to them -- the host's ownership_history,
 * which every unbox, drop, trade and trade-up writes a line to. A face is a
 * link to that player's profile.
 *
 * Fetched on its own, after the window opens, so a slow history never holds
 * the model back, and a host too old to answer `items/history` simply shows
 * no strip.
 */

interface Hand {
  player: ItemHistoryPlayer;
  /** Epoch seconds the item reached them, 0 when the log does not say. */
  at: number;
  reason: string;
}

const REASON_KEYS: Record<string, MessageKey> = {
  trade: 'itm.hist.reason.trade',
  market_sale: 'itm.hist.reason.market',
  case_opening: 'itm.hist.reason.unboxed',
  trade_up: 'itm.hist.reason.tradeup',
  drop: 'itm.hist.reason.drop',
  purchased: 'itm.hist.reason.shop',
  admin_spawn: 'itm.hist.reason.admin',
  season_reward: 'itm.hist.reason.season',
  referral_reward: 'itm.hist.reason.referral',
};

/**
 * The chain of holders, newest first, from the history rows (newest first).
 * Rows that keep the item in the same hands (a rename, a restore) are folded
 * into that holder's entry; the holder of record leads even when the log
 * never mentions them (an item older than the log).
 */
function handsOf(history: ItemHistory): Hand[] {
  const hands: Hand[] = [];
  for (const row of history.history) {
    const last = hands[hands.length - 1];
    if (last && last.player.steamId === row.to.steamId) continue;
    hands.push({ player: row.to, at: row.at, reason: row.reason });
  }
  if (history.owner.steamId && (hands.length === 0 || hands[0]?.player.steamId !== history.owner.steamId)) {
    hands.unshift({ player: history.owner, at: 0, reason: '' });
  }
  return hands;
}

// Who owned this item before.
export function OwnershipStrip({ dbItemId }: { dbItemId: number }) {
  const t = useT();
  const { openProfile } = useProfileNav();
  const [history, setHistory] = useState<ItemHistory | null>(null);
  const [open, setOpen] = useState(false);

  useEffect(() => {
    let cancelled = false;
    setHistory(null);
    bridge
      .invoke('items/history', { dbItemId })
      .then((result) => {
        if (!cancelled) setHistory(result);
      })
      .catch(() => {
        // Nothing to show: an old host, or an item the host never saw.
      });
    return () => {
      cancelled = true;
    };
  }, [dbItemId]);

  const hands = useMemo(() => (history ? handsOf(history) : []), [history]);
  if (hands.length === 0) return null;
  const owner = hands[0]!;
  const previous = hands.slice(1);

  const describe = (hand: Hand, index: number): string => {
    const who = hand.player.name || hand.player.steamId;
    const lines = [index === 0 ? t('itm.hist.owner').replace('{name}', who) : who];
    if (hand.reason) {
      const key = REASON_KEYS[hand.reason];
      lines.push(key ? t(key) : t('itm.hist.reason.other'));
    }
    if (hand.at > 0) lines.push(new Date(hand.at * 1000).toLocaleDateString());
    return lines.join('\n');
  };

  const face = (hand: Hand, index: number) => (
    <button
      key={`${hand.player.steamId}-${index}`}
      type="button"
      className={`preview3d__hand${index === 0 ? ' preview3d__hand--owner' : ''}`}
      title={describe(hand, index)}
      aria-label={describe(hand, index).replace(/\n/g, ', ')}
      onClick={() => {
        if (hand.player.steamId) openProfile(hand.player.steamId, hand.player.name);
      }}
    >
      <Avatar steamId={hand.player.steamId} persona={hand.player.name} size="sm" />
    </button>
  );

  return (
    <div
      className={`preview3d__owners${open ? ' preview3d__owners--open' : ''}`}
      onMouseEnter={() => setOpen(true)}
      onMouseLeave={() => setOpen(false)}
      onFocus={() => setOpen(true)}
      onBlur={(event) => {
        if (!event.currentTarget.contains(event.relatedTarget as Node | null)) setOpen(false);
      }}
    >
      {face(owner, 0)}
      {previous.length > 0 && (
        <>
          <span className="preview3d__owners-count" aria-hidden="true">
            +{previous.length}
          </span>
          <div className="preview3d__owners-chain" aria-label={t('itm.hist.previous').replace('{n}', String(previous.length))}>
            {previous.map((hand, index) => face(hand, index + 1))}
          </div>
        </>
      )}
    </div>
  );
}
