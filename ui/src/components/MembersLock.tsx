import { Button } from './Button';
import { openShop } from '../membership';
import { useT } from '../i18n/i18n';
import './MembersLock.css';

/**
 * The card shown in place of something that comes with a membership (free and
 * paid limits, 19 Nov 2026). It says what is behind it in plain words and has
 * one button to the Shop page. No item rewards are ever mentioned here.
 */
export function MembersLock({ title, text, compact = false }: { title: string; text: string; compact?: boolean }) {
  const t = useT();
  return (
    <section className={`members-lock${compact ? ' members-lock--compact' : ''}`}>
      <span className="members-lock__badge" aria-hidden="true">
        <svg viewBox="0 0 24 24" width="18" height="18" fill="none" stroke="currentColor" strokeWidth="2" strokeLinecap="round" strokeLinejoin="round">
          <rect x="5" y="11" width="14" height="10" rx="2" />
          <path d="M8 11V8a4 4 0 0 1 8 0v3" />
        </svg>
      </span>
      <div className="members-lock__words">
        <p className="members-lock__title">{title}</p>
        <p className="members-lock__text">{text}</p>
      </div>
      <Button variant="primary" className="members-lock__button" onClick={openShop}>
        {t('lock.button')}
      </Button>
    </section>
  );
}
