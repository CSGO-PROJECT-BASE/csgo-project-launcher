import { STATS_MODES } from '../statsMode';
import type { StatsMode } from '../bridge/types';
import { useT } from '../i18n/i18n';
import './StatsModeSwitch.css';

/**
 * The 5v5 / Wingman switch (14 Nov 2026), as two tabs. Used on the Stats page
 * and on the profile pages. `available` greys out a mode with nothing to show.
 */
export function StatsModeSwitch({
  value,
  onChange,
  available,
  className,
}: {
  value: StatsMode;
  onChange: (mode: StatsMode) => void;
  available?: (mode: StatsMode) => boolean;
  className?: string;
}) {
  const t = useT();
  return (
    <div className={`tabs stats-mode${className ? ` ${className}` : ''}`} role="tablist" aria-label={t('st.mode.label')}>
      {STATS_MODES.map((id) => (
        <button
          key={id}
          type="button"
          role="tab"
          aria-selected={value === id}
          disabled={available ? !available(id) : false}
          title={t(id === 'wingman' ? 'st.mode.hintWingman' : 'st.mode.hint5v5')}
          className={`tab${value === id ? ' tab--current' : ''}`}
          onClick={() => onChange(id)}
        >
          {t(id === 'wingman' ? 'st.mode.wingman' : 'st.mode.5v5')}
        </button>
      ))}
    </div>
  );
}
