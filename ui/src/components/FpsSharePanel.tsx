import { useEffect, useState } from 'react';

import { Panel } from './Panel';
import { SettingSwitch } from './SettingSwitch';
import { bridge } from '../bridge/bridge';
import type { BridgeStatus } from '../bridge/types';
import { useT } from '../i18n/i18n';
import { errorCode } from './legalChoices';

/**
 * FPS sharing, in Settings (23 Dec 2026). The switch that the accept-the-terms
 * screen points to ("You can change this any time in Settings").
 *
 * The answer lives on the host with the player's acceptance (legal_rules.hpp),
 * so it follows the account to any PC. Shown only while the host collects FPS
 * (legal_fps=1): until then there is nothing to switch. Turning it off stops
 * the next game start measuring, and the launcher sends nothing more.
 */
export function FpsSharePanel({ status }: { status: BridgeStatus }) {
  const t = useT();
  const [shown, setShown] = useState(false);
  const [on, setOn] = useState(false);
  const [busy, setBusy] = useState(false);
  const [failed, setFailed] = useState(false);
  // Turned off on this PC, the server not told yet (sent again next start).
  const [offHere, setOffHere] = useState(false);

  useEffect(() => {
    if (status !== 'ready') return;
    let live = true;
    bridge
      .invoke('auth/legal-state')
      .then((answer) => {
        if (!live) return;
        setShown(answer.fps && !answer.needed);
        setOn(answer.fpsCollect);
      })
      .catch(() => {
        if (live) setShown(false);
      });
    return () => {
      live = false;
    };
  }, [status]);

  if (!shown) return null;

  const change = (next: boolean) => {
    setBusy(true);
    setFailed(false);
    setOffHere(false);
    bridge
      .invoke('auth/fps-set', { on: next })
      .then(() => setOn(next))
      .catch((reason: unknown) => {
        // "Off" is off on this PC whatever the server said (review round 1).
        if (!next || errorCode(reason) === 'legal_offhere') {
          setOn(false);
          setOffHere(true);
        } else {
          setFailed(true);
        }
      })
      .finally(() => setBusy(false));
  };

  return (
    <Panel id="settings-fps" title={t('settings.fps.title')}>
      <SettingSwitch
        label={t('legal.fps.title')}
        hint={t('settings.fps.hint')}
        checked={on}
        disabled={busy}
        onChange={change}
      />
      {failed && <p className="notice notice--warning">{t('settings.fps.failed')}</p>}
      {offHere && <p className="notice">{t('settings.fps.offHere')}</p>}
    </Panel>
  );
}
