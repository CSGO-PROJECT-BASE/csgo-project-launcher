import { useEffect, useRef, useState } from 'react';

import { bridge } from '../bridge/bridge';
import type { BridgeStatus } from '../bridge/types';
import { useT } from '../i18n/i18n';
import './PendingFriendCode.css';

/**
 * The friend's code typed on the Sign Up screen, saved once the account
 * exists.
 *
 * It cannot be saved at the moment of signing up: the community server only
 * knows the account after the launcher has signed in and loaded it. So the
 * Sign Up screen keeps the code here, and this (mounted for a signed-in
 * player) hands it to referral/set as soon as the launcher is ready, trying
 * again for a short while if the server is not ready yet. The result is shown
 * once, in plain words, and can be closed. A code that the server refuses is
 * dropped after being shown, and can still be typed on the Friends page.
 *
 * Kept in browser storage only so a code survives the sign in itself. If the
 * storage is unavailable the code is simply lost, and the Friends page is the
 * way to enter it.
 */
const STORAGE_KEY = 'cs.pendingFriendCode';
const ATTEMPTS = 6;
const RETRY_MS = 5000;
// The server's final answers about a code: it does not exist, it is your own,
// you already entered one, you are too late, or they were invited by you.
// Anything else (a new account still being registered, a network hiccup, a
// busy server) is worth another try in a few seconds.
const FINAL_ANSWER = /does not belong|your own code|already entered|can only be entered|invited them|type your friend/i;

export function savePendingFriendCode(code: string): void {
  try {
    window.localStorage.setItem(STORAGE_KEY, code);
  } catch {
    // See above: the Friends page is the fallback.
  }
}

function readPending(): string {
  try {
    return window.localStorage.getItem(STORAGE_KEY) ?? '';
  } catch {
    return '';
  }
}

function clearPending(): void {
  try {
    window.localStorage.removeItem(STORAGE_KEY);
  } catch {
    // Nothing else to do.
  }
}

export function PendingFriendCode({ status }: { status: BridgeStatus }) {
  const t = useT();
  // Read through a ref so a language change does not restart the attempts.
  const tRef = useRef(t);
  tRef.current = t;
  const [result, setResult] = useState<{ ok: boolean; text: string } | null>(null);

  useEffect(() => {
    if (status !== 'ready') return;
    const code = readPending();
    if (!code) return;
    let cancelled = false;
    let timer: number | undefined;
    const attempt = (left: number) => {
      bridge
        .invoke('referral/set', { code })
        .then(() => {
          if (cancelled) return;
          clearPending();
          setResult({ ok: true, text: tRef.current('signup.friendCodeSaved').replace('{code}', code) });
        })
        .catch((reason: unknown) => {
          if (cancelled) return;
          const why = reason instanceof Error ? reason.message : String(reason);
          // A code the server has judged (unknown, your own, too late) is
          // shown at once; anything else is tried again.
          if (left > 1 && !FINAL_ANSWER.test(why)) {
            timer = window.setTimeout(() => attempt(left - 1), RETRY_MS);
            return;
          }
          clearPending();
          setResult({ ok: false, text: `${tRef.current('signup.friendCodeFailed').replace('{code}', code)} ${why}` });
        });
    };
    attempt(ATTEMPTS);
    return () => {
      cancelled = true;
      window.clearTimeout(timer);
    };
  }, [status]);

  if (!result) return null;
  return (
    <div className={`notice ${result.ok ? 'notice--positive' : 'notice--warning'} pending-code`} role="status">
      <span>{result.text}</span>
      <button type="button" className="pending-code__close" onClick={() => setResult(null)}>
        {t('signup.close')}
      </button>
    </div>
  );
}
