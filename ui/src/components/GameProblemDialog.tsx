import { WEBSITE_PAGES } from '../websitePages';
import { useMessagesPageOpen } from './MessagesButton';
import { useCallback, useEffect, useRef, useState } from 'react';
import { createPortal } from 'react-dom';

import { Button } from './Button';
import { bridge } from '../bridge/bridge';
import { useBridgeEvent } from '../bridge/useBridge';
import type { BridgeStatus, GameProblem } from '../bridge/types';
import { useI18n } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import { errorText, onLaunchHelp, type LaunchProblemKind } from '../launchErrors';
import './GameProblemDialog.css';

/**
 * WHEN THE GAME GOES WRONG (22 Dec 2026). One window over every page:
 *
 *  - The game is already open: Bring it to the front, or Close it.
 *  - A crash. the owner: "it should save it and the launcher should tell them to
 *    open a ticket and where that file is located. It should have a button to
 *    auto create discord ticket for it". The file stays on the PC; only text
 *    goes to the host (CRASH TICKET BUTTON - what the launcher calls and
 *    shows.md). A crash inside a graphics driver names the driver and its date.
 *
 * Shown for a crash whose kind this PC has not opened a ticket for yet, or
 * one inside a graphics driver. A player page: the card comes in gently, and
 * the one main button is the only one in blue.
 */

const DISCORD_INVITE = 'https://discord.gg/your-invite';
const POLL_EVERY_MS = 10_000;
// The shared time limit with the host and the bot (spec round 2): 3 minutes.
const POLL_FOR_MS = 180_000;
// Discord takes files up to 10 MB (spec round 2). The same number as the bot
// (crash_tickets.py), so the window and the ticket always agree (round 3).
const DISCORD_FILE_LIMIT = 10_000_000;

type TicketView =
  | { step: 'idle' }
  | { step: 'opening' }
  | { step: 'soon'; minutes: number; kind: '' | 'recent' | 'limit' }
  | { step: 'noDiscord' }
  | { step: 'busy' }
  | { step: 'error'; words: string }
  | { step: 'posted'; channel: string }
  | { step: 'notInServer' }
  | { step: 'failed' };

type HelpKind = Extract<LaunchProblemKind, 'alreadyOpen' | 'missingFile'>;

interface GameProblemDialogProps {
  status: BridgeStatus;
}

// The window that says why the game did not start and what to do.
export function GameProblemDialog({ status }: GameProblemDialogProps) {
  const [problem, setProblem] = useState<GameProblem | null>(null);
  const [help, setHelp] = useState<HelpKind | null>(null);

  const read = useCallback(() => {
    bridge
      .invoke('game/problem')
      .then((answer) => setProblem(answer.problem ?? null))
      .catch(() => {
        // An older launcher core: there is never anything to show.
      });
  }, []);

  useEffect(() => {
    if (status === 'ready') {
      read();
    }
  }, [status, read]);
  useBridgeEvent('game.problem', read);
  useEffect(
    () =>
      onLaunchHelp((kind) => {
        if (kind === 'alreadyOpen' || kind === 'missingFile') {
          setHelp(kind);
        }
      }),
    [],
  );

  const closeProblem = useCallback(() => {
    if (problem) {
      bridge.invoke('game/problem-dismiss', { id: problem.id }).catch(() => undefined);
    }
    setProblem(null);
  }, [problem]);

  if (help) {
    return help === 'alreadyOpen' ? (
      <AlreadyOpenWindow onClose={() => setHelp(null)} />
    ) : (
      <FilesWindow kind={help} onClose={() => setHelp(null)} />
    );
  }
  if (!problem) {
    return null;
  }
  if (problem.kind === 'files') {
    return <FilesWindow kind="closedAtOnce" onClose={closeProblem} />;
  }
  if (problem.kind === 'options') {
    return <OptionsWindow removed={problem.removed ?? []} onClose={closeProblem} />;
  }
  if (problem.ticketedBefore && !problem.driverMaker) {
    return null;
  }
  return <CrashWindow problem={problem} onClose={closeProblem} />;
}

// ---- the frame every window shares ------------------------------------------

// The frame of the window: title, close button and the Escape key.
function Frame({ title, onClose, children }: { title: string; onClose: () => void; children: React.ReactNode }) {
  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === 'Escape') onClose();
    };
    document.addEventListener('keydown', onKeyDown);
    return () => document.removeEventListener('keydown', onKeyDown);
  }, [onClose]);
  return createPortal(
    <div className="game-problem-modal" role="dialog" aria-modal="true" aria-labelledby="game-problem-title">
      <div className="game-problem-modal__card">
        <h2 id="game-problem-title" className="game-problem__title">
          {title}
        </h2>
        {children}
      </div>
    </div>,
    document.body,
  );
}

