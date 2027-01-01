// A machine for relay.sh: a docker, a ufw and a curl that only note what they are asked.
import { chmodSync, mkdirSync, mkdtempSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const SCRIPT = join(import.meta.dir, '../../relay.sh');
export const LINK = 'https://lol.example.com/deck#/join/203-0-113-7.sslip.io~pw~1';

interface Machine {
  /** Body of a stub, by program; `null`: the program is not there. */
  readonly programs?: Readonly<Record<string, string | null>>;
  readonly env?: Readonly<Record<string, string>>;
  readonly args?: readonly string[];
  /** Of the containers, beside those of a relay that runs; `null`: not there. */
  readonly there?: Readonly<Record<string, string | null>>;
  /** Whose the data is, and its copy; `null`: there is none. */
  readonly data?: string;
  readonly copy?: string | null;
  /** The power goes at this call of docker, counted from 1, and then the same line is run again. */
  readonly cutAt?: number;
}

/** The power goes before docker does what it is asked: the script ends as nothing else ends one. */
const CUT = `
if [ -n "$CUT" ]; then
  echo >>"$HOME/calls"
  if [ "$(grep -c '' "$HOME/calls")" -ge "$CUT" ]; then kill -9 "$(cat "$HOME/pid")"; exit 137; fi
fi`;

/**
 * Containers as files: `name` holds the settings, `name.image` its image, and `name.up` is there while
 * it runs. A relay of a new image does what `NEW` says: works, never gets a link (`waits`), falls over
 * at once or as soon as it has its link (`falls`, `ends`), has one and does not answer (`deaf`), or
 * cannot even be started (`stuck`); and `KEEP` is how its look at the data ends, `AGAIN` the second one.
 * It makes `data` its own, and the old one then starts only on what `copy` has. As it stops, that one
 * still writes a line. An `OLD` that is `mute` knows `relay join`, and not `relay health`.
 */
export const DOCKER = `
cd "$HOME/boxes"
for last; do :; done
case "$1" in
  exec)
    [ -e "$2.up" ] || { echo 'Error response from daemon: it is not running' >&2; exit 1; }
    [ "$last" != forget ] || { mv ../copy ../gone; exit 0; }
    [ "$last" != health ] || case "$NEW $OLD $(cat "$2.image")" in deaf*new) exit 1 ;; *' mute '*old) echo 'relay join  the link' >&2; exit 2 ;; *) exit 0 ;; esac
    case "\${NEW:-works} $(cat "$2.image")" in works* | ends* | deaf* | *old) echo '${LINK}' ;; *) echo 'no certificate for x' >&2; exit 1 ;; esac ;;
  inspect)
    [ -e "$last" ] || exit 1
    case "$3" in *.Image*) cat "$last.image" ;; *RestartCount*)
      case "$NEW $(cat "$last.image")" in falls*new) echo 5 ;; ends*new) echo >>../ends; grep -c '' ../ends ;; *) echo 0 ;; esac ;; *) cat "$last" ;; esac ;;
  image) echo 0 ;;
  stop) mv "$2.up" "$2.down"; echo last >>../data ;;
  start) ! grep -q old "$2.image" || grep -q old ../data || exit 0; echo >"$2.up" ;;
  rename) for part in '' .image .up .down; do [ ! -e "$2$part" ] || mv "$2$part" "$3$part"; done ;;
  rm) shift 2; for one; do [ -e "$one" ] && for part in '' .image .up .down; do mv "$one$part" ../gone; done; done 2>/dev/null; : ;;
  run)
    [ "$last" != back ] || { [ ! -e ../copy ] || if grep -q new ../data; then mv ../copy ../data; else mv ../copy ../gone; fi; exit 0; }
    [ -z "$AGAIN" ] || [ ! -e ../copy ] || KEEP=$AGAIN
    [ "$last" != keep ] || { [ -n "$KEEP" ] || cat ../data >../copy; echo 'what is wrong'; exit "\${KEEP:-0}"; }
    while [ $# -gt 1 ]; do
      case "$1" in --name) name=$2 ;; --env-file) sed 's/^/env /' "$2" >>"$HOME/log"; env=$(cat "$2") ;; esac
      shift
    done
    echo "$env" >"$name"; echo sha256:new >"$name.image"
    [ "$NEW" != stuck ] || { echo 'docker: port is already allocated' >&2; exit 125; }
    echo >"$name.up"; echo new >../data ;;
esac`;

/** `old`: the settings of the relay that is there. */
export const run = async (
  {
    programs = {},
    env = {},
    args = [],
    there = {},
    data = 'old',
    copy = null,
    cutAt,
  }: Machine = {},
  old?: string,
) => {
  const home = mkdtempSync(join(tmpdir(), 'relay-sh-'));
  const boxes = join(home, 'boxes');
  try {
    const bin = join(home, 'bin');
    mkdirSync(join(home, 'tmp'));
    mkdirSync(bin);
    mkdirSync(boxes);
    writeFileSync(join(home, 'data'), `${data}\n`);
    if (copy !== null) writeFileSync(join(home, 'copy'), `${copy}\n`);
    if (old !== undefined) {
      const files = { 'lol-relay': old, 'lol-relay.image': 'sha256:old', 'lol-relay.up': '' };
      for (const [name, text] of Object.entries({ ...files, ...there }))
        if (text !== null) writeFileSync(join(boxes, name), text);
    }
    // Nothing of this machine's own but the plain tools the script is written for.
    for (const tool of ['sh', 'sed', 'grep', 'head', 'tr', 'mktemp', 'mv', 'chmod']) {
      const path = Bun.which(tool);
      if (path !== null) writeFileSync(join(bin, tool), `#!/bin/sh\nexec ${path} "$@"\n`);
    }
    const stubs: Record<string, string | null> = {
      id: 'echo 0',
      uname: 'echo Linux',
      sleep: ':',
      curl: ':',
      ss: ':',
      // This machine's own IPv6 is none of a test's business.
      cat: `[ "$*" = /proc/net/if_inet6 ] && exit 1; exec ${Bun.which('cat')} "$@"`,
      // Nothing is deleted for real: what the script drops is only moved out of its way.
      rm: 'mv "$2" "$HOME/gone"',
      docker: `${CUT}${DOCKER}`,
      ...programs,
    };
    for (const [name, body] of Object.entries(stubs)) {
      if (body === null) continue;
      const note = `[ $# -eq 0 ] || echo "${name} $*" >>"$HOME/log"`;
      writeFileSync(join(bin, name), `#!/bin/sh\n${note}\n${body}\n`);
    }
    for (const name of readdirSync(bin)) chmodSync(join(bin, name), 0o755);
    writeFileSync(join(home, 'log'), '');
    const start = (more: Readonly<Record<string, string>> = {}) =>
      Bun.spawn(
        ['/bin/sh', '-c', 'echo $$ >"$HOME/pid"; exec /bin/sh "$@"', 'sh', SCRIPT, ...args],
        {
          env: { PATH: bin, HOME: home, TMPDIR: join(home, 'tmp'), ...env, ...more },
          stdin: 'ignore',
          stdout: 'pipe',
          stderr: 'pipe',
        },
      );
    if (cutAt !== undefined) {
      await start({ CUT: String(cutAt) }).exited;
      // Its files for the time it runs are of no interest: nobody was there to delete them.
      for (const file of readdirSync(join(home, 'tmp'))) rmSync(join(home, 'tmp', file));
    }
    const child = start();
    const [out, err, code] = await Promise.all([
      new Response(child.stdout).text(),
      new Response(child.stderr).text(),
      child.exited,
    ]);
    const log = (await Bun.file(join(home, 'log')).text()).trim().split('\n');
    return {
      ...{ out, err, code, log },
      left: readdirSync(join(home, 'tmp')),
      data: (await Bun.file(join(home, 'data')).text()).trim(),
      isKept: await Bun.file(join(home, 'copy')).exists(),
      /** What is there now, but for what is put away. */
      boxes: readdirSync(boxes).toSorted(),
      image: await Bun.file(join(boxes, 'lol-relay.image'))
        .text()
        .catch(() => ''),
    };
  } finally {
    rmSync(home, { recursive: true });
  }
};
