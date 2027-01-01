// Diagnostics: build, connection and start-up times.

import { useCallback, useState } from 'react';

import { Button } from '../components/Button';
import { Panel } from '../components/Panel';
import { bridge } from '../bridge/bridge';
import {
  useClientStatus,
  useCoordinatorEvents,
  useDiagnosticsTimings,
  useHostInfo,
} from '../bridge/useBridge';
import { launcherVersion } from '../bridge/contract';
import type { BackendMode, BridgeStatus, CommandTiming, HostStatus } from '../bridge/types';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import './Diagnostics.css';

interface DiagnosticsProps {
  status: BridgeStatus;
}

/** cs::InventoryManager::BackendMode, in the words a player would use. */
const BACKEND_LABELS: Record<BackendMode, MessageKey> = {
  'host-database': 'sys.diag.backend.host',
  'remote-service': 'sys.diag.backend.remote',
  disabled: 'sys.diag.backend.offline',
};

/**
 * Steam has two independent facts -- whether an account was detected and
 * whether the client is running -- and collapsing them into one word would lose
 * the case that actually matters when something is wrong.
 */
function describeSteam(client: HostStatus, t: (key: MessageKey) => string): string {
  if (!client.steamDetected) return t('sys.diag.steam.none');
  const who = client.personaName || client.steamId64;
  return t(client.steamRunning ? 'sys.diag.steam.running' : 'sys.diag.steam.notRunning').replace(
    '{name}',
    who,
  );
}


/** A mark that never happened is -1, and says so rather than reading as instant. */
function markText(ms: number, t: (key: MessageKey) => string): string {
  return ms < 0 ? t('sys.diag.notReached') : `${ms} ms`;
}

/**
 * Microseconds are what the launcher records; milliseconds are what people read.
 * Whole milliseconds for every figure of 1 ms or more (8 Oct 2026): two decimal
 * places under 10 ms and none above put "9.00 ms" and "22 ms" in the same column.
 */
function micros(value: number): string {
  if (value < 1000) return `${value} \u00b5s`;
  return `${Math.round(value / 1000)} ms`;
}

// The table with how long each command took.
function TimingTable({ rows }: { rows: CommandTiming[] }) {
  const t = useT();
  if (rows.length === 0) {
    return <p className="empty-state__detail">{t('sys.diag.noCommands')}</p>;
  }
  return (
    <div className="diag__scroll">
      <table className="diag__table">
        <thead>
          <tr>
            <th>{t('sys.diag.col.command')}</th>
            <th>{t('sys.diag.col.calls')}</th>
            <th>{t('sys.diag.col.total')}</th>
            <th>{t('sys.diag.col.slowest')}</th>
            <th>{t('sys.diag.col.queued')}</th>
          </tr>
        </thead>
        <tbody>
          {rows.map((row) => (
            <tr key={row.command}>
              <td className="diag__table-name">
                {row.command}
                {row.failures > 0 && (
                  <span className="diag__failures"> {t('sys.diag.failed').replace('{n}', String(row.failures))}</span>
                )}
              </td>
              <td>{row.calls}</td>
              <td>{micros(row.totalMicros)}</td>
              <td>{micros(row.maxMicros)}</td>
              {/* Queue time is the column that makes the rest actionable: high
                  total with near-zero queue means the command is slow; high
                  queue means it waited behind something else. */}
              <td>{micros(row.maxQueueMicros)}</td>
            </tr>
          ))}
        </tbody>
      </table>
    </div>
  );
}

const STATUS_COPY: Record<BridgeStatus, { label: MessageKey; detail: MessageKey; tone: string }> = {
  connecting: {
    label: 'sys.diag.status.connecting',
    detail: 'sys.diag.status.connecting.detail',
    tone: 'warning',
  },
  ready: {
    label: 'sys.diag.status.ready',
    detail: 'sys.diag.status.ready.detail',
    tone: 'success',
  },
  unavailable: {
    label: 'sys.diag.status.unavailable',
    detail: 'sys.diag.status.unavailable.detail',
    tone: 'muted',
  },
};