// ---- damaged or missing game files -------------------------------------------

function FilesWindow({
  kind,
  onClose,
}: {
  kind: 'closedAtOnce' | 'missingFile';
  onClose: () => void;
}) {
  const { t } = useI18n();
  const [note, setNote] = useState<string | null>(null);
  const [busy, setBusy] = useState(false);
  // An installer that knows --repair checks the files by itself (22 Dec 2026).
  const [repairs, setRepairs] = useState(false);
  useEffect(() => {
    let live = true;
    bridge
      .invoke('game/installer-repair')
      .then((answer) => {
        if (live) setRepairs(answer.repair === true);
      })
      .catch(() => undefined);
    return () => {
      live = false;
    };
  }, []);

  const body: MessageKey =
    kind === 'closedAtOnce' ? 'gameProblem.files.body' : 'sys.launch.missingFile';

  const checkFiles = useCallback(() => {
    setBusy(true);
    setNote(null);
    bridge
      .invoke('game/check-files')
      .catch((reason: unknown) => {
        const words = errorText(reason);
        setNote(words === 'installer-refused' ? t('gameProblem.files.refused') : t('gameProblem.files.noInstaller'));
      })
      .finally(() => setBusy(false));
  }, [t]);

  return (
    <Frame title={t('gameProblem.files.title')} onClose={onClose}>
      <p className="game-problem__body">{t(body)}</p>
      <p className="game-problem__small">{t(repairs ? 'gameProblem.files.howItWorksRepair' : 'gameProblem.files.howItWorks')}</p>
      {note && <p className="notice notice--warning">{note}</p>}
      <div className="game-problem__actions">
        <Button variant="primary" onClick={checkFiles} disabled={busy}>
          {t('gameProblem.files.check')}
        </Button>
        <Button variant="secondary" onClick={onClose}>
          {t('gameProblem.close')}
        </Button>
      </div>
    </Frame>
  );
}

// ---- old FPS boost launch options taken out (round 2 review) -----------------

function OptionsWindow({ removed, onClose }: { removed: string[]; onClose: () => void }) {
  const { t } = useI18n();
  return (
    <Frame title={t('gameProblem.options.title')} onClose={onClose}>
      <p className="game-problem__body">{t('gameProblem.options.body').replace('{options}', removed.join(', '))}</p>
      <p className="game-problem__small">{t('gameProblem.options.kept')}</p>
      <div className="game-problem__actions">
        <Button variant="primary" onClick={onClose}>
          {t('gameProblem.options.ok')}
        </Button>
      </div>
    </Frame>
  );
}

// ---- the game is already open --------------------------------------------------

// The window for a player who starts the launcher twice.
function AlreadyOpenWindow({ onClose }: { onClose: () => void }) {
  const { t } = useI18n();
  const [note, setNote] = useState<string | null>(null);
  const [busy, setBusy] = useState(false);

  const front = useCallback(() => {
    setNote(null);
    bridge
      .invoke('game/front')
      .then((answer) => {
        if (answer.open && answer.hasWindow) {
          onClose();
        } else {
          setNote(t(answer.open ? 'gameProblem.open.noWindow' : 'gameProblem.open.notFound'));
        }
      })
      .catch((reason: unknown) => setNote(errorText(reason)));
  }, [onClose, t]);

  const close = useCallback(() => {
    setBusy(true);
    setNote(null);
    bridge
      .invoke('game/close')
      .then((answer) => setNote(t(answer.allExited ? 'gameProblem.open.closed' : 'gameProblem.open.stillClosing')))
      .catch((reason: unknown) => setNote(errorText(reason)))
      .finally(() => setBusy(false));
  }, [t]);

  return (
    <Frame title={t('gameProblem.open.title')} onClose={onClose}>
      <p className="game-problem__body">{t('gameProblem.open.body')}</p>
      {note && <p className="game-problem__note">{note}</p>}
      <div className="game-problem__actions">
        <Button variant="primary" onClick={front} disabled={busy}>
          {t('gameProblem.open.front')}
        </Button>
        <Button variant="secondary" onClick={close} disabled={busy}>
          {t('gameProblem.open.close')}
        </Button>
        <Button variant="secondary" onClick={onClose}>
          {t('gameProblem.close')}
        </Button>
      </div>
    </Frame>
  );
}

// ---- a crash ------------------------------------------------------------------

