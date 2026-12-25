// The store's own refusals as sentences: what is wrong, and what to do.
import type { DeckTranslator } from '../parts/text';
import type { DeckWords } from './deck';

export const storeWords =
  (t: DeckTranslator): DeckWords =>
  (code, { address }) => {
    switch (code) {
      case 'unreachable':
        return {
          code,
          message: t('deck.store.unreachable', { address }),
          fix: t('deck.store.unreachableFix'),
        };
      case 'no_network':
        return { code, message: t('deck.store.noNetwork') };
      case 'no_hub':
        return { code, message: t('deck.store.noHub'), fix: t('deck.store.offlineFix') };
      case 'signed_out':
        return { code, message: t('deck.store.signedOut') };
      case 'bad_address':
        return { code, message: t('deck.store.badAddress'), fix: t('deck.store.badAddressFix') };
      case 'relays_full':
        return { code, message: t('deck.store.relaysFull'), fix: t('deck.store.relaysFullFix') };
      case 'relay_unknown':
        return {
          code,
          message: t('deck.store.relayUnknown'),
          fix: t('deck.store.relayUnknownFix'),
        };
      case 'interrupted':
        return {
          code,
          message: t('deck.store.interrupted', { address }),
          fix: t('deck.store.interruptedFix'),
        };
      case 'offline':
        return {
          code,
          message: t('deck.store.offline', { address }),
          fix: t('deck.store.offlineFix'),
        };
      case 'bad_answer':
        return {
          code,
          message: t('deck.store.badAnswer', { address }),
          fix: t('deck.store.badAnswerFix'),
        };
      case 'relay_changed':
        return {
          code,
          message: t('deck.store.relayChanged', { address }),
          fix: t('deck.store.relayChangedFix'),
        };
      case 'cancelled':
        return { code, message: t('deck.store.cancelled') };
      case 'too_large':
        return { code, message: t('deck.store.tooLarge'), fix: t('deck.store.tooLargeFix') };
    }
  };
