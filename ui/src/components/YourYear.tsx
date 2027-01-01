import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { createPortal } from 'react-dom';

import { Button } from './Button';
import { SettingSwitch } from './SettingSwitch';
import type { PageId } from './Sidebar';
import { bridge } from '../bridge/bridge';
import { useI18n } from '../i18n/i18n';
import type { YearCard, YearOurs } from '../yearCard';
import { YearRecap } from './YearRecap';
import { YearTrialNote } from './YearTrialNote';
import { drawChosenYearPicture, pictureBase64, yearDate, yearShareText } from '../yearCard';
import { FIRST_CARD_YEAR, OOPSIES_YEAR, withYear } from '../yearSeason';
import { cardEnds, markTrialPicture, notNowKeyFor, trialLine, trialShareText, worthAskingWithTrial } from '../yearTrial';
import './YourYear.css';

/**
 * Your 2026 (23 Dec 2026, game-designer "Design 3b - Build list, Your 2026",
 * part 6). Nothing pops up and nothing is posted by itself:
 *
 * - Home: a panel under the welcome. "Not now" hides it on this PC, for that year.
 * - Own profile: a "Your 2026" button.
 * - Both show from 30 December to the end of 29 January, every year, and are off
 *   at any other time (29 Dec 2026, yearSeason.ts). The host names the year.
 * - Staff also see a trial from 26 to 29 December, marked as one everywhere
 *   (yearTrial.ts). The host sends it to nobody else.
 * - The window: the picture, "Show my name" (on), "Add my friend code" (off),
 *   Save picture, Copy picture, Copy text, the small print and "Something looks wrong".
 *
 * The host decides everything about the card (YearCardService): switched off,
 * not made yet, held, or a ban at the moment of asking all show nothing here.
 */

export interface YearStaff {
  step?: string;
  /** Year recap: this account's own card, for example "held: records disagree". */
  thisCard?: string;
  note?: string;
  cards?: Record<string, number>;
  events?: Record<string, number>;
}

export interface YearAnswer {
  show: boolean;
  failed?: boolean;
  /** The card's year. An older host sends none: 2026. */
  year?: number;
  /** Staff only, 26 to 29 December: thrown away on the 30th. */
  trial?: boolean;
  card?: YearCard;
  first?: string;
  last?: string;
  /** Year recap (24 Dec 2026): "What we did with 2026". */
  ours?: YearOurs;
  staff?: YearStaff;
}

/** A card that has a picture to share (screen 9). */
function hasPicture(card: YearCard | undefined): boolean {
  return card?.card === 'full' || card?.card === 'small' || card?.card === 'here';
}

type YearEvent = 'opened' | 'saved' | 'copied' | 'text' | 'report';

export function loadYearCard(event?: YearEvent): Promise<YearAnswer> {
  return bridge
    .invoke('profile/year-card', event ? { event } : {})
    .then((answer) => answer as YearAnswer)
    .catch(() => ({ show: false, failed: true }));
}

function yearOf(answer: YearAnswer | null): number {
  return answer?.year ?? FIRST_CARD_YEAR;
}

function notNow(year: number, trial: boolean): boolean {
  try {
    return window.localStorage.getItem(notNowKeyFor(year, trial)) === '1';
  } catch {
    return false;
  }
}

/** The card once, for whoever asks (Home panel or profile button). Null outside the month. */
function useYearCard(): YearAnswer | null {
  const [answer, setAnswer] = useState<YearAnswer | null>(null);
  useEffect(() => {
    if (!worthAskingWithTrial(Date.now())) return;
    let live = true;
    void loadYearCard().then((found) => {
      if (live) setAnswer(found);
    });
    return () => {
      live = false;
    };
  }, []);
  // A launcher left open goes off with the month too.
  const end = cardEnds(yearOf(answer), answer?.trial === true);
  const [over, setOver] = useState(false);
  useEffect(() => {
    if (!answer?.show) return;
    const check = () => setOver(Date.now() >= end);
    check();
    const timer = window.setInterval(check, 60_000);
    return () => window.clearInterval(timer);
  }, [answer, end]);
  return over || Date.now() >= end ? null : answer;
}