function CrashWindow({ problem, onClose }: { problem: GameProblem; onClose: () => void }) {
  const { t, locale } = useI18n();
  const [ticket, setTicket] = useState<TicketView>({ step: 'idle' });
  // Asked when the "no Discord" step shows, not as the window opens.
  const messagesOpen = useMessagesPageOpen(ticket.step === 'noDiscord' || ticket.step === 'notInServer');
  const [showError, setShowError] = useState<string | null>(null);
  const pollTimer = useRef<number | null>(null);

  useEffect(
    () => () => {
      if (pollTimer.current !== null) window.clearTimeout(pollTimer.current);
    },
    [],
  );

  const fileName = problem.dumpFile || problem.logFile || '';
  // Round 2 review: a crash file over 10 MB (or the game's own .mdmp of
  // unknown size) is never asked to be dragged into Discord.
  const big =
    !!problem.dumpFile &&
    ((problem.dumpSize ?? 0) > DISCORD_FILE_LIMIT || (!problem.dumpSize && problem.dumpFile.toLowerCase().endsWith('.mdmp')));
  const folder = problem.dumpFile ? problem.dumpFolder : problem.logFolder;

  const showFile = useCallback(
    (which: 'dump' | 'log') => {
      setShowError(null);
      bridge.invoke('crash/show-file', { which }).catch((reason: unknown) => setShowError(errorText(reason)));
    },
    [],
  );

  // Asks every few seconds whether the ticket is open.
  const poll = useCallback((id: string, startedAt: number) => {
    bridge
      .invoke('crash/ticket-state', { ticket: id })
      .then((answer) => {
        if (answer.state === 'posted' && answer.channel) {
          setTicket({ step: 'posted', channel: answer.channel });
          return;
        }
        if (answer.state === 'not_in_server') {
          setTicket({ step: 'notInServer' });
          return;
        }
        if (answer.state === 'new' && Date.now() - startedAt < POLL_FOR_MS) {
          pollTimer.current = window.setTimeout(() => poll(id, startedAt), POLL_EVERY_MS);
          return;
        }
        setTicket({ step: 'failed' });
      })
      .catch(() => {
        if (Date.now() - startedAt < POLL_FOR_MS) {
          pollTimer.current = window.setTimeout(() => poll(id, startedAt), POLL_EVERY_MS);
        } else {
          setTicket({ step: 'failed' });
        }
      });
  }, []);

  // Opens a support ticket about the problem.
  const openTicket = useCallback(() => {
    setTicket({ step: 'opening' });
    bridge
      .invoke('crash/ticket')
      .then((answer) => {
        if (answer.state === 'new' || answer.state === 'waiting') {
          const startedAt = Date.now();
          pollTimer.current = window.setTimeout(() => poll(answer.ticket, startedAt), POLL_EVERY_MS);
        } else if (answer.state === 'soon') {
          setTicket({
            step: 'soon',
            minutes: Math.max(1, Math.ceil((answer.wait || 0) / 60)),
            kind: answer.soonKind === 'recent' || answer.soonKind === 'limit' ? answer.soonKind : '',
          });
        } else if (answer.state === 'no_discord') {
          setTicket({ step: 'noDiscord' });
        } else {
          setTicket({ step: 'busy' });
        }
      })
      .catch((reason: unknown) => setTicket({ step: 'error', words: errorText(reason) }));
  }, [poll]);

  const openLink = useCallback((url: string) => {
    bridge.invoke('shell/open-external', { url }).catch(() => undefined);
  }, []);

  const connectDiscord = useCallback(() => {
    bridge.invoke('discord/connect').catch(() => undefined);
  }, []);

  const driverDate =
    problem.driverBuiltAt && problem.driverBuiltAt > 0
      ? new Date(problem.driverBuiltAt * 1000).toLocaleDateString(locale, { year: 'numeric', month: 'long' })
      : '';
  const driverLine = problem.driverMaker
    ? (driverDate
        ? t('gameProblem.crash.driverDated').replace('{date}', driverDate)
        : t('gameProblem.crash.driver')
      )
        .replace(/\{maker\}/g, problem.driverMaker)
        .replace('{version}', problem.driverVersion || '?')
    : null;

  const canAsk = !problem.ticketedBefore;
  const asking = ticket.step === 'opening';
  // The button can be pressed again after these.
  const again = ticket.step === 'idle' || ticket.step === 'noDiscord' || ticket.step === 'notInServer';

  return (
    <Frame title={t('gameProblem.crash.title')} onClose={onClose}>
      <p className="game-problem__body">{t(canAsk ? (big ? 'gameProblem.crash.bodyBig' : 'gameProblem.crash.body') : 'gameProblem.crash.bodyTicketed')}</p>
      {driverLine && <p className="game-problem__driver">{driverLine}</p>}

      <div className="game-problem__file">
        <span className="game-problem__label">
          {t(problem.dumpFile ? 'gameProblem.crash.fileLabel' : 'gameProblem.crash.logLabel')}
        </span>
        <span className="game-problem__path">{fileName}</span>
        <span className="game-problem__path game-problem__path--folder">{folder}</span>
        <div className="game-problem__actions">
          <Button variant="secondary" onClick={() => showFile('dump')}>
            {t('gameProblem.crash.show')}
          </Button>
        </div>
        {!problem.dumpFile && <p className="game-problem__small">{t('gameProblem.crash.noDump')}</p>}
        {showError && <p className="notice notice--warning">{showError}</p>}
      </div>
      <p className="game-problem__small">{t('gameProblem.crash.privacy')}</p>

      {canAsk && <TicketLines view={ticket} fileName={fileName} big={big} logName={problem.logFile || ''} />}

      <div className="game-problem__actions">
        {canAsk && ticket.step !== 'posted' && (
          <Button variant="primary" onClick={openTicket} disabled={asking || !again}>
            {asking ? t('gameProblem.ticket.opening') : t('gameProblem.ticket.open')}
          </Button>
        )}
        {ticket.step === 'posted' && (
          <Button variant="primary" onClick={() => openLink(ticket.channel)}>
            {t('gameProblem.ticket.openMine')}
          </Button>
        )}
        {ticket.step === 'noDiscord' && (
          <Button variant="secondary" onClick={connectDiscord}>
            {t('gameProblem.ticket.connectDiscord')}
          </Button>
        )}
        {/* 23 Dec 2026: no Discord at all is fine: the website's Messages
            page takes the same problem as a ticket. */}
        {messagesOpen && (ticket.step === 'noDiscord' || ticket.step === 'notInServer') && (
          <Button variant="secondary" onClick={() => openLink(WEBSITE_PAGES.messages)}>
            {t('nodiscord.askWebsite')}
          </Button>
        )}
        {ticket.step === 'notInServer' && (
          <Button variant="secondary" onClick={() => openLink(DISCORD_INVITE)}>
            {t('gameProblem.ticket.joinDiscord')}
          </Button>
        )}
        <Button variant="secondary" onClick={onClose}>
          {t('gameProblem.close')}
        </Button>
      </div>
    </Frame>
  );
}

