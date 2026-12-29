// The gate's tests as a small container has them, which CI's machines are not: its first process never
// waits for the dead it is given, and what an account makes is its own alone (umask 077). Each of the
// two made the gate red on somebody's machine while CI was green (#227).

/** Takes the orphans of all below it (PR_SET_CHILD_SUBREAPER) and never waits for one. Python gives a
 * command that signal 15 ended as -15, a shell as 143. */
const KEEPS_THE_DEAD = `import ctypes, subprocess, sys
if ctypes.CDLL(None).prctl(36, 1, 0, 0, 0) != 0: sys.exit('bare-box: no PR_SET_CHILD_SUBREAPER')
code = subprocess.call(sys.argv[1:], close_fds=False)
sys.exit(code if code >= 0 else 128 - code)`;

const python = (): boolean => Bun.which('python3', { PATH: process.env['PATH'] ?? '' }) !== null;

/** What cannot be made here, for the summary; undefined when all of it can. */
export const bareBoxLacks = (platform: string = process.platform, hasPython = python()) =>
  platform === 'linux' && hasPython
    ? undefined
    : `no parent that leaves the dead lying (${platform === 'linux' ? 'no python3' : 'Linux alone has one'})`;

/** `argv` in those conditions, as far as they can be made here. Its exit code stays its own. */
export const bareBox = (argv: readonly string[]): string[] => [
  ...['sh', '-c', 'umask 077; exec "$@"', 'sh'],
  ...(bareBoxLacks() === undefined ? ['python3', '-I', '-c', KEEPS_THE_DEAD] : []),
  ...argv,
];
