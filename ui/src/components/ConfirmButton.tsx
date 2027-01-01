// A button that asks once more.

import { useEffect, useState } from 'react';
import type { ReactNode } from 'react';

import { Button } from './Button';
import { useT } from '../i18n/i18n';

interface ConfirmButtonProps {
  children: ReactNode;
  /** What the armed button says; defaults to "Confirm". */
  armedLabel?: ReactNode;
  variant?: 'primary' | 'secondary' | 'danger';
  disabled?: boolean;
  title?: string;
  onConfirm: () => void;
}

/**
 * Two clicks for one irreversible thing, without a browser dialog.
 *
 * First click arms it (the label changes, the button turns to danger);
 * a second click within four seconds fires; leaving it alone disarms it.
 * The launcher has no window.confirm anywhere -- a native modal on top of a
 * WebView is a thing players report as the app freezing -- so this is the
 * shape every "are you sure" on the team pages takes.
 */
export function ConfirmButton({
  children, armedLabel, variant = 'secondary', disabled, title, onConfirm,
}: ConfirmButtonProps) {
  const t = useT();
  const [armed, setArmed] = useState(false);

  useEffect(() => {
    if (!armed) return;
    const timer = window.setTimeout(() => setArmed(false), 4000);
    return () => window.clearTimeout(timer);
  }, [armed]);

  return (
    <Button
      variant={armed ? 'danger' : variant}
      disabled={disabled}
      title={title}
      onBlur={() => setArmed(false)}
      onClick={() => {
        if (!armed) {
          setArmed(true);
          return;
        }
        setArmed(false);
        onConfirm();
      }}
    >
      {armed ? (armedLabel ?? t('sys.confirm')) : children}
    </Button>
  );
}
