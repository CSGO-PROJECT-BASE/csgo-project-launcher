// ---------------------------------------------------------------------------
// The community host's entry point.
//
// A second Vite entry, not a flag on the first one. The difference is what
// ends up in the bundle: nothing here imports the inventory grid, the shop,
// trades, the map veto, the item catalog or the translation catalog, so none
// of them are parsed, none of them are resident, and none of them can run on
// a machine whose only job is answering other people's requests.
//
// Everything it DOES import is shared with the player launcher -- the same
// bridge, the same Diagnostics page, the same tokens and panels -- so the
// host window cannot drift into showing something the launcher does not.
// ---------------------------------------------------------------------------

import { StrictMode } from 'react';
import { createRoot } from 'react-dom/client';
import { HostApp } from './HostApp';
import { ErrorBoundary } from './components/ErrorBoundary';
import './styles/global.css';
// Side effect only: stamps the page's start time as it is evaluated, so it has
// to be imported before the tree is built. Same reason as main.tsx.
import './pageTiming';
import { followMaximisedState } from './window';
import { setHostWindowPolling } from './bridge/useBridge';

followMaximisedState();
// 8 Nov 2026: the host window re-reads its status every 5 seconds, so it can
// never be left saying "Not hosting" while it hosts. See useBridge.ts.
setHostWindowPolling(5000);

const container = document.getElementById('root');
if (!container) {
  throw new Error('Root container missing from host.html');
}

createRoot(container).render(
  <StrictMode>
    <ErrorBoundary kind="root" name="host window">
      <HostApp />
    </ErrorBoundary>
  </StrictMode>,
);
