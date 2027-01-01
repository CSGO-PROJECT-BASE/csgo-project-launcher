// The Friends page: who is online, adding and removing friends, and requests.

import { useCallback, useEffect, useMemo, useRef, useState } from 'react';

import { Avatar } from '../components/Avatar';
import { Panel } from '../components/Panel';
import { PlayerLink } from '../components/PlayerLink';
import { Presence } from '../components/Presence';
import { Button } from '../components/Button';
import { ConfirmButton } from '../components/ConfirmButton';
import { bridge } from '../bridge/bridge';
import { useFriends } from '../bridge/useBridge';
import type {
  BridgeStatus,
  FriendRequestRow,
  FriendRow,
  PlayerMatch,
} from '../bridge/types';
import { TradeCompose } from './TradeCompose';
import { ReferralPanel } from '../components/ReferralPanel';
import { useT } from '../i18n/i18n';
import './Friends.css';

interface FriendsProps {
  status: BridgeStatus;
}

/**
 * Ported from GraphicalClient::draw_social_backend -- the community path, which
 * is what a Steam-signed-in player actually sees.
 *
 * Search, requests and the roster. The Trade Center used to be the last panel
 * on this page and is now its own destination (pages/Trades.tsx) -- trading
 * does not need friendship, which the card itself says, and a trade
 * notification needs somewhere to send you.
 *
 * Composing an offer takes over the page rather than opening beside it: it
 * needs both inventories side by side, and the classic client gives it its own
 * screen for the same reason.
 *
 * Invite is offered only to a friend who is online, exactly as the GDI row
 * does -- an invite to someone whose launcher is closed goes nowhere.
 *
 * Every action is one native call into InventoryManager -- the same call the
 * classic launcher makes. This page sends a Steam id and a verb and shows what
 * the backend answers; it never decides whether an action was allowed.
 */

/** Unix seconds -> the reader's own locale, as a date they can recognise. */
function formatAdded(seconds: number): string {
  if (!seconds) return '';
  return new Date(seconds * 1000).toLocaleDateString(undefined, {
    day: 'numeric',
    month: 'short',
    year: 'numeric',
  });
}

