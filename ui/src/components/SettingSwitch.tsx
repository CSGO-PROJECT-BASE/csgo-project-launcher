// An on or off row.

import { useId } from 'react';
import type { ReactNode } from 'react';

import { useT } from '../i18n/i18n';
import './SettingSwitch.css';

interface SettingSwitchProps {
  /** What the option is, in a few words. */
  label: string;
  /** The sentence under the label: what turning it on does. */
  hint?: ReactNode;
  checked: boolean;
  disabled?: boolean;
  /** Called with the state the player asked for. */
  onChange: (next: boolean) => void;
}

/**
 * One on/off option as a row: the label and its explanation on the left, a
 * switch on the right that says On or Off in words (8 Oct 2026).
 *
 * Settings used to draw these as pill buttons whose only sign of being on was
 * blue instead of grey, so a player could not tell which way round an option
 * was. The switch is a real `role="switch"` with `aria-checked`, named by the
 * label and described by the hint, so a screen reader says "Show floats on
 * items, switch, on" and Space or Enter flips it like any button.
 */
export function SettingSwitch({ label, hint, checked, disabled = false, onChange }: SettingSwitchProps) {
  const t = useT();
  const id = useId();
  const labelId = `${id}-label`;
  const hintId = `${id}-hint`;
  return (
    <div className={`setting-switch${disabled ? ' setting-switch--disabled' : ''}`}>
      <div className="setting-switch__text">
        <span className="setting-switch__label" id={labelId}>
          {label}
        </span>
        {hint && (
          <p className="setting-switch__hint" id={hintId}>
            {hint}
          </p>
        )}
      </div>
      <button
        type="button"
        role="switch"
        aria-checked={checked}
        aria-labelledby={labelId}
        aria-describedby={hint ? hintId : undefined}
        className={`switch${checked ? ' switch--on' : ''}`}
        disabled={disabled}
        onClick={() => onChange(!checked)}
      >
        <span className="switch__track" aria-hidden="true">
          <span className="switch__thumb" />
        </span>
        <span className="switch__state" aria-hidden="true">
          {checked ? t('sys.settings.switchOn') : t('sys.settings.switchOff')}
        </span>
      </button>
    </div>
  );
}
