// A plain "not open yet" page.

import { Panel } from '../components/Panel';
import type { BridgeStatus } from '../bridge/types';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';

interface PlaceholderProps {
  title: MessageKey;
  status: BridgeStatus;
}

/**
 * The Shop, and nothing else.
 *
 * It deliberately shows NO data. The brief is explicit that this must not
 * become a mockup, so a section with nothing behind it says so rather than
 * inventing a storefront to fill the space. Copy is product-facing: no
 * "PLACEHOLDER, NOT YET IMPLEMENTED".
 *
 * It used to say the section was "still served by the classic interface",
 * which was true while the GDI client existed. Stage 10 deleted it, so that
 * sentence became a promise pointing at nothing -- the exact kind of stale
 * copy the brief asks to keep away from players.
 */
export function Placeholder({ title, status }: PlaceholderProps) {
  const t = useT();
  return (
    <Panel title={t(title)}>
      <div className="empty-state">
        <p className="overline empty-state__title">
          {status === 'ready' ? t('placeholder.soon') : t('placeholder.notConnected')}
        </p>
        <p className="empty-state__detail">
          {status === 'ready'
            ? t('placeholder.notOpen')
            : t('placeholder.openFromLauncher')}
        </p>
      </div>
    </Panel>
  );
}
