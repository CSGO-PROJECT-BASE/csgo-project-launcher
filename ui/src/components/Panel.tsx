// The card every screen is made of.

import type { ReactNode } from 'react';
import './Panel.css';

interface PanelProps {
  title?: string;
  subtitle?: string;
  actions?: ReactNode;
  children?: ReactNode;
  className?: string;
  /** For jumping to the panel from a row of links (Settings, 29 Nov 2026). */
  id?: string;
}

/**
 * The client's panel primitive. Signature treatment: a short accent tick beside
 * the title, so a panel reads as a titled section rather than a box with text
 * floating in it. The tick is the only place the accent appears on an otherwise
 * inactive panel, which is what keeps blue meaningful everywhere else.
 */
export function Panel({ title, subtitle, actions, children, className, id }: PanelProps) {
  return (
    <section id={id} className={className ? `panel ${className}` : 'panel'}>
      {title && (
        <header className="panel__header">
          <div className="panel__heading">
            <span className="panel__tick" aria-hidden="true" />
            <div>
              <h2 className="panel__title">{title}</h2>
              {subtitle && <p className="panel__subtitle">{subtitle}</p>}
            </div>
          </div>
          {actions && <div className="panel__actions">{actions}</div>}
        </header>
      )}
      {children}
    </section>
  );
}
