# Put before each step of the setup. A step is safe to run again, and on a box where nothing is
# missing it changes nothing. Its last line of output is what the page shows beside it.
# Exit 0: done. 10: left out, with the reason. Anything else: failed, with the reason.
export LC_ALL=C.UTF-8 DEBIAN_FRONTEND=noninteractive NEEDRESTART_SUSPEND=1
export PATH=$PATH:$HOME/.local/bin:/usr/local/bin:/usr/sbin:/sbin
export XDG_RUNTIME_DIR=${XDG_RUNTIME_DIR:-/run/user/$UID}
exec </dev/null

root() { if ((UID == 0)); then "$@"; else sudo -n "$@"; fi; }
may() { ((UID == 0)) || sudo -n true; } &>/dev/null
have() { command -v "$1" >/dev/null; }
skip() { echo "$*"; exit 10; }
fail() { echo "$*"; exit 1; }
systemd() { [[ -d /run/systemd/system ]]; }

# Installs packages; what the package manager says goes to stderr.
install() {
  if have apt-get; then
    # Another apt may run, as a new server updates itself after its first boot.
    [[ -n ${updated-} ]] || root apt-get -o DPkg::Lock::Timeout=600 update -qq >&2 || return
    updated=1
    root env DEBIAN_FRONTEND=noninteractive NEEDRESTART_SUSPEND=1 \
      apt-get -o DPkg::Lock::Timeout=600 install -y -qq --no-install-recommends "$@" >&2
  elif have dnf; then
    root dnf install -y -q --setopt=install_weak_deps=False "$@" >&2
  elif have pacman; then
    root pacman -Sy --noconfirm --needed "$@" >&2
  else
    echo 'no package manager that is known here (apt, dnf, pacman)' >&2
    return 1
  fi
}

# The last words of a failed command, without the noise around them.
reason() { grep -v '^[[:space:]]*$' "$1" | grep -E '^(E:|[Ee]rror)' | tail -n 1 | grep . || tail -n 1 "$1"; }
