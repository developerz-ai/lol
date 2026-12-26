# Turns what probe.sh reads into JSON lines. One process for the whole life of the probe: it keeps
# the counters of the last reading, and starting an awk per reading would cost more than the reading.
# A line that starts with { is ready and goes through.
function text(s,  i) {
  gsub(/\\/, "\\\\", s)
  gsub(/"/, "\\\"", s)
  if (s ~ /[\001-\037]/) for (i = 1; i < 32; i++) gsub(sprintf("%c", i), sprintf("\\u%04x", i), s)
  return "\"" s "\""
}
# None at all is news as well: those of before a restart of the server are gone.
BEGIN { told = "-" }

# %d ends at 2^31 in an old mawk.
function whole(n) { return sprintf("%.0f", n) }

# What a lol says in the title of its terminal (src/lol/app/title.cpp), as a state; "" for a title
# that is not lol's. `lol · repo` alone is one that waits for a line.
function says(title) {
  if (title !~ /^(✓ |✗ |⏸ |[?] )?lol( · |$)/) return ""
  if (index(title, "✓") == 1) return "done"
  if (index(title, "✗") == 1) return "stopped"
  if (index(title, "?") == 1) return "asking"
  if (index(title, "⏸") == 1) {
    if (title ~ / · paused$/) return "paused"
    return title ~ / · (resumes|waiting for) / ? "parked" : "blocked"
  }
  return title ~ / · .* · / ? "working" : "idle"
}

