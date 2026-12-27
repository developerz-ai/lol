# What this box is: one value after the other, each with a NUL at its end, in the order of facts.ts.
say() { printf '%s\0' "$1"; }
say "$(hostname 2>/dev/null || cat /proc/sys/kernel/hostname)"
say "$(. /etc/os-release 2>/dev/null; echo "${PRETTY_NAME:-Linux}")"
say "$(uname -m)"
say "$(nproc)"
say "$(awk '/^MemTotal:/ { printf "%.0f", $2 * 1024 }' /proc/meminfo)"
say "$(stat -f -c '%S %b %f %a' "$HOME" | awk '{ printf "%.0f", $1 * ($2 - $3 + $4) }')"
say "$(awk '/^btime/ { print $2 }' /proc/stat)"
may && say yes || say no
have docker && timeout 5 docker version &>/dev/null && say yes || say no
lol=$(command -v lol) || lol=$HOME/.local/bin/lol
say "$("$lol" --version 2>/dev/null | awk '{ print $2; exit }')"
# From gh's own file: asking gh would ask GitHub, each time.
hosts=${GH_CONFIG_DIR:-${XDG_CONFIG_HOME:-$HOME/.config}/gh}/hosts.yml
say "$(awk '/^[^ ]/ { on = /^github\.com:/ } on && $1 == "user:" { print $2; exit }' "$hosts" 2>/dev/null)"
# The processor: its name, how many real cores, how many threads they have together, and the most it
# runs at, in MHz. Where the kernel does not tell the most, as in a virtual machine, what it runs at
# now. All of the machine, also when this user may use only a part of it, which nproc has said above.
about=$(LC_ALL=C lscpu 2>/dev/null)
of() { awk -F ': *' -v name="$1" '{ sub(/^ */, "") } $1 == name { print $2; exit }' <<<"$about"; }
say "$(of 'Model name')"
threads=$(lscpu -p=SOCKET,CORE 2>/dev/null | grep -v '^#')
say "$(sort -u <<<"$threads" | grep -c .)"
say "$(grep -c . <<<"$threads")"
mhz=$(of 'CPU max MHz')
say "${mhz:-$(awk -F ': *' '/^cpu MHz/ && $2 > most { most = $2 } END { print most }' /proc/cpuinfo)}"
