#!/usr/bin/env bash
# A lol for the tests: it keeps the link (docs/idea/15-contracts.md § 14) and does nothing else.
# What it is told, it does: `/goal …` works, `ask …` asks, `finish` is done, `die` is a kill -9,
# `hold` reads nothing more until there is a file `lol-go`, `/exit` leaves. `lol_fake_fails` in its home: it cannot begin;
# `lol-slow`: it is not up before that is gone.
d=$LOL_LINK
args="$*"
case $1 in
--version) echo "lol $(cat "$HOME/lol-version" 2>/dev/null || echo 9.9.9)"; exit ;;
update) [[ -e $HOME/lol-new ]] && mv "$HOME/lol-new" "$HOME/lol-version"; exit ;;
esac
event() { printf '%s\n' "$1" >>"$d/events.jsonl"; }
state() {
  session=$(cat "$HOME/lol-session" 2>/dev/null || echo 83)
  printf '{"v":1,"lol":"9.9.9","pid":%s,"session":"%s","model":"%s","state":"%s","goal":"%s","started_at":1766650000,"changed_at":%s,"elapsed_s":300,"eta_s":%s,"eta_range_s":null,"progress":[1,4],"prs":[],"tokens":5,"cost_usd":0.5%s}\n' \
    $$ "$session" fake/one "$1" "$goal" "$((++changed))" "$2" "${3:-}" >"$d/state.new"
  echo "$changed" >"$HOME/lol-clock"
  mv "$d/state.new" "$d/state.json"
  event "{\"at\":$changed,\"t\":\"state\",\"state\":\"$1\"}"
}
[[ -n $d ]] || { echo "no link"; exit 2; }
goal=''
# The clock goes on where the lol before this one left it, so each change is later than the last.
changed=$(cat "$HOME/lol-clock" 2>/dev/null || date +%s)
printf '%s\n' "$args" >>"$HOME/lol-args"
event '{"at":1,"t":"hello","v":1,"lol":"9.9.9","cwd":"/"}'
if [[ -e $HOME/lol_fake_fails ]]; then
  event '{"at":2,"t":"notice","text":"no provider: run `lol init`"}'
  event '{"at":3,"t":"bye"}'
  exit 2
fi
until [[ ! -e $HOME/lol-slow ]]; do sleep 0.02; done
mkfifo -m 600 "$d/in"
exec 7<>"$d/in"
echo "fake lol is up, PATH has ${EXTRA_FROM_PROFILE:-nothing extra}"
if [[ $args == --resume* ]]; then goal='gone on' state working 600; else state idle null; fi
while IFS= read -r line <&7; do
  # As lol does: an empty line is nothing, one that is not whole is told and passed over.
  [[ $line ]] || continue
  if [[ $line != *'}' ]]; then
    printf 'refused %s\n' "${line:0:40}" >>"$HOME/lol-heard"
    continue
  fi
  printf '%s\n' "$line" >>"$HOME/lol-heard"
  event "{\"at\":$((++changed)),\"t\":\"say\",${line#*,}"
  case $line in
  *'"/exit"'*) event '{"at":9,"t":"bye"}'; exit 0 ;;
  *'"/goal'*) goal=working state working 900 ;;
  *'"ask'*) goal=asking state asking null ',"ask":{"questions":[{"q":"Which?","options":["this","that"]}],"until":null}' ;;
  *'"finish"'*) state 'done' null ;;
  *'"hold"'*) until [[ -e $HOME/lol-go ]]; do sleep 0.02; done ;;
  *'"die"'*) kill -9 $$ ;;
  esac
done
