import { Component } from 'react';
import type { ErrorInfo, ReactNode } from 'react';

import { Button } from './Button';
import { Panel } from './Panel';
import { useT } from '../i18n/i18n';

/**
 * Stops one broken screen from blanking the whole launcher.
 *
 * Without this, React unmounts EVERYTHING when any component throws while
 * drawing: one odd reply from the host on one page and the player is left
 * with an empty window and no way back but closing the launcher. There was
 * no boundary anywhere before 27 September 2026.
 *
 * Three kinds:
 *
 *   page   the page body. Shows a short message and a Try again button; the
 *          sidebar, header and party rail stay usable, so the player can
 *          simply go somewhere else. Cleared by itself when `resetKey`
 *          changes (App passes the page key), so navigating away and back
 *          draws the page afresh.
 *   quiet  small always-on pieces (the party card, the news rail, the accept
 *          prompt). Draws nothing while broken and tries again by itself
 *          after a few seconds, so a one-off bad reply cannot take the
 *          accept prompt away for the rest of the session.
 *   root   the last line, around the whole app. Same message as a page, and
 *          Try again redraws the app.
 *
 * The error itself goes to the console with the component stack, which is
 * what anyone debugging it needs.
 */

type BoundaryKind = 'page' | 'quiet' | 'root';

interface ErrorBoundaryProps {
  kind: BoundaryKind;
  /** Which part of the launcher this guards, for the console line. */
  name: string;
  /** Changing this clears a caught error. */
  resetKey?: string;
  children?: ReactNode;
}

interface ErrorBoundaryState {
  failed: boolean;
}

/** How long a quiet boundary waits before it tries to draw its part again. */
const QUIET_RETRY_MS = 5000;

export class ErrorBoundary extends Component<ErrorBoundaryProps, ErrorBoundaryState> {
  state: ErrorBoundaryState = { failed: false };

  private retryTimer: number | undefined;

  static getDerivedStateFromError(): ErrorBoundaryState {
    return { failed: true };
  }

  componentDidCatch(error: Error, info: ErrorInfo): void {
    console.error(`[ui] ${this.props.name} failed to draw:`, error, info.componentStack);
    if (this.props.kind === 'quiet') {
      window.clearTimeout(this.retryTimer);
      this.retryTimer = window.setTimeout(this.reset, QUIET_RETRY_MS);
    }
  }

  componentDidUpdate(previous: ErrorBoundaryProps): void {
    if (this.state.failed && previous.resetKey !== this.props.resetKey) {
      this.reset();
    }
  }

  componentWillUnmount(): void {
    window.clearTimeout(this.retryTimer);
    this.retryTimer = undefined;
  }

  private reset = (): void => {
    window.clearTimeout(this.retryTimer);
    this.retryTimer = undefined;
    this.setState({ failed: false });
  };

  render(): ReactNode {
    if (!this.state.failed) return this.props.children;
    if (this.props.kind === 'quiet') return null;
    return <BrokenScreen root={this.props.kind === 'root'} onRetry={this.reset} />;
  }
}

/** What a broken page (or, as a last resort, the whole app) shows instead. */
function BrokenScreen({ root, onRetry }: { root: boolean; onRetry: () => void }) {
  const t = useT();
  return (
    <Panel title={t('error.page.title')}>
      <div className="empty-state">
        <p className="empty-state__detail">{root ? t('error.root.detail') : t('error.page.detail')}</p>
        <div>
          <Button onClick={onRetry}>{t('common.retry')}</Button>
        </div>
      </div>
    </Panel>
  );
}
