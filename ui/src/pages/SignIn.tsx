import { useCallback, useEffect, useRef, useState } from 'react';

import { Button } from '../components/Button';
import { JoinScreen } from '../components/JoinScreen';
import { WindowControls } from '../components/WindowControls';
import { BACKDROP_URL, SMALL_LOGO_URL } from '../assets';
import { dragRegion } from '../window';
import { bridge } from '../bridge/bridge';
import type { AuthState, SignupStep } from '../bridge/types';
import { BAN_WITHOUT_WORDS, readBan, type BanNotice } from '../banNotice';
import { savePendingFriendCode } from '../components/PendingFriendCode';
import { useI18n, useT } from '../i18n/i18n';
import { findInviteCode } from '../inviteCodeText';
import './SignIn.css';

/**
 * Ported from GraphicalClient::draw_auth.
 *
 * The screen the web front end did not have. Without it, a launcher with no
 * valid remember-me token showed a signed-out client and put the reason in a
 * log file -- so a fresh install, an expired token, an invite gate and a ban
 * all looked identical, and all of them looked like a bug.
 *
 * There is no password field, and there never was one. Both tabs authenticate
 * through the Steam client running on this machine; Sign Up differs only in
 * consuming an invitation code where the community runs in closed mode.
 *
 * WINDOW DRAG. This screen replaces the whole shell, header included, so it is
 * also the only title bar the window has while it is up -- and it had none of
 * the behaviour. Dragging it did nothing except start an HTML5 image drag on
 * the backdrop, which is what "it ghost-drags the image" was.
 *
 * Two halves fix that, and both are needed:
 *
 *   - The screen is a drag region (`dragRegion()` from window.ts -- the exact
 *     mechanism the header uses: a real native call, because
 *     `-webkit-app-region` is an Electron extension WebView2 does not have).
 *     `isInteractive` exempts the tabs, the field, the checkbox and the button,
 *     so every control still works.
 *   - The images cannot be dragged. `draggable={false}` stops the dragstart
 *     event, and the global `img { -webkit-user-drag: none }` rule in
 *     global.css stops the ghost image. Without BOTH, the browser's drag wins
 *     the pointerdown before the native move loop ever starts.
 *
 * The caption buttons come with it. A screen you cannot close or minimise is
 * its own bug, and it was masked by the same missing chrome.
 */

/**
 * Getting an invitation code (22 Dec 2026). 226 of 544 new installs since
 * 25 Nov signed in with Steam and stopped at the code box, which never said
 * where a code comes from. Codes come from the Discord check: join, press
 * Start verification in #verify, and the bot sends the code almost at once
 * (a case it cannot decide goes to staff, so that is said too). Who gets a
 * code and how strict the check is are the owner's rules and are not changed
 * here: nobody gets in without a code.
 */
const DISCORD_INVITE = 'https://discord.gg/your-invite';

/** Where the player's request is up to, as the host says (auth/invite-state). */
type InviteState = 'player' | 'code' | 'checking' | 'staff' | 'fix' | 'denied' | 'none';

/** Which of the host's refusals a sign-up error is (its English wording, inventory_repository_invites.cpp). */
type CodeProblem = 'wrong' | 'used' | 'expired' | 'revoked' | 'other' | 'tooMany' | 'required';

function codeProblem(message: string): CodeProblem | null {
  if (/invite-only|invite_required/i.test(message)) return 'required';
  if (/too many wrong codes/i.test(message)) return 'tooMany';
  if (/different Steam account/i.test(message)) return 'other';
  if (/expired/i.test(message)) return 'expired';
  if (/revoked/i.test(message)) return 'revoked';
  if (/already been used|already redeemed/i.test(message)) return 'used';
  if (/does not exist|was not accepted/i.test(message)) return 'wrong';
  return null;
}

const PROBLEM_STEP: Record<CodeProblem, SignupStep | null> = {
  wrong: 'code_wrong',
  used: 'code_used',
  expired: 'code_expired',
  revoked: 'code_wrong',
  other: 'code_other_account',
  tooMany: 'code_too_many',
  required: null,
};

