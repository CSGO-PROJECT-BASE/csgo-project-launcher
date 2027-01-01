import { useState } from 'react';
import type { ReactNode } from 'react';

import { RADAR_SIZE, radarInfo, radarUrl } from '../radar';
import type { RadarInfo } from '../radar';
import { useT } from '../i18n/i18n';

/**
 * The map's overhead picture with a drawing surface over it. Everything
 * drawn inside is in the radar's own 1024 square, so a caller converts a map
 * position once (toRadar) and never thinks about the size on screen.
 *
 * Two-floor maps get an Upper / Lower switch; the caller is told which floor
 * is showing and decides what to draw or dim.
 */
export function useFloors(map: string): { info: RadarInfo | null; lower: boolean; setLower: (lower: boolean) => void } {
  const [lower, setLower] = useState(false);
  return { info: radarInfo(map), lower, setLower };
}

export function Radar({
  map,
  lower,
  onFloor,
  children,
  under,
  over,
}: {
  map: string;
  lower: boolean;
  onFloor: (lower: boolean) => void;
  /** SVG content, in the 1024 square. */
  children?: ReactNode;
  /** Drawn between the picture and the SVG (a canvas, for the heat). */
  under?: ReactNode;
  /** HTML laid over everything (the kill feed). */
  over?: ReactNode;
}) {
  const t = useT();
  const info = radarInfo(map);
  const url = radarUrl(map, lower);
  if (!info || !url) {
    return (
      <div className="aradar aradar--none">
        <p className="row__meta">{t('an.map.none')}</p>
      </div>
    );
  }
  return (
    <div className="aradar">
      <img className="aradar__picture" src={url} alt="" draggable={false} />
      {under}
      <svg className="aradar__draw" viewBox={`0 0 ${RADAR_SIZE} ${RADAR_SIZE}`} aria-hidden="true">
        {children}
      </svg>
      {over}
      {info.lowerBelow !== undefined && (
        <div className="aradar__floors">
          <button type="button" className={`manalysis__chip${!lower ? ' manalysis__chip--on' : ''}`} onClick={() => onFloor(false)}>
            {t('an.map.upper')}
          </button>
          <button type="button" className={`manalysis__chip${lower ? ' manalysis__chip--on' : ''}`} onClick={() => onFloor(true)}>
            {t('an.map.lower')}
          </button>
        </div>
      )}
    </div>
  );
}

/** A row of small switches: one of several choices. */
export function Choice<T extends string>({
  value,
  options,
  onChange,
}: {
  value: T;
  options: Array<{ value: T; label: string }>;
  onChange: (value: T) => void;
}) {
  return (
    <div className="achoice" role="group">
      {options.map((option) => (
        <button
          key={option.value}
          type="button"
          aria-pressed={value === option.value}
          className={`achoice__option${value === option.value ? ' achoice__option--on' : ''}`}
          onClick={() => onChange(option.value)}
        >
          {option.label}
        </button>
      ))}
    </div>
  );
}
