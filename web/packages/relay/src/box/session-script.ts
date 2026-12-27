// What makes, resumes and ends a session on its server: one text, sent with every order, with the
// two files in it that it writes there.
import common from './scripts/common.sh' with { type: 'text' };
import into from './scripts/into.sh' with { type: 'text' };
import runText from './scripts/run.sh' with { type: 'text' };
import sessionText from './scripts/session.sh' with { type: 'text' };
import confText from './scripts/tmux.conf' with { type: 'text' };
import { quote } from './ssh/command';

export const script = `run_text=${quote((into + runText).trimEnd())}
conf_text=${quote(confText.trimEnd())}
${common}${into}${sessionText}`;