/** The Home panel, straight under the welcome. */
export function YourYearPanel({ name, onNavigate }: { name: string; onNavigate: (page: PageId) => void }) {
  const { t: words, locale } = useI18n();
  const [hidden, setHidden] = useState(false);
  const [open, setOpen] = useState(false);
  const [recap, setRecap] = useState(false);
  const answer = useYearCard();
  const year = yearOf(answer);
  const trial = answer?.trial === true;
  if (hidden || !answer?.show || !answer.card || notNow(year, trial)) return null;
  const t = withYear(words, year);
  const trialText = trial ? trialLine(t, answer.last, locale) : undefined;
  // Another year has no oopsies yet: the words then promise none.
  const oopsies = year === OOPSIES_YEAR;
  const card = answer.card;
  const none = card.card === 'none';
  // Year recap: a held card is "Our 2026", with no word about why.
  const ours = card.card === 'ours';
  const close = () => {
    try {
      window.localStorage.setItem(notNowKeyFor(year, trial), '1');
    } catch {
      // Then it simply shows again next time.
    }
    setHidden(true);
  };
  return (
    <section className="your-year" aria-labelledby="your-year-title">
      <div className="your-year__text">
        <h2 className="your-year__title" id="your-year-title">
          {t(none ? 'yr.none.title' : ours ? 'yr.home.oursTitle' : 'yr.home.title')}
        </h2>
        <p className="your-year__body">{t(none ? 'yr.none.text' : ours ? (oopsies ? 'yr.home.oursText' : 'yr.home.oursTextPlain') : oopsies ? 'yr.home.text' : 'yr.home.textPlain')}</p>
        <YearTrialNote mark={t('yr.trial.mark')} line={trialText} />
        {/* Staff only (the host sends staff for staff alone): what this
            account's card is, so a held one can be seen. */}
        {answer.staff?.thisCard && (
          <p className="your-year__staff">{t('yr.staffCard').replace('{card}', answer.staff.thisCard)}</p>
        )}
      </div>
      <div className="your-year__actions">
        {/* Year recap (24 Dec 2026): the run of screens first, for everyone
            the host sends a card for, then the picture where there is one. */}
        <Button
          onClick={() => {
            setRecap(true);
            // Counted when the recap opens too, not only the picture (review,
            // 24 Dec 2026). The host keeps one a day, so twice does no harm.
            void loadYearCard('opened');
          }}
        >
          {t('yr.home.button')}
        </Button>
        <button type="button" className="your-year__later" onClick={close}>
          {t('yr.home.close')}
        </button>
      </div>
      {recap && (
        <YearRecap
          card={card}
          ours={answer.ours}
          year={year}
          from={answer.first}
          to={answer.last}
          trial={trialText}
          onClose={() => setRecap(false)}
          onPicture={() => {
            setRecap(false);
            if (hasPicture(card)) setOpen(true);
          }}
          onFindMatch={() => {
            setRecap(false);
            onNavigate('play');
          }}
        />
      )}
      {open && <YourYearDialog answer={answer} name={name} onClose={() => setOpen(false)} />}
    </section>
  );
}

/** The own-profile button. Never on somebody else's profile (the caller checks isOwn). */
export function YourYearButton({ name }: { name: string }) {
  const { t } = useI18n();
  const answer = useYearCard();
  const [open, setOpen] = useState(false);
  if (!answer?.show || !hasPicture(answer.card)) return null;
  return (
    <>
      <Button onClick={() => setOpen(true)}>{withYear(t, yearOf(answer))('yr.profileButton')}</Button>
      {open && <YourYearDialog answer={answer} name={name} onClose={() => setOpen(false)} />}
    </>
  );
}

