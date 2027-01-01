import { useEffect, useState } from 'react';

import { bridge } from './bridge/bridge';
import { pageBootMs } from './pageTiming';
import { Diagnostics } from './pages/Diagnostics';
import { Panel } from './components/Panel';
import { WindowControls } from './components/WindowControls';
import { dragRegion } from './window';
import { useBridgeStatus, useClientStatus, useHostInfo } from './bridge/useBridge';
import './HostApp.css';

/**
 * The community host's window.
 *
 * One page, and it is the page an operator was already using: Diagnostics,
 * unchanged and imported rather than copied, so a change to it shows up here
 * too. Above it sits the one thing Diagnostics does not say, because on a
 * player's launcher it is never in doubt -- whether this machine is currently
 * serving the community.
 *
 * WHAT IS NOT HERE, and why that is the point: no sign-in, no shell, no
 * sidebar, no notifications, no Discord panel, no update gate. A host has no
 * player to sign in, nowhere to navigate to, and nobody watching for a match
 * to accept. The native side skips the matching work -- see
 * `host_ui_mode()` in web_view_host.cpp -- so this is not a UI that hides the
 * launcher, it is a UI with no launcher behind it.
 */
export function HostApp() {
  const status = useBridgeStatus();
  const { client } = useClientStatus(status);
  const { info } = useHostInfo(status);

  // Uptime is the number an operator glances at, and it is the one thing on
  // this page nothing else reports. Counted from when the window opened
  // rather than asked for: the process and the window start together in this
  // mode, and a second number that could disagree with the first by a few
  // seconds would only invite the question of which one is right.
  const [openedAt] = useState(() => Date.now());
  const [uptime, setUptime] = useState('0m');
  useEffect(() => {
    const format = () => {
      const seconds = Math.floor((Date.now() - openedAt) / 1000);
      const days = Math.floor(seconds / 86400);
      const hours = Math.floor((seconds % 86400) / 3600);
      const minutes = Math.floor((seconds % 3600) / 60);
      if (days > 0) return `${days}d ${hours}h ${minutes}m`;
      if (hours > 0) return `${hours}h ${minutes}m`;
      return `${minutes}m`;
    };
    setUptime(format());
    const timer = window.setInterval(() => setUptime(format()), 30_000);
    return () => window.clearInterval(timer);
  }, [openedAt]);

  // Tell the host the page is listening (2 Nov 2026).
  //
  // The host holds back every change notice until the page says this, so a
  // notice is never sent before anything is listening. The player launcher
  // has always said it (App.tsx); this window never did, so the notice sent
  // once the database connects was held forever. The status was then stuck
  // on the first read, taken before the database had connected, and the
  // window said "Not hosting" while it was hosting. Placed after the hooks
  // above, so their listeners are already set up when the held notices come.
  //
  // 8 Nov 2026: tried again every 10 seconds until it gets through, so one
  // failed call can never leave every change notice held for good.
  useEffect(() => {
    if (status !== 'ready') return;
    let done = false;
    let timer = 0;
    const tell = () => {
      void bridge
        .invoke('ui/ready', { bootMs: pageBootMs, renderMs: Math.round(performance.now()) })
        .then(() => {
          done = true;
        })
        .catch((error: unknown) => {
          console.warn('[bridge] ui/ready failed:', error);
          if (!done) timer = window.setTimeout(tell, 10_000);
        });
    };
    tell();
    return () => {
      done = true;
      window.clearTimeout(timer);
    };
  }, [status]);

  // Three separate facts, deliberately not collapsed into one word. A host
  // whose database is down is not the same as one that never was the host,
  // and the second is the one where somebody has the wrong machine running.
  const hostingDatabase = client?.backendMode === 'host-database';
  const databaseUp = client?.databaseConnected === true;
  const coordinatorHere = info?.coordinatorHosting === true;

  const serving = hostingDatabase && databaseUp && coordinatorHere;

  let verdict: string;
  let tone: string;
  if (!client || !info) {
    verdict = 'Starting up';
    tone = 'warning';
  } else if (serving) {
    verdict = 'Serving the community';
    tone = 'success';
  } else if (hostingDatabase && !databaseUp) {
    verdict = 'Database unreachable';
    tone = 'warning';
  } else if (!coordinatorHere) {
    verdict = 'Coordinator is not hosted here';
    tone = 'warning';
  } else {
    verdict = 'Not hosting';
    tone = 'warning';
  }

  return (
    <div className="hostwin">
      {/* The whole strip is the drag handle; dragRegion ignores presses that
          land on something clickable, so the caption buttons still work. */}
      <header className="hostwin__bar" {...dragRegion()}>
        <span className="hostwin__mark" aria-hidden="true" />
        <div className="hostwin__titles">
          <h1 className="hostwin__title">CS:GO Project</h1>
          <p className="hostwin__subtitle">Community host</p>
        </div>
        <span className={`hostwin__state hostwin__state--${tone}`}>{verdict}</span>
        <WindowControls />
      </header>

      <main className="hostwin__body">
        <Panel
          title="Hosting"
          subtitle="What this machine is doing for everyone else."
        >
          <dl className="diag">
            <div className="diag__row">
              <dt className="overline">Status</dt>
              <dd className={`diag__value diag__value--${tone}`}>{verdict}</dd>
            </div>
            <div className="diag__row">
              <dt className="overline">Window open</dt>
              <dd className="diag__value diag__value--mono">{uptime}</dd>
            </div>
            <div className="diag__row">
              <dt className="overline">Coordinator</dt>
              <dd>{coordinatorHere ? 'Hosted here' : 'Hosted elsewhere'}</dd>
            </div>
            <div className="diag__row">
              <dt className="overline">Database</dt>
              <dd className={databaseUp ? undefined : 'diag__value diag__value--warning'}>
                {databaseUp ? 'Connected' : 'Not connected'}
              </dd>
            </div>
            <div className="diag__row diag__row--wide">
              <dt className="overline">Mode</dt>
              <dd className="diag__detail">
                Host window. Sign-in, inventory, the shop, trades, matchmaking and Rich
                Presence are not running in this process — they were never started, not
                hidden. Closing this window asks whether to keep hosting in the
                background; only answering no stops the services.
              </dd>
            </div>
          </dl>
        </Panel>

        {/* The same page the launcher shows, imported rather than copied. */}
        <Diagnostics status={status} />
      </main>
    </div>
  );
}
