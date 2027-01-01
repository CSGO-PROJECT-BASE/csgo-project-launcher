import { useCallback, useEffect, useMemo, useRef, useState } from 'react';

import { Button } from './Button';
import { JoinLegalBoxes, NO_LEGAL_TICKS } from './JoinLegalBoxes';
import { canContinue } from './legalChoices';
import { bridge } from '../bridge/bridge';
import type { JoinAnswer, JoinForm, JoinReasonCode, JoinState, SignupStep } from '../bridge/types';
import { useI18n } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import { dropJoinDraft, keepJoinDraft, readJoinDraft } from '../joinDraft';
import { mayResend, nextAsk, readSent, writeSent, type JoinPhase } from '../joinPace';
import './JoinScreen.css';

/**
 * Join in the launcher, no code (27 Dec 2026, the owner's yes to Q321).
 *
 * Shown on Sign Up in place of the code box while the host has the
 * join_in_launcher setting on. A new player answers a few questions, the host
 * passes them to the Discord bot, which runs the same check as in our Discord,
 * and the screen follows the answer: in, something to fix, waiting for a
 * moderator, not this time, or "can't check right now". "I have an invite
 * code" keeps the old way for 30 days. An older host, or the setting off,
 * answers "off" and the old code screen stays. Switched off while somebody is
 * signing up: they read that it is closed for now, and it goes on by itself
 * when it opens again (30 Dec 2026).
 *
 * The host only answers after this PC's Steam sign-in, so the first step for
 * a player who has not done it is the Sign in through Steam button.
 *
 * Asking again: while checking as often as the host says (joinPace.ts: 3
 * seconds, up to a minute when many people sign up at once), every 60 seconds
 * while waiting for a moderator or while the check is down, and at every start.
 * "You keep your place" is only said once the Discord bot has the form: it
 * writes it down, so its place outlives a restart (30 Dec 2026). The English
 * line from the check is shown only for the reasons that are safe to show
 * (the host blanks the rest).
 *
 * No movement here: it is a form. The one glowing button is the main one.
 */

const ANSWERS_KEY = 'cs.join.answers';

/** Every country and territory with a two-letter code. Names come from Intl.DisplayNames. */
const COUNTRIES = (
  'AD AE AF AG AI AL AM AO AQ AR AS AT AU AW AX AZ BA BB BD BE BF BG BH BI BJ BL BM BN BO BQ BR BS BT BV BW BY BZ ' +
  'CA CC CD CF CG CH CI CK CL CM CN CO CR CU CV CW CX CY CZ DE DJ DK DM DO DZ EC EE EG EH ER ES ET FI FJ FK FM FO FR ' +
  'GA GB GD GE GF GG GH GI GL GM GN GP GQ GR GS GT GU GW GY HK HM HN HR HT HU ID IE IL IM IN IO IQ IR IS IT JE JM JO ' +
  'JP KE KG KH KI KM KN KP KR KW KY KZ LA LB LC LI LK LR LS LT LU LV LY MA MC MD ME MF MG MH MK ML MM MN MO MP MQ MR ' +
  'MS MT MU MV MW MX MY MZ NA NC NE NF NG NI NL NO NP NR NU NZ OM PA PE PF PG PH PK PL PM PN PR PS PT PW PY QA RE RO ' +
  'RS RU RW SA SB SC SD SE SG SH SI SJ SK SL SM SN SO SR SS ST SV SX SY SZ TC TD TF TG TH TJ TK TL TM TN TO TR TT TV ' +
  'TW TZ UA UG UM US UY UZ VA VC VE VG VI VN VU WF WS XK YE YT ZA ZM ZW'
).split(' ');

/** The check's English line is never shown for these (the host blanks them too). */
const NO_ENGLISH = new Set<JoinReasonCode>(['several_bans', 'vac_live', 'crossban', 'denied_in_discord']);

const MOST = { found: 200, hopes: 500, faceit: 200, fastcup: 200, answer: 500 } as const;

/**
 * When the next try works, epoch seconds: the later of retryAt and nextTryAt,
 * a missing one counting as 0. Right for every state (the one page, "Which
 * field carries which wait": a denied date comes in retryAt, a fix wait in
 * nextTryAt).
 */