/**
 * Stage 3 target: the smallest honest page.
 *
 * It reports the bridge's own state and the four facts the native host will
 * answer for at this stage — all of them read from C++ via `host/status`, none
 * of them typed into the web app. Where a value is not known, the page says so
 * rather than showing a plausible-looking placeholder. Stage 5 grows this into
 * the real Diagnostics view once the client status commands land.
 */
/**
 * The reconnect attempt's own state.
 *
 * Four states, not two. 'idle' is "we have not tried in this session", which
 * is different from 'connected' -- the row above already says whether the
 * backend is up, and this only reports what the BUTTON did. Collapsing the two
 * would have the button claim credit for a connection that was there all
 * along.
 */
type ReconnectState =
  | { phase: 'idle' }
  | { phase: 'connecting' }
  | { phase: 'connected'; message: string }
  | { phase: 'failed'; message: string };

// The Diagnostics page.
export function Diagnostics({ status }: DiagnosticsProps) {
  const t = useT();
  const copy = STATUS_COPY[status];
  const { info, error } = useHostInfo(status);
  const { client } = useClientStatus(status);
  const events = useCoordinatorEvents(status);
  const { startup, commands, refresh } = useDiagnosticsTimings(status);

  const [reconnect, setReconnect] = useState<ReconnectState>({ phase: 'idle' });

  // Tries to connect again.
  const attemptReconnect = useCallback(() => {
    setReconnect({ phase: 'connecting' });
    bridge
      .invoke('inventory/reconnect')
      .then((result) => {
        // An unreachable service is a SUCCESSFUL call that answers "no", so
        // the failed state is read from the payload rather than from a
        // rejection. The rejection below is for the command not running at
        // all -- an old launcher, a dead bridge.
        setReconnect(
          result.connected
            ? { phase: 'connected', message: result.message }
            : { phase: 'failed', message: result.message },
        );
        // client/status re-reads itself off the client.status-changed event
        // the command emits, so the rows above update without being told.
      })
      .catch((reason: unknown) => {
        setReconnect({
          phase: 'failed',
          message: reason instanceof Error ? reason.message : String(reason),
        });
      });
  }, []);

  // One place decides how an unknown value reads, so no row can quietly
  // invent a default.
  const unknown = error ? t('sys.diag.unavailable') : t('sys.diag.notReported');

  return (
    <>
    <Panel
      title={t('nav.diagnostics')}
      subtitle={t('sys.diag.subtitle')}
    >
      <dl className="diag">
        <div className="diag__row">
          <dt className="overline">{t('sys.diag.interface')}</dt>
          <dd>React (WebView2)</dd>
        </div>
        <div className="diag__row">
          <dt className="overline">{t('sys.diag.nativeBridge')}</dt>
          <dd className={`diag__value diag__value--${copy.tone}`}>{t(copy.label)}</dd>
        </div>
        {/* Version first, then the hash. Two facts, not one: the version is
            what a player quotes and what an update check compares; the hash is
            what identifies the commit in a bug report. Diagnostics is the only
            page that shows the hash at all. */}
        <div className="diag__row">
          <dt className="overline">{t('sys.diag.version')}</dt>
          <dd className="diag__value">{launcherVersion(info) ?? unknown}</dd>
        </div>
        <div className="diag__row">
          <dt className="overline">{t('sys.diag.build')}</dt>
          <dd className="diag__value diag__value--mono">{info?.buildStamp ?? unknown}</dd>
        </div>
        <div className="diag__row">
          <dt className="overline">{t('sys.diag.buildType')}</dt>
          <dd>{info ? (info.adminBuild ? t('sys.diag.buildAdmin') : t('sys.diag.buildPlayer')) : unknown}</dd>
        </div>
        <div className="diag__row diag__row--wide">
          <dt className="overline">{t('sys.diag.coordinator')}</dt>
          <dd className="diag__value diag__value--mono">
            {info
              ? t(info.coordinatorHosting ? 'sys.diag.hostedHere' : 'sys.diag.hostedElsewhere').replace(
                  '{url}',
                  info.coordinatorUrl || unknown,
                )
              : unknown}
          </dd>
        </div>
        <div className="diag__row">
          <dt className="overline">Steam</dt>
          <dd>{client ? describeSteam(client, t) : unknown}</dd>
        </div>
        {/* State only. This row and the Detail row below used to carry the
            inventory service's address, which put the community host's IP into
            every Diagnostics screenshot; the launcher no longer sends it (see
            InventoryManager::connect_backend). */}
        <div className="diag__row diag__row--wide">
          <dt className="overline">{t('sys.diag.backend')}</dt>
          <dd className="diag__backend">
            <span className={reconnect.phase === 'failed' ? 'diag__value diag__value--warning' : undefined}>
              {client ? t(BACKEND_LABELS[client.backendMode]) : unknown}
            </span>
            <Button
              disabled={status !== 'ready' || reconnect.phase === 'connecting'}
              onClick={attemptReconnect}
            >
              {reconnect.phase === 'connecting' ? t('sys.diag.reconnecting') : t('sys.diag.reconnect')}
            </Button>
          </dd>
        </div>

        {/* Only after the button has been used. Before that the row would be
            reporting on something that never happened. */}
        {reconnect.phase !== 'idle' && (
          <div className="diag__row diag__row--wide">
            <dt className="overline">{t('sys.diag.reconnectRow')}</dt>
            <dd className="diag__detail">
              {reconnect.phase === 'connecting'
                ? t('sys.diag.dialling')
                : reconnect.message}
            </dd>
          </div>
        )}
        <div className="diag__row">
          <dt className="overline">{t('sys.diag.inventoryVersion')}</dt>
          <dd className="diag__value diag__value--mono">
            {client ? client.inventoryVersion : unknown}
          </dd>
        </div>
        <div className="diag__row">
          <dt className="overline">{t('sys.diag.events')}</dt>
          <dd>
            {events.count === 0
              ? t('sys.diag.events.none')
              : t('sys.diag.events.some')
                  .replace('{count}', String(events.count))
                  .replace('{last}', events.last ?? '')}
          </dd>
        </div>
        <div className="diag__row diag__row--wide">
          <dt className="overline">{t('sys.diag.detail')}</dt>
          <dd className="diag__detail">
            {/* An error outranks everything; otherwise the launcher's own
                summary if it has one, and only then the generic line. */}
            {error ?? (client?.message || t(copy.detail))}
          </dd>
        </div>
      </dl>
    </Panel>

    <Panel
      title={t('sys.diag.startup.title')}
      subtitle={t('sys.diag.startup.subtitle')}
      actions={<Button onClick={refresh}>{t('sys.diag.refresh')}</Button>}
    >
      <dl className="diag">
        <div className="diag__row">
          <dt className="overline">{t('sys.diag.windowShown')}</dt>
          <dd className="diag__value--mono">{startup ? markText(startup.windowMs, t) : '-'}</dd>
        </div>
        <div className="diag__row">
          <dt className="overline">{t('sys.diag.webViewReady')}</dt>
          <dd className="diag__value--mono">{startup ? markText(startup.webViewMs, t) : '-'}</dd>
        </div>
        <div className="diag__row">
          <dt className="overline">{t('sys.diag.backendRead')}</dt>
          <dd className="diag__value--mono">{startup ? markText(startup.backendMs, t) : '-'}</dd>
        </div>
        <div className="diag__row">
          <dt className="overline">{t('sys.diag.pageScript')}</dt>
          <dd className="diag__value--mono">{startup ? markText(startup.pageBootMs, t) : '-'}</dd>
        </div>
        <div className="diag__row">
          <dt className="overline">{t('sys.diag.pageReady')}</dt>
          <dd className="diag__value--mono">{startup ? markText(startup.pageRenderMs, t) : '-'}</dd>
        </div>
        <div className="diag__row diag__row--wide">
          <dt className="overline">{t('sys.diag.measuredFrom')}</dt>
          <dd className="diag__detail">
            {t('sys.diag.measuredFrom.detail')}
          </dd>
        </div>
      </dl>
    </Panel>

    <Panel
      title={t('sys.diag.bridge.title')}
      subtitle={t('sys.diag.bridge.subtitle')}
      actions={<Button onClick={refresh}>{t('sys.diag.refresh')}</Button>}
    >
      <TimingTable rows={commands} />
    </Panel>
    </>
  );
}
