// A team's logo.

import { useT } from '../i18n/i18n';
import './TeamLogo.css';

interface TeamLogoProps {
  /** Base64 PNG (64 or 256 px) from the host, or '' for none. */
  logo: string;
  name: string;
  tag?: string;
  size?: 'sm' | 'md' | 'lg';
}

/**
 * A team's logo, or its tag on a plate when it has none. The host hands the
 * PNG over as base64 text inside the JSON (no static route, and no URL the
 * release gate could not cover), so this is a data: URL and nothing more.
 */
export function TeamLogo({ logo, name, tag, size = 'md' }: TeamLogoProps) {
  const t = useT();
  if (logo) {
    return (
      <img
        className={`team-logo team-logo--${size}`}
        src={`data:image/png;base64,${logo}`}
        alt={t('tm.logoAlt').replace('{name}', name)}
        draggable={false}
      />
    );
  }
  const letters = (tag || name).trim().slice(0, 3).toUpperCase() || '?';
  return (
    <span className={`team-logo team-logo--${size} team-logo--plate`} aria-hidden="true">
      {letters}
    </span>
  );
}
