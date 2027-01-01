import type { LanguageCode } from './i18n/catalog';

/**
 * The two lines under a box where money is typed (29 Dec 2026). {amount} is
 * what we read, {example} is an amount nobody can misread. In a file of their
 * own so that the big word list stays as it is while others work in it.
 */
export const MONEY_READ_WORDS: Record<LanguageCode, { read: string; unclear: string }> = {
  en: { read: 'We read this as {amount}', unclear: 'We can’t be sure how much this is. Type it like {example}' },
  fr: { read: 'Montant compris : {amount}', unclear: 'Ce montant n’est pas clair. Écrivez-le ainsi : {example}' },
  es: { read: 'Lo leemos como {amount}', unclear: 'No está claro cuánto es. Escríbelo así: {example}' },
  it: { read: 'Importo letto: {amount}', unclear: 'L’importo non è chiaro. Scrivilo così: {example}' },
  pt: { read: 'Lemos este valor como {amount}', unclear: 'Não está claro quanto é. Escreva assim: {example}' },
  de: { read: 'Gelesen als {amount}', unclear: 'Der Betrag ist nicht eindeutig. Bitte so eingeben: {example}' },
  ru: { read: 'Мы поняли сумму так: {amount}', unclear: 'Сумма непонятна. Введите её так: {example}' },
  tr: { read: 'Okunan tutar: {amount}', unclear: 'Tutar net değil. Şöyle yazın: {example}' },
  zh: { read: '识别的金额：{amount}', unclear: '无法确定金额。请这样输入：{example}' },
  ar: { read: 'المبلغ كما فهمناه: {amount}', unclear: 'المبلغ غير واضح. اكتبه هكذا: {example}' },
};
