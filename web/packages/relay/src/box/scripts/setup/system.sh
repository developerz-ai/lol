# The programs lol and the relay use, where they are missing.
packages=() names=()
need() { # program, its package
  have "$1" && return
  names+=("$1")
  packages+=("${2:-$1}")
}
need tmux
need git
need curl
need rg ripgrep
need gzip
need openssl
need flock util-linux
need ps "$(have pacman && echo procps-ng || echo procps)"
[[ -e /etc/ssl/certs/ca-certificates.crt || -d /etc/pki/tls/certs || -e /etc/ssl/cert.pem ]] ||
  { names+=(certificates); packages+=(ca-certificates); }
# Without it a user has no systemd of their own on a small Debian, and a session no cgroup.
if systemd && have apt-get && [[ ! -S $XDG_RUNTIME_DIR/bus ]] && ! dpkg -s dbus-user-session &>/dev/null; then
  packages+=(dbus-user-session) names+=(dbus-user-session)
fi
gh=no
have gh || { gh=yes; names+=(gh); }

log=$(mktemp)
trap 'rm -f "$log"' EXIT
if ((${#names[@]})); then
  if ! may; then
    how="sudo apt-get install -y ${packages[*]}"
    have apt-get || how="install ${packages[*]}"
    skip "Missing: ${names[*]}. That needs sudo without a password. By hand: $how$([[ $gh == yes ]] && echo ' gh')"
  fi
  if ((${#packages[@]})); then
    install "${packages[@]}" 2>"$log" || fail "Could not install ${packages[*]}: $(reason "$log")"
  fi
fi

# gh from its own repository where the one of the system is missing or too old to hand on its token.
if [[ $gh == yes ]]; then
  if have apt-get; then
    apt-cache show gh &>/dev/null || root apt-get update -qq &>/dev/null
    version=$(apt-cache policy gh 2>/dev/null | awk '/Candidate:/ { print $2 }')
    if ! dpkg --compare-versions "${version:-0}" ge 2.20 2>/dev/null; then
      keyring=/usr/share/keyrings/githubcli-archive-keyring.gpg
      curl -fsSL --retry 3 https://cli.github.com/packages/githubcli-archive-keyring.gpg |
        root tee "$keyring" >/dev/null && root chmod go+r "$keyring" &&
        echo "deb [arch=$(dpkg --print-architecture) signed-by=$keyring] https://cli.github.com/packages stable main" |
        root tee /etc/apt/sources.list.d/github-cli.list >/dev/null
      updated=
    fi
    install gh 2>"$log" || gh=failed
  else
    install "$(have pacman && echo github-cli || echo gh)" 2>"$log" || gh=failed
  fi
fi

# What the user started goes on when they sign out, and a session starts without them.
if systemd && have loginctl && [[ $(loginctl show-user "$USER" -p Linger --value 2>/dev/null) != yes ]]; then
  may && root loginctl enable-linger "$USER" &>/dev/null
  systemctl --user start dbus.socket &>/dev/null
fi

[[ $gh != failed ]] || fail "Everything but gh: $(reason "$log")"
if ((${#names[@]})); then echo "Installed ${names[*]}"; else echo 'Nothing was missing'; fi
