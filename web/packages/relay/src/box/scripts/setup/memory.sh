# Swap where there is none, and earlyoom, which ends the biggest eater before the server stands still.
systemd-detect-virt -cq 2>/dev/null && skip 'This is a container: its host looks after the memory'
[[ -e /.dockerenv || -e /run/.containerenv ]] && skip 'This is a container: its host looks after the memory'
swap=$(awk '/^SwapTotal:/ { print $2 }' /proc/meminfo)
need_swap=no need_early=no
((swap > 0)) || need_swap=yes
systemd && ! have earlyoom && need_early=yes
[[ $need_swap$need_early == nono ]] && { echo 'Swap and earlyoom are there'; exit 0; }
may || skip "No $([[ $need_swap == yes ]] && echo swap || echo earlyoom) here, and that needs sudo without a password"

said=()
if [[ $need_swap == yes ]]; then
  ram=$(awk '/^MemTotal:/ { print int($2 / 1024) }' /proc/meminfo)
  free=$(stat -f -c '%a %S' / | awk '{ printf "%.0f", $1 * $2 / 1048576 }')
  # As much as there is memory, from 2 to 8 GB, but never more than a fifth of what is free.
  size=$((ram < 2048 ? 2048 : ram > 8192 ? 8192 : ram))
  ((size > free / 5)) && size=$((free / 5))
  kind=$(stat -f -c %T /)
  if [[ -e /swapfile ]]; then
    said+=('there is a /swapfile that is not in use, so no swap was made')
  elif [[ ! $kind =~ ^(ext|xfs) ]]; then
    said+=("no swap: a swap file on $kind needs a person")
  elif ((size < 1024)); then
    said+=('no swap: the disk has too little room')
  else
    ok=no
    root fallocate -l "${size}M" /swapfile && root chmod 600 /swapfile && root mkswap -q /swapfile &&
      root swapon /swapfile && ok=yes
    if [[ $ok == yes ]]; then
      grep -q '^/swapfile[[:space:]]' /etc/fstab ||
        echo '/swapfile none swap sw 0 0' | root tee -a /etc/fstab >/dev/null
      said+=("$(((size + 512) / 1024)) GB of swap")
    else
      root rm -f /swapfile
      said+=('no swap: this server does not allow it')
    fi
  fi
fi
if [[ $need_early == yes ]]; then
  log=$(mktemp)
  if install earlyoom 2>"$log"; then
    # The names are what the kernel calls them. What others need to get in is the last to go.
    printf '%s\n' "EARLYOOM_ARGS=\"-r 3600 --avoid '^(sshd.*|tmux.*|systemd.*|dockerd|containerd|lol)\$' --prefer '^(node|bun|chrome.*|cc1plus|rustc)\$'\"" |
      root tee /etc/default/earlyoom >/dev/null
    root systemctl enable --now earlyoom &>/dev/null && root systemctl restart earlyoom &>/dev/null
    said+=(earlyoom)
  else
    said+=("no earlyoom: $(reason "$log")")
  fi
  rm -f "$log"
fi
out=$(printf '%s, ' "${said[@]}")
out=${out%, }
echo "${out^}"