export function Friends({ status }: FriendsProps) {
  const t = useT();
  // Read through a ref so the search and invite callbacks keep their identity.
  const tRef = useRef(t);
  tRef.current = t;
  const { roster, error, refresh } = useFriends(status);

  const [query, setQuery] = useState('');
  const [results, setResults] = useState<PlayerMatch[] | null>(null);
  const [searching, setSearching] = useState(false);
  const [notice, setNotice] = useState<string | null>(null);
  // Steam ids with a native call in flight, so a row can disable its own
  // buttons without freezing the rest of the list.
  const [busy, setBusy] = useState<ReadonlySet<string>>(new Set());
  // Set while composing an offer. Trading is not gated on friendship, so this
  // can be a search hit as easily as a friend.
  const [trading, setTrading] = useState<{ steamId: string; persona: string } | null>(null);

  // The panel promises suggestions as you type, so it has to actually search
  // as you type -- but not on every keystroke. The timer is cleared on each
  // change and on unmount, so no search outlives the page.
  const latestQuery = useRef(query);
  latestQuery.current = query;

  // Finds players.
  const runSearch = useCallback((text: string) => {
    const trimmed = text.trim();
    if (!trimmed) {
      setResults(null);
      return;
    }
    setSearching(true);
    bridge
      .invoke('friends/search', { query: trimmed })
      .then((result) => {
        // A slower earlier search must not overwrite a newer one's results.
        if (latestQuery.current.trim() !== trimmed) return;
        setResults(result.players);
        setNotice(result.players.length === 0 ? tRef.current('soc.friends.noMatch') : null);
      })
      .catch((reason: unknown) => {
        if (latestQuery.current.trim() !== trimmed) return;
        setResults(null);
        setNotice(reason instanceof Error ? reason.message : String(reason));
      })
      .finally(() => {
        if (latestQuery.current.trim() === trimmed) setSearching(false);
      });
  }, []);

  useEffect(() => {
    const trimmed = query.trim();
    if (trimmed.length < 2) {
      setResults(null);
      // 7 Oct 2026: a search still on its way when the box was emptied is
      // ignored when it answers, so nothing ever switched "Searching..." back
      // off and the button stayed stuck on it.
      setSearching(false);
      return;
    }
    const timer = window.setTimeout(() => runSearch(trimmed), 350);
    return () => window.clearTimeout(timer);
  }, [query, runSearch]);

  /**
   * One path for add / accept / remove.
   *
   * `refresh` runs on success AND on failure: a refusal often means the roster
   * already moved underneath this page -- the request was withdrawn, or someone
   * accepted from another device -- and re-reading is how the list stops
   * showing a button that cannot work.
   */
  const act = useCallback(
    (command: 'friends/add' | 'friends/accept' | 'friends/remove' | 'trade/block', steamId: string) => {
      setBusy((previous) => new Set(previous).add(steamId));
      setNotice(null);
      bridge
        .invoke(command, { steamId })
        .then((result) => setNotice(result.message))
        .catch((reason: unknown) => {
          setNotice(reason instanceof Error ? reason.message : String(reason));
        })
        .finally(() => {
          setBusy((previous) => {
            const next = new Set(previous);
            next.delete(steamId);
            return next;
          });
          refresh();
        });
    },
    [refresh],
  );

  /**
   * Invites a friend into the party.
   *
   * The host CREATES a party for the inviter when they are not in one, which
   * is why there is no "make a party first" step here -- the classic launcher
   * relies on the same behaviour.
   */
  const invite = useCallback((steamId: string) => {
    setBusy((previous) => new Set(previous).add(steamId));
    setNotice(null);
    bridge
      .invoke('party/invite', { steamId })
      .then(() => setNotice(tRef.current('soc.friends.inviteSent')))
      .catch((reason: unknown) => {
        setNotice(reason instanceof Error ? reason.message : String(reason));
      })
      .finally(() => {
        setBusy((previous) => {
          const next = new Set(previous);
          next.delete(steamId);
          return next;
        });
      });
  }, []);

  const startTrade = useCallback((steamId: string, persona: string) => {
    setNotice(null);
    setTrading({ steamId, persona });
  }, []);

  const { incoming, outgoing } = useMemo(() => {
    const requests = roster?.requests ?? [];
    return {
      incoming: requests.filter((request) => request.incoming),
      outgoing: requests.filter((request) => !request.incoming),
    };
  }, [roster]);

  // Ids already on the roster in any form, so search results offer Add only
  // where adding is a thing that can happen.
  const known = useMemo(() => {
    const ids = new Set<string>();
    for (const friend of roster?.friends ?? []) ids.add(friend.steamId);
    for (const request of roster?.requests ?? []) ids.add(request.steamId);
    if (roster?.steamId) ids.add(roster.steamId);
    return ids;
  }, [roster]);

  if (trading !== null) {
    return (
      <TradeCompose
        steamId={trading.steamId}
        persona={trading.persona}
        onClose={() => setTrading(null)}
      />
    );
  }

  if (status !== 'ready') {
    return (
      <Panel title={t('nav.friends')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{t('soc.notConnected')}</p>
          <p className="empty-state__detail">{t('soc.friends.notConnectedDetail')}</p>
        </div>
      </Panel>
    );
  }

  if (roster !== null && !roster.available) {
    return (
      <Panel title={t('nav.friends')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{t('soc.friends.offline')}</p>
          <p className="empty-state__detail">{t('soc.friends.offlineDetail')}</p>
        </div>
      </Panel>
    );
  }

  return (
    <>
      <Panel
        title={t('soc.friends.searchTitle')}
        subtitle={t('soc.friends.searchSubtitle')}
      >
        <form
          className="search"
          onSubmit={(event) => {
            event.preventDefault();
            runSearch(query);
          }}
        >
          <input
            className="field"
            type="text"
            value={query}
            placeholder={t('soc.friends.usernamePlaceholder')}
            spellCheck={false}
            autoComplete="off"
            onChange={(event) => setQuery(event.target.value)}
          />
          <Button type="submit" variant="primary" disabled={searching || !query.trim()}>
            {searching ? t('soc.friends.searching') : t('soc.friends.search')}
          </Button>
        </form>

        {results !== null && results.length > 0 && (
          <ul className="rows rows--results">
            {results.map((player) => (
              <li className="row" key={player.steamId}>
                <Avatar steamId={player.steamId} persona={player.persona} tone="secondary" />
                <div className="row__text">
                  <PlayerLink
                    className="row__name"
                    steamId={player.steamId}
                    persona={player.persona}
                  />
                  <span className="row__meta row__meta--mono">{player.steamId}</span>
                </div>
                <div className="row__actions">
                  <Button
                    disabled={busy.has(player.steamId)}
                    onClick={() => startTrade(player.steamId, player.persona || player.steamId)}
                  >
                    {t('soc.friends.trade')}
                  </Button>
                  {/* Trades overhaul: a block runs both ways -- no offers, no
                      requests, either direction -- and cancels anything open
                      between you. Lifted from Trades > Trade settings. */}
                  <ConfirmButton
                    variant="danger"
                    disabled={busy.has(player.steamId)}
                    title={t('soc.friends.blockHint')}
                    onConfirm={() => act('trade/block', player.steamId)}
                  >
                    {t('soc.friends.block')}
                  </ConfirmButton>
                  {known.has(player.steamId) ? (
                    <span className="row__note">{t('soc.friends.onList')}</span>
                  ) : (
                    <Button
                      variant="primary"
                      disabled={busy.has(player.steamId)}
                      onClick={() => act('friends/add', player.steamId)}
                    >
                      {t('soc.friends.add')}
                    </Button>
                  )}
                </div>
              </li>
            ))}
          </ul>
        )}

        {notice && <p className="notice">{notice}</p>}
        {error && <p className="notice notice--warning">{error}</p>}
      </Panel>

      {/* Stacked, always: the roster first, then anything you have sent.
          
          This was two side-by-side columns. Two things broke that. The first
          is that INCOMING requests are not here any more -- they are
          notifications, and they live behind the bell in the header, which is
          where something that arrives unprompted belongs. What is left in the
          request panel is only what YOU sent, which is usually nothing and
          never much, and giving that half the page was giving half the page to
          an empty box.
          
          The second is that the two columns only ever fitted at a maximised
          window. In a windowed one the content column is ~600px, each list got
          ~290px of it, and a row with an avatar, a name and three buttons does
          not fit in 290px -- so every row on the page wrapped or clipped. The
          media query that was supposed to catch that fired at 1212px of
          VIEWPORT, which is not the width the columns actually had.
          
          One column at every width fixes both, and needs no breakpoint. */}
      <Panel
        title={t('soc.friends.listTitle')}
        subtitle={t('soc.friends.connected').replace('{n}', String(roster?.friends.length ?? 0))}
      >
        {(roster?.friends.length ?? 0) === 0 ? (
          <p className="empty-state__detail">{t('soc.friends.emptyList')}</p>
        ) : (
          <ul className="rows rows--scroll">
            {roster?.friends.map((friend) => (
              <FriendListRow
                key={friend.steamId}
                friend={friend}
                busy={busy}
                act={act}
                invite={invite}
                trade={startTrade}
              />
            ))}
          </ul>
        )}
      </Panel>

      {/* Invite a friend: your code, a friend's code if you are new, and
          everyone you brought in with how many matches they have played. */}
      <ReferralPanel status={status} />

      {/* Sent requests only. Rendered only when there ARE any: an empty panel
          saying "you have not asked anyone to be your friend" is a page
          telling you off. */}
      {outgoing.length > 0 && (
        <Panel
          title={t('soc.friends.sentTitle')}
          subtitle={t('soc.friends.sentWaiting').replace('{n}', String(outgoing.length))}
        >
          <ul className="rows">
            {outgoing.map((request) => (
              <RequestRow key={request.steamId} request={request} busy={busy} act={act} />
            ))}
          </ul>
        </Panel>
      )}

      {/* Incoming requests are notifications now, but a player who came to
          this page to deal with them should not have to guess where they
          went. Shown only while there is something to point at. */}
      {incoming.length > 0 && (
        <p className="notice friends__elsewhere">
          {incoming.length === 1
            ? t('soc.friends.waiting.one')
            : t('soc.friends.waiting.other').replace('{n}', String(incoming.length))}
        </p>
      )}

      {/* The Trade Center was the last panel on this page for as long as this
          page has existed. Somebody who scrolls down here looking for it
          deserves to be told where trading is rather than to conclude it was
          removed. Unconditional, unlike the notice above: it is a signpost,
          not a count. Reworded (8 Oct 2026): Trades now sits under Skins in
          the sidebar, and a trade can be started there with any player. */}
      <p className="notice friends__elsewhere">
        {/* One sentence with a {trades} slot, so the page name can be bold in
            every language without splitting the sentence into two keys. */}
        {(() => {
          const [before, after] = t('soc.friends.tradesWhere').split('{trades}');
          return (
            <>
              {before}
              <strong>{t('nav.trades')}</strong>
              {after}
            </>
          );
        })()}
      </p>
    </>
  );
}

type Act = (command: 'friends/add' | 'friends/accept' | 'friends/remove' | 'trade/block', steamId: string) => void;
type Invite = (steamId: string) => void;
type Trade = (steamId: string, persona: string) => void;

function RequestRow({
  request,
  busy,
  act,
}: {
  request: FriendRequestRow;
  busy: ReadonlySet<string>;
  act: Act;
}) {
  const t = useT();
  const pending = busy.has(request.steamId);
  return (
    <li className="row">
      <Avatar steamId={request.steamId} persona={request.persona} tone="secondary" />
      <div className="row__text">
        <PlayerLink className="row__name" steamId={request.steamId} persona={request.persona} />
        <span className="row__meta">
          {request.incoming ? t('soc.friends.requestIncoming') : t('soc.friends.requestSent')}
          {request.addedAt ? ` - ${formatAdded(request.addedAt)}` : ''}
        </span>
      </div>
      {request.incoming ? (
        <div className="row__actions">
          <Button
            variant="primary"
            disabled={pending}
            onClick={() => act('friends/accept', request.steamId)}
          >
            {t('common.accept')}
          </Button>
          <Button disabled={pending} onClick={() => act('friends/remove', request.steamId)}>
            {t('common.decline')}
          </Button>
        </div>
      ) : (
        <Button disabled={pending} onClick={() => act('friends/remove', request.steamId)}>
          {t('common.cancel')}
        </Button>
      )}
    </li>
  );
}

function FriendListRow({
  friend,
  busy,
  act,
  invite,
  trade,
}: {
  friend: FriendRow;
  busy: ReadonlySet<string>;
  act: Act;
  invite: Invite;
  trade: Trade;
}) {
  const t = useT();
  const name = friend.persona || friend.steamId;
  const pending = busy.has(friend.steamId);
  const [more, setMore] = useState(false);
  return (
    <li className="row">
      <Avatar steamId={friend.steamId} persona={friend.persona} tone="accent" />
      <div className="row__text">
        <PlayerLink className="row__name" steamId={friend.steamId} persona={friend.persona} />
        <Presence label={friend.presence} />
      </div>
      <div className="row__actions">
        {/* `online` is the launcher's answer, not a reading of the label --
            an invite to a closed launcher goes nowhere. */}
        {/* 29 Nov 2026: Invite is a normal button, so a list of online
            friends is no longer a column of bright blue. An offline friend
            keeps an empty space where it would be, so Trade and More stay in
            the same place on every row. */}
        {friend.online ? (
          <Button disabled={pending} onClick={() => invite(friend.steamId)}>
            {t('soc.friends.invite')}
          </Button>
        ) : (
          <span className="friends__invite-gap" aria-hidden="true">
            <Button tabIndex={-1} disabled>{t('soc.friends.invite')}</Button>
          </span>
        )}
        <Button disabled={pending} onClick={() => trade(friend.steamId, name)}>
          {t('soc.friends.trade')}
        </Button>
        {/* Remove and Block sit behind More, and each needs a second click to
            confirm. They used to act on one click, right beside Invite. */}
        {more ? (
          <>
            <ConfirmButton disabled={pending} onConfirm={() => act('friends/remove', friend.steamId)}>
              {t('soc.friends.remove')}
            </ConfirmButton>
            <ConfirmButton
              variant="danger"
              disabled={pending}
              title={t('soc.friends.blockHint')}
              onConfirm={() => act('trade/block', friend.steamId)}
            >
              {t('soc.friends.block')}
            </ConfirmButton>
          </>
        ) : (
          <Button disabled={pending} aria-expanded={false} onClick={() => setMore(true)}>
            {t('sys.more')}
          </Button>
        )}
      </div>
    </li>
  );
}
