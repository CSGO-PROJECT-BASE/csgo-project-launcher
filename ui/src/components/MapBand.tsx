/*
 * A map picture drifting slowly behind the top of a panel (15 Nov 2026, the
 * redesign). Put it first inside a panel that has the class "cs-band"; the
 * picture fades into the panel's own colour so the words stay easy to read.
 * Nothing is drawn without a picture, or if the picture fails to load.
 */
export function MapBand({ src }: { src: string }) {
  if (!src) return null;
  return (
    <span className="cs-band__frame" aria-hidden="true">
      <img
        className="cs-band__art cs-kenburns"
        src={src}
        alt=""
        draggable={false}
        onError={(event) => {
          event.currentTarget.style.display = 'none';
        }}
      />
    </span>
  );
}
