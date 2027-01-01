# In what country the server stands, as Cloudflare sees it: prints what that says, or nothing. It is the
# server that asks, and all it sends is the question. Ended after six seconds, whatever hangs.
url=https://www.cloudflare.com/cdn-cgi/trace
if command -v curl >/dev/null; then
  ask=(curl -fsS -m 5 "$url")
elif command -v wget >/dev/null; then
  ask=(wget -qO- -T 5 -t 1 "$url")
else
  exit 0
fi
timeout -k 1 6 "${ask[@]}" 2>/dev/null </dev/null | head -c 4096