const STATE_STEP: Partial<Record<InviteState, SignupStep>> = {
  code: 'code_state_code',
  checking: 'code_state_check',
  staff: 'code_state_staff',
  fix: 'code_state_fix',
  denied: 'code_state_denied',
};

function countStep(step: SignupStep) {
  void bridge.invoke('auth/signup-step', { step }).catch(() => undefined);
}

interface SignInProps {
  auth: AuthState;
  onSignedIn: () => void;
}

type Tab = 'signin' | 'signup';

/** Only ever shown to an admin (22 Dec 2026), like the admin pages in English only. */
const ADMIN_TICKET =
  'This is an admin account, so staff on Discord can\'t let you in. Try Sign in through Steam again first. If Steam ' +
  'is down, give the code below to the owner yourself, by voice or in person. He can let this launcher in from the VPS. ' +
  'Then press Try again within 30 minutes.';

/**
 * When a ban ends, in the player's own time and wording.
 *
 * The server words it in UTC ("2026-10-11 18:00 UTC"), which is right for a
 * log and wrong for somebody reading it at home. Anything that is not in that
 * exact shape is shown as it came rather than guessed at.
 */
function banEndText(until: string): string {
  const parts = /^(\d{4})-(\d{2})-(\d{2}) (\d{2}):(\d{2}) UTC$/.exec(until);
  if (!parts) return until;
  const when = new Date(
    Date.UTC(Number(parts[1]), Number(parts[2]) - 1, Number(parts[3]), Number(parts[4]), Number(parts[5])),
  );
  if (Number.isNaN(when.getTime())) return until;
  return when.toLocaleString(undefined, { dateStyle: 'medium', timeStyle: 'short' });
}

