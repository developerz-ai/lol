// A device that wants push messages, and one that no longer does. The framework's own pair.
import { pushSubscribe, pushUnsubscribe } from '@ultimat3/pwa';
import { USE_DECK } from '../../shared/roles';

export const pushOn = pushSubscribe({ permission: USE_DECK });
export const pushOff = pushUnsubscribe({ permission: USE_DECK });