/^\{/ { print; fflush(); next }

/^@t\t/ {
  split($0, x, "\t")
  word = says(substr($0, length(x[1] x[2]) + 3))
  # Each time: another lol may be in it by now, and begins where the last one ended.
  if (x[2] ~ /^[a-z0-9]+$/ && word != "") {
    print "{\"t\":\"says\",\"id\":\"" x[2] "\",\"says\":\"" word "\"}"
    fflush()
  }
  next
}

/^@x\t/ {
  split($0, x, "\t")
  # The folder is last: it may have a tab in its name.
  path = substr($0, length(x[1] x[2] x[3] x[4] x[5]) + 6)
  # tmux tells the second it began; its number is the rest, so that two of one second differ.
  split(x[2], at, " [$]")
  others = others (others == "" ? "" : ",") "{\"began\":" whole(at[1] * 1000 + at[2] % 1000) \
    ",\"name\":" text(x[3]) \
    ",\"path\":" text(path) ",\"cmd\":" text(x[4]) \
    ",\"says\":\"" (x[4] ~ /^(.*\/)?lol$/ ? says(x[5]) : "") "\"}"
  next
}
/^@others$/ {
  if (others != told) print "{\"t\":\"others\",\"list\":[" others "]}"
  told = others
  others = ""
  fflush()
  next
}

/^cpu / {
  idle = $5 + $6
  all = 0
  # guest time, fields 10 and 11, is in user time already
  for (i = 2; i <= 9; i++) all += $i
  next
}
/^MemTotal:/ { mem = $2 * 1024; next }
/^MemAvailable:/ { free = $2 * 1024; next }
/^SwapTotal:/ { swap = $2 * 1024; next }
/^SwapFree:/ { swapfree = $2 * 1024; next }
/^oom_kill / { oom = $2; next }
/^[0-9.]+ [0-9.]+ [0-9.]+ [0-9]+\/[0-9]+ [0-9]+$/ { load = $1 "," $2 "," $3; next }
/^[0-9.]+ [0-9.]+$/ { up = $1; next }
/^@disk / { disk = $2 * ($3 - $4 + $5); used = $2 * ($3 - $4); next }

# Interfaces that carry traffic out of the machine: a bridge or a tunnel would count it twice.
/^ *[^ :|]+:/ {
  name = $0
  sub(/^ */, "", name)
  sub(/:.*/, "", name)
  if (name ~ /^(lo|docker|br-|veth|virbr|cni|flannel|cali|tailscale|wg|tun|tap|dummy|kube|podman)/) next
  line = $0
  sub(/^[^:]*:/, "", line)
  split(line, n, " ")
  rx += n[1]
  tx += n[9]
  next
}

# A process: `42 (name) S 1 …`. The name may hold anything, also a `)`, but nothing after it does.
/^[0-9]+ \(/ {
  end = 0
  while ((k = index(substr($0, end + 1, 90 - end), ")")) > 0) end += k
  split(substr($0, end + 2), f, " ")
  if (f[22] > 0) {
    start = index($0, "(")
    names[$1] = substr($0, start + 1, end - start - 1)
    ticks[$1] = f[12] + f[13]
    rss[$1] = f[22] * page
  }
  scanned = 1
  next
}

# The five that weigh most on the machine, by their share of the CPU since the last look at the
# processes and of the memory.
function find_top(  span, k, p, best, high, score, out) {
  span = all - scanall
  if (scans++ > 0 && span > 0) {
    out = ""
    for (k = 1; k <= 5; k++) {
      best = ""
      high = 0
      for (p in ticks) {
        if (!(p in last) || p in picked) continue
        score = (ticks[p] - last[p]) / span + rss[p] / mem
        if (score > high) { high = score; best = p }
      }
      if (best == "") break
      picked[best] = 1
      out = out (k > 1 ? "," : "") "{\"pid\":" best ",\"name\":" text(names[best]) ",\"cpu\":" \
        sprintf("%.1f", 100 * (ticks[best] - last[best]) / span) ",\"mem\":" whole(rss[best]) "}"
    }
    top = out
  }
  scanall = all
  for (p in last) delete last[p]
  for (p in ticks) last[p] = ticks[p]
  for (p in ticks) delete ticks[p]
  for (p in rss) delete rss[p]
  for (p in names) delete names[p]
  for (p in picked) delete picked[p]
}

/^@end$/ {
  span = all - lastall
  secs = up - lastup
  if (scanned) find_top()
  if (seen && span > 0 && secs > 0) {
    printf "{\"t\":\"vitals\",\"cpu\":%.1f,\"load\":[%s],\"mem\":[%s,%s],\"swap\":[%s,%s]", \
      100 * (1 - (idle - lastidle) / span), load, whole(mem - free), whole(mem), \
      whole(swap - swapfree), whole(swap)
    printf ",\"disk\":[%s,%s],\"net\":[%s,%s],\"up\":%s,\"top\":[%s]}\n", whole(used), whole(disk), \
      whole(rx >= lastrx ? (rx - lastrx) / secs : 0), whole(tx >= lasttx ? (tx - lasttx) / secs : 0), \
      whole(up), top
  }
  if (seen && oom > lastoom) {
    who = ""
    look = "for c in dmesg 'sudo -n dmesg' 'journalctl -k -n 500 -o cat --no-pager'; do" \
      " l=$($c 2>/dev/null </dev/null | grep -a 'Killed process' | tail -n 1);" \
      " [ -n \"$l\" ] && echo \"$l\" && break; done"
    look | getline who
    close(look)
    # At the ceiling of its own cgroup: the server itself has memory left. Where the kernel's words
    # cannot be read nobody knows.
    capped = who == "" ? "null" : who ~ /Memory cgroup out of memory/ ? "true" : "false"
    if (match(who, /Killed process [0-9]+ \(.*\)/)) {
      who = substr(who, RSTART, RLENGTH)
      sub(/^[^(]*\(/, "", who)
      who = substr(who, 1, length(who) - 1)
    } else who = ""
    print "{\"t\":\"oom\",\"name\":" text(who) ",\"capped\":" capped "}"
  }
  fflush()
  seen = 1
  lastall = all; lastidle = idle; lastup = up; lastrx = rx; lasttx = tx; lastoom = oom
  rx = tx = scanned = 0
}