export function SignIn({ auth, onSignedIn }: SignInProps) {
  const [tab, setTab] = useState<Tab>('signin');
  const t = useT();
  const [inviteCode, setInviteCode] = useState('');
  // A friend's (or a creator's) code, typed while signing up. It cannot be
  // saved until the account exists on the community server, so it is kept
  // and applied right after sign in (components/PendingFriendCode.tsx).
  const [friendCode, setFriendCode] = useState('');
  const [remember, setRemember] = useState(true);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState<string | null>(null);
  // The identity lock screen's ticket (14 Nov 2026).
  const [ticketNote, setTicketNote] = useState('');
  const [ticketBusy, setTicketBusy] = useState(false);
  const [ticketSent, setTicketSent] = useState<string | null>(null);
  const [adminCode, setAdminCode] = useState('');
  // Signing in through Steam in the browser (22 Dec 2026).
  const [steamWaiting, setSteamWaiting] = useState(false);
  const [cannotOpenSteam, setCannotOpenSteam] = useState(false);
  // Getting an invitation code (22 Dec 2026).
  const [inviteState, setInviteState] = useState<InviteState | null>(null);
  const [retryAt, setRetryAt] = useState(0);
  const [pasted, setPasted] = useState(false);
  const [clipboardEmpty, setClipboardEmpty] = useState(false);
  const [problem, setProblem] = useState<CodeProblem | null>(null);
  // The website's way to verify without Discord (Discord is blocked in
  // Russia). Hidden until the host sends its address.
  const [webVerifyUrl, setWebVerifyUrl] = useState('');
  // A code from the website's csgoproject://invite/ link: put in the box
  // and shown, never sent until the player presses the button.
  const [fromLink, setFromLink] = useState(false);
  // The host only gives the whole answer (with staff, needs a Steam change,
  // did not pass) after a Steam sign-in from this PC's browser. This marks a
  // Sign in through Steam that was only for that, so it asks again instead of
  // signing up.
  const [proven, setProven] = useState(false);
  const proofForState = useRef(false);
  // Join in the launcher, no code (27 Dec 2026, components/JoinScreen.tsx).
  // Shown only once the host says it is on (auth/invite-state), so with it off
  // the code box is there straight away, as before (29 Dec 2026).
  const [joinOn, setJoinOn] = useState(false);
  const [useCode, setUseCode] = useState(false);
  // They pressed "I have an invite code", so there is a form to go back to.
  // Not when the host sent them here because joining is off (30 Dec 2026).
  const [choseCode, setChoseCode] = useState(false);
  const [joinProofTick, setJoinProofTick] = useState(0);
  // A ban the host told us of while signing up, before there is an account
  // (30 Dec 2026, banNotice.ts). Shown in place of Sign Up, never the code box.
  const [ban, setBan] = useState<BanNotice | null>(null);
  const { language } = useI18n();

  const startSteam = () => {
    setError(null);
    bridge
      .invoke('auth/steam-proof', { what: 'start' })
      .then(() => setSteamWaiting(true))
      .catch((reason: unknown) => setError(reason instanceof Error ? reason.message : String(reason)));
  };

  const stopSteam = () => {
    setSteamWaiting(false);
    // A cancelled "See the full answer" must not turn the next Steam sign-in
    // into another look at the answer (review round 2).
    proofForState.current = false;
    void bridge.invoke('auth/steam-proof', { what: 'cancel' }).catch(() => undefined);
  };

  // Opens a support ticket.
  const openTicket = () => {
    setTicketBusy(true);
    setError(null);
    bridge
      .invoke('auth/identity-ticket', { note: ticketNote.trim() })
      .then((answer) => {
        const n = answer.ticket;
        if (answer.state === 'vps') {
          setTicketSent(ADMIN_TICKET);
          setAdminCode(answer.matchCode ?? '');
          return;
        }
        const text =
          answer.state === 'fine'
            ? t('sys.idlock.fine')
            : answer.state === 'waiting'
              ? t('sys.idlock.waiting')
              : answer.state === 'soon'
                ? t('sys.idlock.soon')
                : answer.discordLinked
                  ? t('sys.idlock.sent.linked')
                  : t('sys.idlock.sent.unlinked');
        setTicketSent(text.split('{n}').join(n));
      })
      .catch((reason: unknown) => {
        setError(reason instanceof Error ? reason.message : String(reason));
      })
      .finally(() => setTicketBusy(false));
  };

  const submit = () => signInWith(inviteCode.trim());

  // Somebody let in through the form needs no code: one left in the box from a
  // look at the code screen is not sent (30 Dec 2026).
  const signInWith = (code: string) => {
    setBusy(true);
    setError(null);
    setProblem(null);
    if (tab === 'signup' && code) countStep('code_tried');
    bridge
      .invoke('auth/sign-in', {
        register: tab === 'signup',
        inviteCode: code,
        rememberMe: remember,
      })
      .then(() => {
        if (tab === 'signup') countStep('signed_up');
        setInviteCode('');
        if (tab === 'signup' && friendCode.trim()) {
          savePendingFriendCode(friendCode.trim());
        }
        onSignedIn();
      })
      .catch((reason: unknown) => {
        const message = reason instanceof Error ? reason.message : String(reason);
        const kind = auth.inviteRequired ? codeProblem(message) : null;
        if (kind) {
          // Shown in the player's language under the code box, not as the
          // host's English. A sign in with no account goes to Sign Up.
          setProblem(kind);
          const step = PROBLEM_STEP[kind];
          if (step) countStep(step);
          if (kind === 'required') setTab('signup');
          return;
        }
        setError(message);
      })
      .finally(() => setBusy(false));
  };

  // Where this Steam account's request is up to. A brand-new player lands on
  // Sign Up rather than Sign In; somebody who already has an account is told
  // to use Sign In.
  const ready0 = auth.steamDetected && auth.steamId !== '0';
  // A banned account gets the ban as the error here. byHand: the player
  // pressed Check again, so an answer without a ban ends the ban screen.
  const askState = useCallback((byHand = false): Promise<void> => {
    if (!auth.inviteRequired || !auth.backendInvites || !ready0) return Promise.resolve();
    return bridge
      .invoke('auth/invite-state')
      .then((answer) => {
        setBan((before) => (before && (byHand || before.known) ? null : before));
        setInviteState(answer.state);
        setRetryAt(answer.retryAt);
        setProven(answer.proven === true);
        setWebVerifyUrl(answer.webVerifyUrl?.startsWith('https://') ? answer.webVerifyUrl : '');
        setJoinOn(answer.join === true);
        const step = STATE_STEP[answer.state];
        if (step) countStep(step);
      })
      .catch((reason: unknown) => {
        setInviteState(null);
        const found = readBan(reason instanceof Error ? reason.message : String(reason));
        if (found) setBan(found);
      });
  }, [auth.inviteRequired, auth.backendInvites, ready0]);

  const askStateRef = useRef(askState);
  askStateRef.current = askState;

  // Asked again when Steam changes to another account: a ban belongs to one.
  useEffect(() => {
    setBan(null);
    void askState();
  }, [askState, auth.steamId]);

  const backToForm = () => {
    setUseCode(false);
    setChoseCode(false);
    setProblem(null);
    setError(null);
  };

  const seeWholeAnswer = () => {
    proofForState.current = true;
    startSteam();
  };

  useEffect(() => {
    if (inviteState && inviteState !== 'player') setTab('signup');
  }, [inviteState]);

  // While the code box is empty: ask again now and then (a check can finish
  // while they look), and take a code from the clipboard as soon as one is
  // copied. Only the code ever comes back from the clipboard, never the rest.
  const codeBoxShown = tab === 'signup' && auth.inviteRequired && !ban;
  const codeEmpty = inviteCode.trim() === '';
  const joining = joinOn && !useCode;
  useEffect(() => {
    if (!codeBoxShown) return;
    countStep('signup_shown');
  }, [codeBoxShown]);

  // The last code put in by itself: never put back by itself once the player
  // has cleared it (review round 2). Paste code still puts it back.
  const lastAutoCode = useRef('');
  // Pastes the invite code.
  const takeClipboard = useCallback(
    (byHand: boolean) => {
      bridge
        .invoke('auth/clipboard-code', { auto: !byHand })
        .then((answer) => {
          if (answer.code && !byHand && answer.code === lastAutoCode.current) return;
          if (answer.code) {
            if (!byHand) lastAutoCode.current = answer.code;
            setInviteCode(answer.code);
            setPasted(true);
            setClipboardEmpty(false);
            setProblem(null);
            countStep('code_pasted');
          } else if (byHand) {
            setClipboardEmpty(true);
          }
        })
        .catch(() => undefined);
    },
    [],
  );

  useEffect(() => {
    if (!codeBoxShown || !codeEmpty) return;
    takeClipboard(false);
    const onFocus = () => takeClipboard(false);
    window.addEventListener('focus', onFocus);
    const clip = window.setInterval(() => takeClipboard(false), 2000);
    // Once a minute: the host limits how often one PC may ask. Not while the
    // join screen is up: it asks for itself (30 Dec 2026).
    const state = joining ? 0 : window.setInterval(() => void askState(), 60000);
    return () => {
      window.removeEventListener('focus', onFocus);
      window.clearInterval(clip);
      window.clearInterval(state);
    };
  }, [codeBoxShown, codeEmpty, joining, takeClipboard, askState]);

  // The website's link (csgoproject://invite/<CODE>) leaves the code with
  // the launcher, whether it was started by the link or already open. Asked
  // every two seconds while this screen is up, and when the window is raised.
  useEffect(() => {
    const take = () => {
      bridge
        .invoke('auth/pending-invite')
        .then((answer) => {
          if (!answer.code) return;
          setTab('signup');
          setInviteCode(answer.code);
          setFromLink(true);
          setPasted(false);
          setProblem(null);
          countStep('code_from_link');
        })
        .catch(() => undefined);
    };
    take();
    window.addEventListener('focus', take);
    const timer = window.setInterval(take, 2000);
    return () => {
      window.removeEventListener('focus', take);
      window.clearInterval(timer);
    };
  }, []);

  const openWebVerify = () => {
    if (!webVerifyUrl) return;
    countStep('web_verify_pressed');
    bridge.invoke('shell/open-external', { url: webVerifyUrl }).catch(() => undefined);
  };

  const openDiscord = () => {
    countStep('get_code_pressed');
    bridge.invoke('shell/open-external', { url: DISCORD_INVITE }).catch(() => undefined);
  };

  // Once a second while the browser is open. Ready means Steam has said who
  // this is: signing in again carries that to the community server.
  useEffect(() => {
    if (!steamWaiting) return;
    const timer = window.setInterval(() => {
      bridge
        .invoke('auth/steam-proof', { what: 'status' })
        .then((answer) => {
          if (answer.state === 'waiting') return;
          setSteamWaiting(false);
          if (answer.state !== 'ready') proofForState.current = false;
          if (answer.state === 'ready') {
            if (proofForState.current) {
              proofForState.current = false;
              void askStateRef.current();
              setJoinProofTick((n) => n + 1);
            } else {
              submit();
            }
          }
          else if (answer.error) setError(answer.error);
        })
        .catch(() => undefined);
    }, 1000);
    return () => window.clearInterval(timer);
    // submit reads the form as it is at that moment and never changes what is
    // being waited for.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [steamWaiting]);

  const ready = auth.steamDetected && auth.steamId !== '0';
  const needsCode = tab === 'signup' && auth.inviteRequired;
  // Join in the launcher in place of the code box (27 Dec 2026).
  const joinMode = needsCode && auth.backendInvites && ready && joinOn && !useCode;

  // Banned. The form is replaced, not added to: there is nothing here this
  // account can do, and a sign-in button under "you are banned" reads as if
  // there were. What is left is what the player needs to know -- that it is a
  // ban, why, and when it ends -- and one button that asks the server again,
  // so somebody whose ban was lifted gets back in without restarting.
  //
  // This is also what a player sees the moment they are banned with the
  // launcher open: the launcher closes the game, signs them out and lands
  // here (web_view_host_sign_in.cpp, enforce_ban_if_refused).
  //
  // 30 Dec 2026: also what somebody banned with no account here sees on Sign
  // Up. The code screen said nothing about the ban.
  const signUpBan = tab === 'signup' ? ban : null;
  const recheckBan = () => {
    if (auth.banned) {
      setBan(null);
      submit();
      return;
    }
    setBusy(true);
    void askState(true).finally(() => setBusy(false));
  };
  if (auth.banned || signUpBan) {
    const banReason = auth.banned ? auth.banReason : (signUpBan?.reason ?? '');
    const banUntil = auth.banned ? auth.banUntil : (signUpBan?.until ?? '');
    const wordsKnown = auth.banned || signUpBan?.known === true;
    return (
      <div className="auth" {...dragRegion()}>
        <img
          className="auth__backdrop"
          src={BACKDROP_URL}
          alt=""
          aria-hidden="true"
          draggable={false}
        />
        <div className="auth__caption">
          <WindowControls />
        </div>

        <div className="auth__panel">
          <div className="auth__brand">
            <img
              className="auth__mark"
              src={SMALL_LOGO_URL}
              alt=""
              aria-hidden="true"
              draggable={false}
            />
            <div>
              <p className="auth__wordmark">CS:GO</p>
              <p className="auth__wordmark auth__wordmark--bottom">PROJECT</p>
            </div>
          </div>

          <div className="auth__ban" role="alert">
            <p className="auth__ban-title">{t('sys.banned.title')}</p>
            <p className="auth__ban-body">{t('sys.banned.body')}</p>
          </div>

          <div className="auth__steam">
            <span className="overline">{t('sys.banned.account')}</span>
            <span className="auth__persona">{auth.personaName || auth.steamId}</span>
          </div>

          {wordsKnown && (
            <>
              <div className="auth__steam">
                <span className="overline">{t('sys.banned.reason')}</span>
                <span className="auth__ban-reason">
                  {banReason.trim() || t('sys.banned.noReason')}
                </span>
              </div>

              <div className="auth__steam">
                <span className="overline">{t('sys.banned.ends')}</span>
                <span className="auth__ban-reason">
                  {banUntil ? banEndText(banUntil) : t('sys.banned.permanent')}
                </span>
              </div>
            </>
          )}

          <p className="auth__hint">{t('sys.banned.appeal')}</p>

          <Button className="auth__submit" disabled={busy || !ready} onClick={recheckBan}>
            {busy ? t('sys.banned.checking') : t('sys.banned.recheck')}
          </Button>
        </div>
      </div>
    );
  }

  // Locked: the account's sign-in belongs to another launcher (14 Nov 2026), or
  // the community server wants to know the account is really theirs (22 Dec
  // 2026). Like the ban screen, the form is replaced. The player lets
  // themselves in through Steam's own page in the browser; a ticket for staff
  // is only for somebody who cannot open that page, with Try again for after. Reached from a refused sign-in (web_view_host_sign_in.cpp,
  // finish_sign_in), which has already signed the player back out.
  if (auth.identityLocked) {
    // A host from before 22 Dec 2026 only knows the ticket.
    const onlyTicket = auth.steamProof === false;
    return (
      <div className="auth" {...dragRegion()}>
        <img
          className="auth__backdrop"
          src={BACKDROP_URL}
          alt=""
          aria-hidden="true"
          draggable={false}
        />
        <div className="auth__caption">
          <WindowControls />
        </div>

        <div className="auth__panel">
          <div className="auth__brand">
            <img
              className="auth__mark"
              src={SMALL_LOGO_URL}
              alt=""
              aria-hidden="true"
              draggable={false}
            />
            <div>
              <p className="auth__wordmark">CS:GO</p>
              <p className="auth__wordmark auth__wordmark--bottom">PROJECT</p>
            </div>
          </div>

          <div className="auth__ban" role="alert">
            <p className="auth__ban-title">{t('sys.idlock.title')}</p>
            <p className="auth__ban-body">{t(onlyTicket ? 'sys.idlock.body' : 'sys.steamproof.body')}</p>
          </div>

          <div className="auth__steam">
            <span className="overline">{t('sys.banned.account')}</span>
            <span className="auth__persona">{auth.personaName || auth.steamId}</span>
          </div>

          {onlyTicket ? null : steamWaiting ? (
            <>
              <p className="notice" role="status">
                {t('sys.steamproof.waiting').split('{name}').join(auth.personaName || auth.steamId)}
              </p>
              <Button className="auth__submit" onClick={stopSteam}>
                {t('sys.steamproof.cancel')}
              </Button>
            </>
          ) : (
            <Button variant="primary" className="auth__submit" disabled={busy || !ready} onClick={startSteam}>
              {busy ? t('sys.banned.checking') : t('sys.steamproof.button')}
            </Button>
          )}

          {!onlyTicket && !cannotOpenSteam && !ticketSent ? (
            <Button className="auth__submit" onClick={() => setCannotOpenSteam(true)}>
              {t('sys.steamproof.cannot')}
            </Button>
          ) : ticketSent ? (
            <>
              <p className="notice auth__ticket-sent" role="status">{ticketSent}</p>
              {adminCode && <p className="notice" role="status">Your code: {adminCode}</p>}
            </>
          ) : (
            <>
              <p className="auth__hint">{t(onlyTicket ? 'sys.idlock.hint' : 'sys.steamproof.ticketHint')}</p>
              <label className="auth__field">
                <span className="overline">{t('sys.idlock.note')}</span>
                <input
                  className="field"
                  type="text"
                  value={ticketNote}
                  maxLength={300}
                  placeholder={t('sys.idlock.note.placeholder')}
                  autoComplete="off"
                  onChange={(event) => setTicketNote(event.target.value)}
                />
              </label>
              <Button
                className="auth__submit"
                disabled={ticketBusy || !ready}
                onClick={openTicket}
              >
                {ticketBusy ? t('sys.idlock.sending') : t('sys.idlock.open')}
              </Button>
            </>
          )}

          {error && <p className="notice notice--warning auth__error">{error}</p>}

          {(onlyTicket || cannotOpenSteam || ticketSent) && (
            <Button className="auth__submit" disabled={busy || !ready} onClick={submit}>
              {busy ? t('sys.banned.checking') : t('sys.idlock.retry')}
            </Button>
          )}
        </div>
      </div>
    );
  }

  return (
    <div className="auth" {...dragRegion()}>
      <img
        className="auth__backdrop"
        src={BACKDROP_URL}
        alt=""
        aria-hidden="true"
        draggable={false}
      />

      {/* Pinned to the top-right of the window, outside the card: while this
          screen is up there is no header, and therefore nowhere else for them
          to be. */}
      <div className="auth__caption">
        <WindowControls />
      </div>

      <div className={`auth__pair${needsCode ? ' auth__pair--help' : ''}`}>
      <div className="auth__panel">
        <div className="auth__brand">
          <img
            className="auth__mark"
            src={SMALL_LOGO_URL}
            alt=""
            aria-hidden="true"
            draggable={false}
          />
          <div>
            <p className="auth__wordmark">CS:GO</p>
            <p className="auth__wordmark auth__wordmark--bottom">PROJECT</p>
          </div>
        </div>

        <div className="auth__tabs" role="tablist">
          {(['signin', 'signup'] as const).map((id) => (
            <button
              key={id}
              type="button"
              role="tab"
              aria-selected={tab === id}
              className={`auth__tab${tab === id ? ' auth__tab--active' : ''}`}
              onClick={() => {
                setTab(id);
                setError(null);
                // No answer yet (the first one can come before the launcher is
                // connected): asked now, so a ban shows at once.
                if (id === 'signup' && !inviteState && !ban) void askState();
              }}
            >
              {id === 'signin' ? t('sys.signin.tab.signin') : t('sys.signin.tab.signup')}
            </button>
          ))}
        </div>

        {/* Who the launcher is about to sign in AS. The classic screen shows
            this too: authenticating through Steam means the account is decided
            by whoever is signed into Steam, not by anything typed here. */}
        <div className={`auth__steam${ready ? '' : ' auth__steam--missing'}`}>
          <span className="overline">{t('sys.signin.steamAccount')}</span>
          <span className="auth__persona">
            {ready ? auth.personaName || auth.steamId : t('sys.signin.noSteamUser')}
          </span>
          {!ready && <span className="auth__steam-hint">{auth.message}</span>}
        </div>

        {needsCode && !joinMode && (
          <label className="auth__field">
            <span className="overline">{t('sys.signin.invite')}</span>
            <div className="auth__code-row">
              <input
                className="field"
                type="text"
                value={inviteCode}
                placeholder={t('sys.signin.invite.placeholder')}
                spellCheck={false}
                autoComplete="off"
                onChange={(event) => {
                  // A whole copied message pasted in: keep only the code.
                  setInviteCode(findInviteCode(event.target.value) || event.target.value);
                  setPasted(false);
                  setFromLink(false);
                  setProblem(null);
                }}
              />
              <Button className="auth__paste" onClick={() => takeClipboard(true)}>
                {t('signup.code.paste')}
              </Button>
            </div>
            {pasted && <span className="auth__hint auth__hint--good">{t('signup.code.pasted')}</span>}
            {fromLink && !pasted && (
              <span className="auth__hint auth__hint--good">{t('signup.code.fromLink')}</span>
            )}
            {clipboardEmpty && codeEmpty && <span className="auth__hint">{t('signup.code.noClipboard')}</span>}
            {!pasted && !fromLink && !clipboardEmpty && (
              <span className="auth__hint">
                {auth.backendInvites
                  ? t('sys.signin.invite.server')
                  : t('sys.signin.invite.local')}
              </span>
            )}
            {problem && problem !== 'required' && (
              <p className="notice notice--warning auth__error" role="alert">
                {t(`signup.code.err.${problem}`)}
              </p>
            )}
          </label>
        )}

        {tab === 'signup' && !auth.inviteRequired && (
          <p className="auth__hint">{t('sys.signin.open')}</p>
        )}

        {tab === 'signup' && (
          <label className="auth__field">
            <span className="overline">{t('signup.friendCode')}</span>
            <input
              className="field"
              type="text"
              value={friendCode}
              maxLength={16}
              placeholder={t('signup.friendCodePlaceholder')}
              spellCheck={false}
              autoComplete="off"
              onChange={(event) => setFriendCode(event.target.value.toUpperCase())}
            />
            <span className="auth__hint">{t('signup.friendCodeHint')}</span>
          </label>
        )}

        <label className="auth__remember">
          <input
            type="checkbox"
            checked={remember}
            onChange={(event) => setRemember(event.target.checked)}
          />
          <span>{t('sys.signin.remember')}</span>
        </label>

        {!joinMode && (
        <Button
          variant={needsCode && codeEmpty ? 'secondary' : 'primary'}
          className="auth__submit"
          disabled={busy || !ready || (needsCode && inviteCode.trim() === '')}
          onClick={submit}
        >
          {busy
            ? t('sys.signin.busy')
            : tab === 'signin'
              ? t('sys.signin.submit.signin')
              : t('sys.signin.submit.signup')}
        </Button>
        )}

        {error && <p className="notice notice--warning auth__error">{error}</p>}
      </div>

      {joinMode && (
        <JoinScreen
          ready={ready}
          steamWaiting={steamWaiting}
          proofTick={joinProofTick}
          onSteam={seeWholeAnswer}
          onCancelSteam={stopSteam}
          onOff={() => {
            setUseCode(true);
            setChoseCode(false);
          }}
          onBanned={() => {
            // This answer has no reason in it: the next one has.
            setBan((before) => before ?? BAN_WITHOUT_WORDS);
            void askState();
          }}
          onPlayer={() => setTab('signin')}
          onApproved={() => signInWith('')}
          onHaveCode={() => {
            setUseCode(true);
            setChoseCode(true);
          }}
          onStep={countStep}
          personaName={auth.personaName || auth.steamId}
          steamId={auth.steamId}
        />
      )}

      {needsCode && !joinMode && (
        <aside className="auth__panel auth__help" aria-labelledby="auth-help-title">
          <h2 id="auth-help-title" className="auth__help-title">{t('signup.code.title')}</h2>
          {joinOn && choseCode && (
            <Button className="auth__submit" onClick={backToForm}>
              {t('join.backtoform')}
            </Button>
          )}
          {problem === 'required' && <p className="notice" role="status">{t('signup.code.err.required')}</p>}
          {inviteState && inviteState !== 'none' && (
            <p
              className={`notice auth__state${inviteState === 'code' ? ' notice--positive' : ''}${
                inviteState === 'denied' || inviteState === 'fix' ? ' notice--warning' : ''
              }`}
              role="status"
            >
              {inviteState === 'denied' && retryAt > Date.now() / 1000
                ? t('signup.code.state.deniedRetry')
                    .split('{time}')
                    .join(new Date(retryAt * 1000).toLocaleString(undefined, { dateStyle: 'medium', timeStyle: 'short' }))
                : inviteState === 'player'
                  ? t('signup.code.state.player').split('{signin}').join(t('sys.signin.tab.signin'))
                  : t(`signup.code.state.${inviteState}`)}
            </p>
          )}
          {(inviteState === 'checking' || inviteState === 'none') && !proven && (
            <>
              <p className="auth__hint auth__asked">{t('signup.code.alreadyAsked')}</p>
              <Button className="auth__submit auth__web" disabled={steamWaiting} onClick={seeWholeAnswer}>
                {t('signup.code.seeMore')}
              </Button>
            </>
          )}
          <ol className="auth__steps">
            <li>{t('signup.code.step1')}</li>
            <li>{t('signup.code.step2')}</li>
            <li>{t('signup.code.step3')}</li>
          </ol>
          <Button variant={codeEmpty ? 'primary' : 'secondary'} className="auth__submit" onClick={openDiscord}>
            {t('signup.code.button')}
          </Button>
          {webVerifyUrl && (
            <Button
              className={`auth__submit auth__web${language === 'ru' ? ' auth__web--big' : ''}`}
              onClick={openWebVerify}
            >
              {t('signup.code.web')}
            </Button>
          )}
          <p className="auth__hint">{t('signup.code.staffNote')}</p>
          <p className="auth__hint">
            {t('signup.code.noDiscord')}
          </p>
        </aside>
      )}
      </div>
    </div>
  );
}
