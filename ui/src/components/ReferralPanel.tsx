import { useCallback, useEffect, useState } from 'react';

import { Panel } from './Panel';
import { Button } from './Button';
import { CopyButton } from './CopyButton';
import { PlayerLink } from './PlayerLink';
import { bridge } from '../bridge/bridge';
import type { BridgeStatus, ReferralFriend, ReferralView } from '../bridge/types';
import { useT } from '../i18n/i18n';
import './ReferralPanel.css';

/**
 * "Invite a friend", on the Friends page.
 *
 * Every player has a friend code. A new player (first 14 days, before their
 * fifth match) can type the code of whoever brought them in, here or when
 * signing up. Once the new player has finished five matches, the host gives
 * each of them one case from the season rewards' middle tier. The list shows
 * everyone this player brought in, how many matches each has played, and the
 * case received for them. The host checks every rule; this panel shows what
 * it is told.
 */
export function ReferralPanel({ status }: { status: BridgeStatus }) {
  const t = useT();
  const [view, setView] = useState<ReferralView | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [draft, setDraft] = useState('');
  const [busy, setBusy] = useState(false);
  const [saved, setSaved] = useState(false);

  const load = useCallback(() => {
    bridge
      .invoke('referral/view')
      .then((next) => {
        setView(next);
        setError(null);
      })
      .catch((reason: unknown) => setError(reason instanceof Error ? reason.message : String(reason)));
  }, []);

  useEffect(() => {
    if (status !== 'ready') return;
    load();
    // A case given while this page is open (a friend's fifth match) shows
    // up in the inventory; re-read so the list says so too.
    return bridge.on('inv.update', () => load());
  }, [status, load]);

  if (status !== 'ready' || (view === null && error === null)) return null;

  const save = () => {
    setBusy(true);
    bridge
      .invoke('referral/set', { code: draft })
      .then(() => {
        setSaved(true);
        setError(null);
        setDraft('');
        load();
      })
      .catch((reason: unknown) => setError(reason instanceof Error ? reason.message : String(reason)))
      .finally(() => setBusy(false));
  };

  return (
    <Panel
      title={t('referral.title')}
      subtitle={t('referral.subtitleCases').replace('{n}', String(view?.rewardCases || 9))}
    >
      {view && (
        <>
          <div className="referral__code">
            <span className="overline referral__label">{t('referral.yourCode')}</span>
            <span className="referral__value">{view.code}</span>
            <CopyButton value={view.code} />
          </div>

          {view.referredBy && (
            <p className="row__meta">
              {t('referral.invitedBy')}: {view.referredBy}
              {view.joinedCase && (
                <span className="referral__done">
                  {' · '}
                  {(view.joinedCases ?? 0) > 1
                    ? t('referral.receivedCases').replace('{n}', String(view.joinedCases))
                    : t('referral.youReceived').replace('{case}', view.joinedCase)}
                </span>
              )}
            </p>
          )}
          {saved && <p className="notice notice--positive">{t('referral.savedCase')}</p>}

          {view.canEnterCode && !view.referredBy && (
            <form
              className="referral__enter"
              onSubmit={(event) => {
                event.preventDefault();
                if (draft.trim() && !busy) save();
              }}
            >
              <label className="overline referral__label" htmlFor="referral-code">
                {t('referral.enterCode')}
              </label>
              <div className="referral__enter-row">
                <input
                  id="referral-code"
                  className="field"
                  type="text"
                  value={draft}
                  maxLength={16}
                  spellCheck={false}
                  autoComplete="off"
                  onChange={(event) => setDraft(event.target.value.toUpperCase())}
                />
                <Button variant="primary" disabled={busy || draft.trim() === ''} onClick={save}>
                  {t('referral.save')}
                </Button>
              </div>
            </form>
          )}

          <p className="overline referral__label referral__friends-title">
            {t('referral.friends')} · {view.friends.length}
          </p>
          {(view.creatorUsed ?? -1) >= 0 && (
            <p className="row__meta">
              {t('referral.creatorUsed').replace('{n}', String(view.creatorUsed))}
              {' · '}
              {t('referral.creatorRewarded').replace('{n}', String(view.creatorRewarded ?? 0))}
            </p>
          )}
          {view.friends.length === 0 ? (
            <p className="row__meta">{t('referral.noneYet')}</p>
          ) : (
            <ul className="referral__friends">
              {view.friends.map((friend) => (
                <FriendLine key={friend.steamId} friend={friend} needed={view.matchesNeeded} />
              ))}
            </ul>
          )}
        </>
      )}
      {error && <p className="notice notice--warning">{error}</p>}
    </Panel>
  );
}

// One invited friend.
function FriendLine({ friend, needed }: { friend: ReferralFriend; needed: number }) {
  const t = useT();
  const played = t(friend.matches === 1 ? 'referral.playedOne' : 'referral.played').replace(
    '{n}',
    String(friend.matches),
  );
  let reward: string;
  let rewardClass = 'row__meta';
  if (friend.refused) {
    reward = t('referral.noReward');
  } else if (friend.caseName) {
    reward = (friend.cases ?? 0) > 1
      ? t('referral.receivedCases').replace('{n}', String(friend.cases))
      : t('referral.youReceived').replace('{case}', friend.caseName);
    rewardClass = 'referral__done';
  } else if (friend.rewarded) {
    // Rewarded before the reward became a case (it was store credit then).
    reward = t('referral.rewardReceived');
    rewardClass = 'referral__done';
  } else if (friend.matches >= needed) {
    reward = t('referral.caseOnItsWay');
  } else {
    reward = t('referral.toGo').replace('{n}', String(friend.matches)).replace('{needed}', String(needed));
  }
  return (
    <li className="referral__friend">
      <span className="referral__friend-name">
        <PlayerLink steamId={friend.steamId} persona={friend.name} />
        <span className="row__meta"> · {played}</span>
      </span>
      <span className={rewardClass}>{reward}</span>
    </li>
  );
}