// The window with the player's year in pictures.
export function YourYearDialog({ answer, name, onClose }: { answer: YearAnswer; name: string; onClose: () => void }) {
  const { t: words, language, locale } = useI18n();
  const year = yearOf(answer);
  const t = useMemo(() => withYear(words, year), [words, year]);
  const card = answer.card;
  const trial = answer.trial === true;
  const [showName, setShowName] = useState(true);
  const [addCode, setAddCode] = useState(false);
  const [code, setCode] = useState('');
  const [preview, setPreview] = useState('');
  const [message, setMessage] = useState('');
  const [reported, setReported] = useState(false);
  const canvasRef = useRef<HTMLCanvasElement | null>(null);

  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === 'Escape') onClose();
    };
    document.addEventListener('keydown', onKeyDown);
    return () => document.removeEventListener('keydown', onKeyDown);
  }, [onClose]);

  // Counted once a day on the host.
  useEffect(() => {
    void loadYearCard('opened');
  }, []);

  // Their own friend code, only when they ask for it on the picture.
  useEffect(() => {
    if (!addCode || code) return;
    bridge
      .invoke('referral/view')
      .then((view) => setCode(view.code ?? ''))
      .catch(() => setCode(''));
  }, [addCode, code]);

  useEffect(() => {
    if (!card) return;
    let live = true;
    // The old drawing is dropped at once, so Save and Copy wait for the new
    // one: a name just switched off is never in a saved picture (review r2).
    canvasRef.current = null;
    setPreview('');
    void drawChosenYearPicture(card, {
      name: showName ? name : '',
      friendCode: addCode ? code : '',
      from: answer.first ?? '2026-09-04',
      to: answer.last ?? '2026-12-30',
      t,
      locale,
      rtl: language === 'ar',
    }).then((canvas) => {
      if (!live) return;
      if (trial) markTrialPicture(canvas, t);
      canvasRef.current = canvas;
      setPreview(canvas ? canvas.toDataURL('image/png') : '');
    });
    return () => {
      live = false;
    };
  }, [card, showName, addCode, code, name, answer.first, answer.last, t, locale, language, trial]);

  const save = useCallback(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    bridge
      .invoke('profile/year-card-save', { png: pictureBase64(canvas), year })
      .then(() => {
        setMessage(t('yr.saved'));
        void loadYearCard('saved');
      })
      .catch(() => setMessage(t('yr.saveFailed')));
  }, [t, year]);

  const copyPicture = useCallback(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    canvas.toBlob((blob) => {
      if (!blob || typeof ClipboardItem === 'undefined') {
        setMessage(t('yr.copyFailed'));
        return;
      }
      navigator.clipboard
        .write([new ClipboardItem({ 'image/png': blob })])
        .then(() => {
          setMessage(t('yr.copied'));
          void loadYearCard('copied');
        })
        .catch(() => setMessage(t('yr.copyFailed')));
    }, 'image/png');
  }, [t]);

  const copyText = useCallback(() => {
    if (!card) return;
    navigator.clipboard
      .writeText(trial ? trialShareText(t, yearShareText(card, t)) : yearShareText(card, t))
      .then(() => {
        setMessage(t('yr.copied'));
        void loadYearCard('text');
      })
      .catch(() => setMessage(t('yr.copyFailed')));
  }, [card, t, trial]);

  const report = useCallback(() => {
    void loadYearCard('report').then(() => setReported(true));
  }, []);

  if (!card) return null;
  const staff = answer.staff;
  return createPortal(
    <div
      className="your-year-modal"
      role="dialog"
      aria-modal="true"
      aria-labelledby="your-year-dialog-title"
      onClick={(event) => {
        if (event.target === event.currentTarget) onClose();
      }}
    >
      <div className="your-year-modal__card">
        <h2 className="your-year__title" id="your-year-dialog-title">
          {t(card.card === 'here' ? 'yr.pic.here' : 'yr.pic.title')}
        </h2>
        <div className="your-year-modal__layout">
          <div className="your-year-modal__picture">
            {preview ? <img src={preview} alt="" /> : <div className="your-year-modal__blank" />}
          </div>
          <div className="your-year-modal__side">
            <YearTrialNote mark={t('yr.trial.mark')} line={trial ? trialLine(t, answer.last, locale) : undefined} />
            <SettingSwitch label={t('yr.showName')} checked={showName} onChange={setShowName} />
            <SettingSwitch label={t('yr.addCode')} checked={addCode} onChange={setAddCode} />
            <div className="your-year-modal__buttons">
              <Button variant="primary" onClick={save} disabled={!preview}>
                {t('yr.save')}
              </Button>
              <Button onClick={copyPicture} disabled={!preview}>
                {t('yr.copyPicture')}
              </Button>
              <Button onClick={copyText}>{t('yr.copyText')}</Button>
            </div>
            {message && (
              <p className="your-year-modal__message" role="status">
                {message}
              </p>
            )}
            <p className="your-year-modal__small">
              {t(year === OOPSIES_YEAR || !answer.last ? 'yr.smallPrint' : 'yr.smallPrintTo')
                .replace('{kind}', card.kind === 'wingman' ? 'Wingman' : '5v5')
                .replace('{last}', yearDate(answer.last ?? '', locale))}
            </p>
            {reported ? (
              <p className="your-year-modal__small" role="status">
                {t('yr.reportSent')}
              </p>
            ) : (
              <button type="button" className="your-year__later" onClick={report}>
                {t('yr.report')}
              </button>
            )}
            {staff && (
              <div className="your-year-modal__staff">
                <p className="your-year-modal__small">{t('yr.staffTitle')}</p>
                <p className="your-year-modal__small">
                  {t('yr.staffStep').replace('{step}', staff.step ?? '').replace('{note}', staff.note ?? '')}
                </p>
                <p className="your-year-modal__small">
                  {Object.entries({ ...(staff.cards ?? {}), ...(staff.events ?? {}) })
                    .map(([key, value]) => `${key} ${value}`)
                    .join(' · ')}
                </p>
              </div>
            )}
            <div className="your-year-modal__close">
              <Button onClick={onClose}>{t('am.close')}</Button>
            </div>
          </div>
        </div>
      </div>
    </div>,
    document.body,
  );
}
