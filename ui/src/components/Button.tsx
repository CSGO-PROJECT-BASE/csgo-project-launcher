// The one button every screen uses, in its few looks and sizes.

import type { ButtonHTMLAttributes, ReactNode } from 'react';
import './Button.css';

interface ButtonProps extends ButtonHTMLAttributes<HTMLButtonElement> {
  variant?: 'primary' | 'secondary' | 'danger';
  children: ReactNode;
}

/**
 * Control labels get their own weight so a button never looks like a sentence
 * that happens to sit on a coloured plate. Labels authored in caps are treated
 * as overlines and tracked — that is what makes FIND MATCH read as a
 * game-client control rather than a web button.
 */
export function Button({ variant = 'secondary', children, className, ...rest }: ButtonProps) {
  const tracked = typeof children === 'string' && children === children.toUpperCase()
    && /[A-Z]/.test(children);
  // className is pulled OUT of the rest spread and merged rather than left to
  // land after it. Spread last, a caller passing className replaced the whole
  // string -- silently taking the variant and the tracking with it, and
  // leaving a button with no button styling at all.
  const classes = `btn btn--${variant}${tracked ? ' btn--tracked' : ''}${
    className ? ` ${className}` : ''
  }`;
  return (
    <button type="button" className={classes} {...rest}>
      {children}
    </button>
  );
}
