// Which sheets of the kit the pages before the sign-in carry.
//
// `@ultimat3/ui` is one barrel: importing one button registers the sheets of all hundred
// components, and a sheet of a package rides on every page. That was 139 kB of rules, of which
// these pages use eight files. So the kit's sheets go to the deck, which is in `app/`, and those
// eight are compiled once more from this directory. A class is named after its rules and not after
// its place, so it has the same name: `sheets.test.ts` holds that.
import { dirname } from 'node:path';
import { claimStylesheets } from '@ultimat3/render/server';
import './Alert.module.scss';
import './Button.module.scss';
import './Container.module.scss';
import './CopyButton.module.scss';
import './Icon.module.scss';
import './Link.module.scss';
import './Stack.module.scss';
import './Text.module.scss';

export const KIT = dirname(Bun.resolveSync('@ultimat3/ui', import.meta.dir));

claimStylesheets(KIT, 'app');
