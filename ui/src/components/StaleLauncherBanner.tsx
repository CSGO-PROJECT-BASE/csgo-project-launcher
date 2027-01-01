// Says the launcher is older than its pages.

import { useState } from 'react';

import { useHostInfo } from '../bridge/useBridge';
import { contractUnknown, missingCommands } from '../bridge/contract';
import type { BridgeStatus } from '../bridge/types';
import { useT } from '../i18n/i18n';
import './StaleLauncherBanner.css';

interface StaleLauncherBannerProps {
  status: BridgeStatus;
}

/**
 * Says, once and plainly, that the launcher is older than this interface.
 *
 * Without it the symptom is a page that looks broken: a command fails only when
 * somebody clicks the thing that needs it, with a message about a command name
 * that means nothing to a player and not much more to a developer who has
 * forgotten which half they rebuilt.
 *
 * This is the mirror of the CMake check in section 21.7 -- that one catches a
 * stale web bundle at configure time; this catches a stale launcher at runtime,
 * which is the direction CMake cannot see.
 */
export function StaleLauncherBanner({ status }: StaleLauncherBannerProps) {
  const t = useT();
  const { info } = useHostInfo(status);
  const [dismissed, setDismissed] = useState(false);

  const missing = missingCommands(info);
  const unknown = contractUnknown(info);
  if (dismissed || status !== 'ready' || (missing.length === 0 && !unknown)) {
    return null;
  }

  return (
    <div className="stale" role="status">
      <div className="stale__text">
        <p className="stale__title">{t('sys.stale.title')}</p>
        <p className="stale__detail">
          {unknown
            ? t('sys.stale.unknown')
            : t('sys.stale.missing')
                .replace('{count}', String(missing.length))
                .replace(
                  '{list}',
                  // Command names are identifiers, not words: they stay as sent.
                  [
                    ...missing.slice(0, 4),
                    ...(missing.length > 4
                      ? [t('sys.stale.more').replace('{n}', String(missing.length - 4))]
                      : []),
                  ].join(', '),
                )}
        </p>
      </div>
      <button type="button" className="stale__dismiss" onClick={() => setDismissed(true)}>
        {t('sys.stale.dismiss')}
      </button>
    </div>
  );
}
