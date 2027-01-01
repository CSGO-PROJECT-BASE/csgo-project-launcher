// Reads and changes the Discord link.

import { useCallback, useEffect, useRef, useState } from 'react';

import { bridge } from './bridge/bridge';
import type { BridgeStatus, CommandResult } from './bridge/types';

export type DiscordStatus = CommandResult<'discord/status'>;

/**
 * Every copy of useDiscord hears every fresh answer.
 *
 * The launcher reads the link in more than one place: the shell (which decides
 * whether the forced-link gate shows), the gate itself, and Settings. Only the
 * copy whose Connect button was pressed polls. Without this, the gate's copy
 * saw the link appear and stopped polling while the shell's copy still held
 * "not linked", so a player who had just linked stayed stuck on the gate until
 * the launcher was restarted.
 */
const listeners = new Set<(result: DiscordStatus) => void>();

function share(result: DiscordStatus): void {
  for (const listener of listeners) listener(result);
}

/**
 * The Discord link, and the connect flow around it.
 *
 * WHY THIS POLLS, WHEN NOTHING ELSE IN THIS APP DOES. Every other piece of
 * state here is pushed: the launcher knows when it changed and emits an event.
 * The Discord link is different in one specific way -- the moment it changes is
 * a click in the player's BROWSER, in a process this launcher cannot see and
 * gets no notification from. There is nothing to subscribe to.
 *
 * So the poll is bounded and only runs while a connect is actually in flight:
 * it starts when the player presses Connect, stops the moment the link appears,
 * and gives up after ~2 minutes on the assumption they closed the tab. It is
 * not a background poll and it is not running while you read this page.
 */
export function useDiscord(
  status: BridgeStatus,
  options: { retryUntilKnown?: boolean } = {},
): {
  discord: DiscordStatus | null;
  /** The link could not be checked -- distinct from "not linked". */
  error: string | null;
  /** True while waiting for the player to finish in their browser. */
  connecting: boolean;
  connect: () => void;
  unlink: () => void;
  refresh: () => Promise<void>;
} {
  const [discord, setDiscord] = useState<DiscordStatus | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [connecting, setConnecting] = useState(false);
  const poll = useRef<number | undefined>(undefined);
  const deadline = useRef(0);

  const read = useCallback(
    () =>
      bridge
        .invoke('discord/status')
        .then((result) => {
          setDiscord(result);
          setError(null);
          share(result);
          return result;
        })
        .catch((reason: unknown) => {
          // NOT treated as "not linked". Leaving `discord` at its previous
          // value means a linked player whose backend hiccuped keeps seeing
          // themselves as linked, which is both true and what they expect.
          setError(reason instanceof Error ? reason.message : String(reason));
          return null;
        }),
    [],
  );

  useEffect(() => {
    if (status !== 'ready') return;
    void read();
    const offDiscord = bridge.on('discord.changed', () => void read());
    // Asked again whenever the Steam sign-in changes. The first read happens
    // as the launcher opens, often before sign-in, when there is no Steam id
    // to ask about ("known: false"). Without this a player who signed in by
    // hand was never asked again, so the forced link never appeared for them.
    const offAuth = bridge.on('auth.changed', () => void read());
    return () => {
      offDiscord();
      offAuth();
    };
  }, [status, read]);

  // THE FORCED LINK MUST NOT BE SKIPPED BY ONE BAD MOMENT. When the bot could
  // not be asked (it restarted, the player's connection blinked) the launcher
  // lets the player in rather than locking everyone out during an outage. But
  // one failed read used to mean no gate for the whole session. The shell's
  // copy now asks again every 30 seconds until it has a real answer; the gate
  // appears as soon as that answer is "not linked". Only the shell passes
  // retryUntilKnown, so there is one retry loop, not one per screen.
  const retryUntilKnown = options.retryUntilKnown === true;
  // 23 Dec 2026: also while the host has not clearly said whether this
  // account may skip (a website player whose first answer failed): Later
  // appears as soon as it says yes. The launcher asks the host at most once a
  // minute whatever this does.
  const needsAnswer =
    error !== null ||
    discord === null ||
    !discord.known ||
    (!discord.linked && discord.optionalPending === true);
  useEffect(() => {
    if (!retryUntilKnown || status !== 'ready' || !needsAnswer || connecting) return;
    const timer = window.setInterval(() => void read(), 30_000);
    return () => window.clearInterval(timer);
  }, [retryUntilKnown, status, needsAnswer, connecting, read]);

  useEffect(() => {
    const listener = (result: DiscordStatus) => setDiscord(result);
    listeners.add(listener);
    return () => {
      listeners.delete(listener);
    };
  }, []);

  // Any pending poll dies with the component.
  useEffect(() => () => window.clearInterval(poll.current), []);

  const stopPolling = useCallback(() => {
    window.clearInterval(poll.current);
    poll.current = undefined;
    setConnecting(false);
  }, []);

  // Opens Discord's sign-in and waits until it is linked.
  const connect = useCallback(() => {
    setError(null);
    setConnecting(true);
    bridge
      .invoke('discord/connect')
      .then(() => {
        // Two minutes, checked every three seconds. Long enough to sign in to
        // Discord and read a consent screen; short enough that a player who
        // wandered off is not leaving a timer running all session.
        deadline.current = Date.now() + 120_000;
        window.clearInterval(poll.current);
        poll.current = window.setInterval(() => {
          if (Date.now() > deadline.current) {
            stopPolling();
            return;
          }
          void read().then((result) => {
            if (result?.linked) stopPolling();
          });
        }, 3000);
      })
      .catch((reason: unknown) => {
        setError(reason instanceof Error ? reason.message : String(reason));
        setConnecting(false);
      });
  }, [read, stopPolling]);

  const unlink = useCallback(() => {
    setError(null);
    bridge
      .invoke('discord/unlink')
      .then(() => void read())
      .catch((reason: unknown) => {
        setError(reason instanceof Error ? reason.message : String(reason));
      });
  }, [read]);

  // Resolves when this read has finished, answered or failed. The shell waits
  // on it after sign-in so it knows the answer is for the account that is
  // actually signed in, not one asked before sign-in.
  const refresh = useCallback(() => read().then(() => undefined), [read]);

  return { discord, error, connecting, connect, unlink, refresh };
}