export function waitUntil(s: Pick<JoinState, 'retryAt' | 'nextTryAt'>): number {
  const a = Number.isFinite(s.retryAt) ? s.retryAt : 0;
  const b = Number.isFinite(s.nextTryAt) ? s.nextTryAt : 0;
  return Math.max(a, b, 0);
}

const EMPTY_FORM: JoinForm = { over13: false, country: '', found: '', hopes: '', faceit: '', fastcup: '' };

function keptAnswers(): JoinForm | null {
  try {
    const raw = window.localStorage.getItem(ANSWERS_KEY);
    if (!raw) return null;
    const value = JSON.parse(raw) as Partial<JoinForm>;
    return { ...EMPTY_FORM, ...value, over13: value.over13 === true };
  } catch {
    return null;
  }
}

function keepAnswers(form: JoinForm | null) {
  try {
    if (form) window.localStorage.setItem(ANSWERS_KEY, JSON.stringify(form));
    else window.localStorage.removeItem(ANSWERS_KEY);
  } catch {
    // A full or blocked store only means the form is typed again.
  }
}

interface JoinScreenProps {
  /** Steam has said who this is. */
  ready: boolean;
  /** The browser is open for Sign in through Steam. */
  steamWaiting: boolean;
  /** Goes up by one each time a Sign in through Steam for this screen finishes. */
  proofTick: number;
  onSteam: () => void;
  onCancelSteam: () => void;
  /** Join is off (or an older host): the old code screen. */
  onOff: () => void;
  /** This Steam account is banned: the ban screen, never the code screen (30 Dec 2026). */
  onBanned: () => void;
  /** This Steam account already has an account: Sign In. */
  onPlayer: () => void;
  /** Approved: sign up now, with no code. */
  onApproved: () => void;
  onHaveCode: () => void;
  onStep: (step: SignupStep) => void;
  personaName: string;
  steamId: string;
}

