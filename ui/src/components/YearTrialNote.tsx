import './YearTrialNote.css';

/**
 * The mark on a trial year card (yearTrial.ts), for staff only: on Home, in
 * the run of screens and beside the picture. Nothing on a real card.
 */
export function YearTrialNote({ mark, line }: { mark: string; line?: string }) {
  if (!line) return null;
  return (
    <p className="year-trial" role="note">
      <strong className="year-trial__mark">{mark}</strong> {line}
    </p>
  );
}
