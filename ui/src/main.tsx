import { StrictMode } from 'react';
import { createRoot } from 'react-dom/client';
import { App } from './App';
import { ErrorBoundary } from './components/ErrorBoundary';
import './styles/global.css';
// Imported for its side effect: the module stamps the page's start time when
// it is first evaluated, so it must be pulled in before the app tree is built.
import './pageTiming';
import { followMaximisedState } from './window';
import { installMenuSounds } from './gameSounds';

followMaximisedState();
installMenuSounds();

const container = document.getElementById('root');
if (!container) {
  throw new Error('Root container missing from index.html');
}

createRoot(container).render(
  <StrictMode>
    <ErrorBoundary kind="root" name="launcher">
      <App />
    </ErrorBoundary>
  </StrictMode>,
);