// The screen for somebody who has no account yet.
export function JoinScreen(props: JoinScreenProps) {
  const { t, language } = useI18n();
  const tt = (key: string) => t(key as MessageKey);
  const [phase, setPhase] = useState<JoinPhase>('asking');
  const [state, setState] = useState<JoinState | null>(null);
  // Typed before a look at the code screen or Sign In: still there. The Steam account it was typed for keeps it.
  const owner = useRef(props.steamId);
  const [draft] = useState(() => readJoinDraft(props.steamId));
  const [form, setForm] = useState<JoinForm>(() => ({ ...(draft?.form ?? keptAnswers() ?? EMPTY_FORM), over13: false })); // no box starts ticked
  const [legalTicks, setLegalTicks] = useState(NO_LEGAL_TICKS);
  const [note, setNote] = useState<'' | 'too_young' | 'missing' | 'error' | 'sent' | 'too_soon'>('');
  // The Steam sign-in ran out while a state was showing (a long review): the
  // state stays and the button goes under it (review round 1).
  const [needProof, setNeedProof] = useState(false);
  const [busy, setBusy] = useState(false);
  const [answer, setAnswer] = useState(draft?.answer ?? '');
  const [now, setNow] = useState(() => Date.now() / 1000);
  // Another account of this PC already plays here: the host's refusal.
  const approvedOnce = useRef(false);
  const lastWasApply = useRef(false);
  // How soon the host wants to be asked again, and a count that goes up with
  // every answer so the next question is planned from that moment.
  const again = useRef(0);
  const [turn, setTurn] = useState(0);
  const misses = useRef(0);
  const phaseRef = useRef<JoinPhase>('asking');
  phaseRef.current = phase;
  const statusRef = useRef<string>();
  statusRef.current = state?.status;

  const propsRef = useRef(props);
  propsRef.current = props;

  useEffect(() => {
    if (!approvedOnce.current) keepJoinDraft(owner.current, { form, answer });
  }, [form, answer]);

  const countries = useMemo(() => {
    let names: Intl.DisplayNames | null = null;
    try {
      names = new Intl.DisplayNames([language, 'en'], { type: 'region' });
    } catch {
      names = null;
    }
    return COUNTRIES.map((code) => ({ code, name: names?.of(code) ?? code })).sort((a, b) =>
      a.name.localeCompare(b.name, language),
    );
  }, [language]);

  const take = useCallback((reply: JoinAnswer, byItself = false) => {
    const p = propsRef.current;
    again.current = reply.again ?? 0;
    setTurn((n) => n + 1);
    // A lost connection is not "we can't check": in a rush the host may close
    // one. It goes again by itself, and is said only after three in a row.
    const checking = phaseRef.current === 'state' && statusRef.current === 'checking';
    if (reply.result === 'down' && reply.error && misses.current < 3 && (checking || lastWasApply.current || phaseRef.current === 'asking')) {
      misses.current += 1;
      again.current = checking ? 15 : 5;
      if (lastWasApply.current) setPhase('sending');
      return;
    }
    misses.current = 0;
    switch (reply.result) {
      case 'off':
        // Somebody in the middle of it reads why it stopped; all others get the code screen.
        if ((phaseRef.current === 'asking' || phaseRef.current === 'proof') && !keptAnswers()) p.onOff();
        else setPhase('closed');
        return;
      case 'closed':
        setPhase('closed');
        return;
      case 'banned':
        p.onBanned();
        return;
      case 'player':
        p.onPlayer();
        return;
      case 'proof':
        setNeedProof(true);
        setPhase((before) => (before === 'state' ? before : 'proof'));
        return;
      case 'too_soon':
        if (byItself) again.current = 10;
        else setNote('too_soon');
        return;
      case 'wait':
        // Nothing is known yet: the same goes again by itself.
        setPhase((before) =>
          lastWasApply.current
            ? 'sending'
            : before === 'state' && (statusRef.current === 'checking' || statusRef.current === 'review')
              ? before
              : 'asking',
        );
        return;
      case 'down':
        setPhase('down');
        p.onStep('join_down');
        return;
      case 'too_young':
        setPhase('form');
        setNote('too_young');
        return;
      case 'missing_answers':
        setPhase('form');
        setNote('missing');
        return;
      case 'no_question':
        lastWasApply.current = false;
        return;
      case 'state':
        break;
    }
    const next = reply.state;
    if (!next) {
      setPhase('down');
      return;
    }
    if (reply.onTheWay) {
      // The host has the form, the check hasn't: from here only its state is asked.
      lastWasApply.current = false;
      setPhase('sending');
      return;
    }
    setState(next);
    if (next.status === 'not_applied') {
      const sent = readSent();
      const kept = keptAnswers();
      if (sent && kept && mayResend(sent, p.steamId, Date.now(), waitUntil(next))) {
        writeSent({ ...sent, resends: sent.resends + 1 });
        lastWasApply.current = true;
        setPhase('sending');
        return;
      }
      lastWasApply.current = false;
      writeSent(null);
      setPhase('form');
      return;
    }
    lastWasApply.current = false;
    writeSent(null);
    setPhase('state');
    if (next.status === 'fix') p.onStep('join_fix');
    if (next.status === 'review') p.onStep('join_review');
    if (next.status === 'denied') p.onStep('join_denied');
    if (next.status === 'approved' && !approvedOnce.current) {
      approvedOnce.current = true;
      p.onStep('join_in');
      keepAnswers(null);
      dropJoinDraft();
      p.onApproved();
    }
  }, []);

  const ask = useCallback(() => {
    bridge
      .invoke('auth/join-state')
      .then((reply) => take(reply, true))
      .catch(() => take({ result: 'down', error: 'no answer' }, true));
  }, [take]);

  // byItself: sent again without a press, so it counts as no new press.
  const apply = useCallback(
    (answers: JoinForm, byItself = false) => {
      setBusy(true);
      setNote('');
      lastWasApply.current = true;
      if (!byItself) {
        keepAnswers(answers);
        writeSent({ steamId: propsRef.current.steamId, at: Date.now(), resends: 0 });
        propsRef.current.onStep('join_pressed');
      }
      bridge
        .invoke('auth/join-apply', answers)
        .then((reply) => take(reply, byItself))
        .catch(() => {
          if (!byItself) setNote('error');
          setTurn((n) => n + 1);
        })
        .finally(() => setBusy(false));
    },
    [take],
  );

  // At start, and after each Sign in through Steam for this screen.
  useEffect(() => {
    if (!props.ready) return;
    setNeedProof(false);
    props.onStep('join_shown');
    ask();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [props.ready, props.proofTick, ask]);

  // Asking again while something is on its way.
  const status = state?.status;
  useEffect(() => {
    if (!props.ready || needProof) return;
    const seconds = nextAsk(phase, status, again.current, Math.random());
    if (!seconds) return;
    const timer = window.setTimeout(() => {
      const kept = keptAnswers();
      // Pressed Check me and it hasn't been taken yet: the kept answers again.
      if ((phase === 'down' || phase === 'closed' || phase === 'sending') && lastWasApply.current && kept) apply(kept, true);
      else ask();
    }, seconds * 1000);
    return () => window.clearTimeout(timer);
  }, [phase, status, turn, needProof, props.ready, ask, apply]);

  // The countdown on Check again.
  useEffect(() => {
    if (!state?.retryAt && !state?.nextTryAt) return;
    const timer = window.setInterval(() => setNow(Date.now() / 1000), 1000);
    return () => window.clearInterval(timer);
  }, [state?.retryAt, state?.nextTryAt]);

  // Check me works once all three boxes are ticked, like the screen after signing in.
  const allTicked = canContinue(false, { ...legalTicks, oldEnough: form.over13 });

  const send = () => {
    if (!allTicked) return;
    if (!/^[A-Z]{2}$/.test(form.country) || !form.found.trim()) {
      setNote('missing');
      return;
    }
    apply(form);
  };

  const checkAgain = () => {
    const kept = keptAnswers();
    if (kept) apply(kept);
    else setPhase('form');
  };

  // tries: many people at once, the same answer goes again by itself.
  const sendAnswer = (tries = 0) => {
    const text = answer.trim();
    if (!text) return;
    setBusy(true);
    setNote('');
    let later = false;
    bridge
      .invoke('auth/join-answer', { text })
      .then((reply) => {
        if (reply.result === 'wait' && tries < 10) {
          later = true;
          window.setTimeout(() => sendAnswer(tries + 1), Math.min(reply.again || 3, 15) * 1000);
          return;
        }
        if (reply.result === 'wait') {
          setNote('error');
          return;
        }
        // "Sent" only when the Discord bot took it (review round 1).
        if (reply.result === 'state') {
          setAnswer('');
          setNote('sent');
        }
        // Already answered or taken back: show where things are now (review round 2).
        if (reply.result === 'no_question') {
          setAnswer('');
          ask();
          return;
        }
        take(reply);
      })
      .catch(() => setNote('error'))
      .finally(() => {
        if (!later) setBusy(false);
      });
  };

  const openFriend = (url: string) => {
    if (!url.startsWith('https://steamcommunity.com/')) return;
    void bridge.invoke('shell/open-external', { url }).catch(() => undefined);
  };

  const reasons = (s: JoinState) =>
    s.reasonCodes.length > 0 && (
      <ul className="join__reasons">
        {s.reasonCodes.map((code: JoinReasonCode, index) => (
          <li key={`${code}-${index}`} className="join__reason">
            <span>{tt(`join.reason.${code}`)}</span>
            {s.reasons[index] && !NO_ENGLISH.has(code) && (
              <span className="join__english" lang="en" dir="ltr">
                {s.reasons[index]}
              </span>
            )}
            {code === 'add_our_steam' && s.friendUrl && (
              <Button className="join__friend" onClick={() => openFriend(s.friendUrl)}>
                {t('join.reason.add_our_steam.open')}
              </Button>
            )}
          </li>
        ))}
      </ul>
    );

  // A second button, not a small link (lead, 27 Dec 2026): everybody approved
  // in Discord uses their code here for the first 30 days, and they see this
  // screen first. Secondary, so the glow stays on the one main button.
  const haveCode = (
    <Button className="auth__submit join__havecode" onClick={props.onHaveCode}>
      {t('join.havecode')}
    </Button>
  );

  let body: JSX.Element;
  if (phase === 'asking') {
    body = <p className="auth__hint">{t('join.asking')}</p>;
  } else if (phase === 'proof') {
    body = (
      <>
        <p className="join__text">{t('join.intro')}</p>
        {props.steamWaiting ? (
          <>
            <p className="notice" role="status">
              {t('sys.steamproof.waiting').split('{name}').join(props.personaName)}
            </p>
            <Button className="auth__submit" onClick={props.onCancelSteam}>
              {t('sys.steamproof.cancel')}
            </Button>
          </>
        ) : (
          <Button variant="primary" className="auth__submit" disabled={!props.ready} onClick={props.onSteam}>
            {t('sys.steamproof.button')}
          </Button>
        )}
      </>
    );
  } else if (phase === 'sending') {
    body = (
      <div className="notice" role="status">
        <p className="join__title-small">{t('join.sending.title')}</p>
        <p className="join__text">{t('join.sending.body')}</p>
      </div>
    );
  } else if (phase === 'down') {
    body = (
      <div className="notice notice--warning" role="status">
        <p className="join__title-small">{t('join.down.title')}</p>
        <p className="join__text">{t('join.down.body')}</p>
      </div>
    );
  } else if (phase === 'closed') {
    body = (
      <div className="notice" role="status">
        <p className="join__title-small">{t('join.closed.title')}</p>
        <p className="join__text">{t('join.closed.body')}</p>
      </div>
    );
  } else if (phase === 'form') {
    const deniedWait = state?.status === 'denied' && waitUntil(state) > now;
    body = (
      <form
        className="join__form"
        onSubmit={(event) => {
          event.preventDefault();
          send();
        }}
      >
        <p className="join__text">{t('join.intro')}</p>
        <label className="auth__field">
          <span className="overline">{t('join.country')}</span>
          <select
            className="field"
            value={form.country}
            onChange={(event) => setForm({ ...form, country: event.target.value })}
          >
            <option value="">{t('join.country.pick')}</option>
            {countries.map((c) => (
              <option key={c.code} value={c.code}>
                {c.name}
              </option>
            ))}
          </select>
        </label>
        <label className="auth__field">
          <span className="overline">{t('join.found')}</span>
          <input
            className="field"
            type="text"
            value={form.found}
            maxLength={MOST.found}
            autoComplete="off"
            onChange={(event) => setForm({ ...form, found: event.target.value })}
          />
        </label>
        <label className="auth__field">
          <span className="overline">{t('join.hopes')}</span>
          <textarea
            className="field join__area"
            value={form.hopes}
            maxLength={MOST.hopes}
            rows={2}
            onChange={(event) => setForm({ ...form, hopes: event.target.value })}
          />
        </label>
        <label className="auth__field">
          <span className="overline">{t('join.faceit')}</span>
          <input
            className="field"
            type="text"
            value={form.faceit}
            maxLength={MOST.faceit}
            autoComplete="off"
            spellCheck={false}
            onChange={(event) => setForm({ ...form, faceit: event.target.value })}
          />
        </label>
        <label className="auth__field">
          <span className="overline">{t('join.fastcup')}</span>
          <input
            className="field"
            type="text"
            value={form.fastcup}
            maxLength={MOST.fastcup}
            autoComplete="off"
            spellCheck={false}
            onChange={(event) => setForm({ ...form, fastcup: event.target.value })}
          />
        </label>
        <div className="join__checks">
          <label className="join__check">
            <input
              type="checkbox"
              checked={form.over13}
              onChange={(event) => setForm({ ...form, over13: event.target.checked })}
            />
            <span>{t('join.age')}</span>
          </label>
          <JoinLegalBoxes ticks={legalTicks} onChange={setLegalTicks} />
        </div>
        {note === 'too_young' && <p className="notice notice--warning" role="alert">{t('join.age.needed')}</p>}
        {note === 'missing' && <p className="notice notice--warning" role="alert">{t('join.missing')}</p>}
        {note === 'error' && <p className="notice notice--warning" role="alert">{t('join.error')}</p>}
        {note === 'too_soon' && <p className="notice notice--warning" role="alert">{t('join.too_soon')}</p>}
        <Button type="submit" variant="primary" className="auth__submit" disabled={busy || deniedWait || !allTicked}>
          {t('join.send')}
        </Button>
      </form>
    );
  } else {
    const s = state as JoinState;
    const wait = Math.max(0, Math.ceil(waitUntil(s) - now));
    if (s.status === 'checking') {
      body = (
        <div className="notice" role="status">
          <p className="join__title-small">{t('join.checking.title')}</p>
          <p className="join__text">{t('join.checking.body')}</p>
        </div>
      );
    } else if (s.status === 'approved') {
      body = (
        <div className="notice notice--positive" role="status">
          <p className="join__title-small">{t('join.in.title')}</p>
          <p className="join__text">{t('join.in.body')}</p>
        </div>
      );
    } else if (s.status === 'fix') {
      body = (
        <>
          <div className="notice notice--warning" role="status">
            <p className="join__title-small">{t('join.fix.title')}</p>
            <p className="join__text">{t('join.fix.body')}</p>
          </div>
          {reasons(s)}
          {note === 'error' && <p className="notice notice--warning" role="alert">{t('join.error')}</p>}
          {note === 'too_soon' && <p className="notice notice--warning" role="alert">{t('join.too_soon')}</p>}
          <Button variant="primary" className="auth__submit" disabled={busy || wait > 0} onClick={checkAgain}>
            {t('join.fix.again')}
          </Button>
          {wait > 0 && (
            <p className="auth__hint">{t('join.fix.wait').split('{seconds}').join(String(wait))}</p>
          )}
        </>
      );
    } else if (s.status === 'review') {
      body = (
        <>
          <div className="notice" role="status">
            <p className="join__title-small">{t('join.review.title')}</p>
            <p className="join__text">{t('join.review.body')}</p>
          </div>
          {s.question && !s.answered && (
            <div className="join__question">
              <span className="overline">{t('join.question')}</span>
              <p className="join__text" dir="auto">{s.question.text}</p>
              <textarea
                className="field join__area"
                value={answer}
                maxLength={MOST.answer}
                rows={3}
                placeholder={t('join.answer.placeholder')}
                onChange={(event) => setAnswer(event.target.value)}
              />
              <Button variant="primary" className="auth__submit" disabled={busy || !answer.trim()} onClick={() => sendAnswer()}>
                {t('join.answer.send')}
              </Button>
            </div>
          )}
          {note === 'sent' && <p className="notice notice--positive" role="status">{t('join.answer.sent')}</p>}
          {note === 'too_soon' && <p className="notice notice--warning" role="alert">{t('join.too_soon')}</p>}
          {note === 'error' && <p className="notice notice--warning" role="alert">{t('join.error')}</p>}
        </>
      );
    } else {
      // denied
      const until = waitUntil(s);
      const again = until > 0 && until <= now;
      body = (
        <>
          <div className="notice notice--warning" role="status">
            <p className="join__title-small">{t('join.denied.title')}</p>
            {until > now && (
              <p className="join__text">
                {t('join.denied.retry')
                  .split('{date}')
                  .join(new Date(until * 1000).toLocaleString(language, { dateStyle: 'medium', timeStyle: 'short' }))}
              </p>
            )}
          </div>
          {reasons(s)}
          {again && (
            <Button variant="primary" className="auth__submit" onClick={() => setPhase('form')}>
              {t('join.send')}
            </Button>
          )}
        </>
      );
    }
  }

  const steamUnder =
    needProof && phase === 'state' && status !== 'approved' ? (
      props.steamWaiting ? (
        <Button className="auth__submit" onClick={props.onCancelSteam}>
          {t('sys.steamproof.cancel')}
        </Button>
      ) : (
        <>
          <p className="auth__hint">{t('join.proof.again')}</p>
          <Button className="auth__submit" disabled={!props.ready} onClick={props.onSteam}>
            {t('sys.steamproof.button')}
          </Button>
        </>
      )
    ) : null;

  return (
    <aside className="auth__panel auth__help join" aria-labelledby="join-title">
      <h2 id="join-title" className="auth__help-title">{t('join.title')}</h2>
      {body}
      {steamUnder}
      {status !== 'approved' && haveCode}
    </aside>
  );
}