function TicketLines({
  view,
  fileName,
  big,
  logName,
}: {
  view: TicketView;
  fileName: string;
  big: boolean;
  logName: string;
}) {
  const { t, count } = useI18n();
  // A big crash file: the small crash report (.txt) is asked for instead.
  const bigLine = big ? ' ' + t('gameProblem.ticket.bigFile').replace('{log}', logName) : '';
  switch (view.step) {
    case 'idle':
      return null;
    case 'opening':
      return <p className="game-problem__note">{t('gameProblem.ticket.waitingForBot')}</p>;
    case 'soon':
      return (
        <p className="game-problem__note">
          {view.kind === 'recent'
            ? t('gameProblem.ticket.soonPosted')
            : view.kind === 'limit'
              ? t('gameProblem.ticket.limit')
              : t('gameProblem.ticket.soonEither')}{' '}
          {count('gameProblem.ticket.soon', view.minutes).replace('{n}', String(view.minutes))}
          {view.kind !== 'limit' ? bigLine : ''}
        </p>
      );
    case 'noDiscord':
      return (
        <p className="game-problem__note">
          {t('gameProblem.ticket.noDiscord')}
          {bigLine}
        </p>
      );
    case 'busy':
      return (
        <p className="game-problem__note">
          {t('gameProblem.ticket.busy')}
          {bigLine}
        </p>
      );
    case 'error':
      return (
        <p className="game-problem__note">
          {view.words} {t('gameProblem.ticket.yourself')}
          {bigLine}
        </p>
      );
    case 'posted':
      return (
        <p className="game-problem__note game-problem__note--good">
          {t('gameProblem.ticket.posted')}{' '}
          {big ? t('gameProblem.ticket.tooBig') : t('gameProblem.ticket.dragIn').replace('{file}', fileName)}
        </p>
      );
    case 'notInServer':
      return <p className="game-problem__note">{t('gameProblem.ticket.notInServer')}</p>;
    case 'failed':
      return (
        <p className="game-problem__note">
          {t('gameProblem.ticket.failed')}
          {bigLine}
        </p>
      );
    default:
      return null;
  }
}
