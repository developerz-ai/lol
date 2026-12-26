# The folders one can work in, each with a NUL at the end: `<unix time> <branch>\t<path>`. Those are
# ~/workspace/<org>/<repo>, any git repo right in ~/workspace or in the home, and where a session is,
# or was in the last week.
shopt -s nullglob
declare -A done_=()

show() { # path
  local dir=$1 git=$1/.git head='' branch='' f
  [[ -d $dir && -z ${done_[$dir]-} ]] || return
  done_[$dir]=1
  # A worktree has a file there that names its directory.
  if [[ -f $git ]]; then
    read -r _ git <"$git"
    [[ $git == /* ]] || git=$dir/$git
  fi
  [[ -r $git/HEAD ]] && read -r head <"$git/HEAD"
  [[ $head == 'ref: refs/heads/'* ]] && branch=${head#ref: refs/heads/}
  # Used last: when git last wrote something there, a session began, or the folder itself changed.
  for f in "$dir" ${used[$dir]:+"${used[$dir]}"} "$git/index" "$git/HEAD" "$git/FETCH_HEAD" "$git/logs/HEAD"; do
    [[ -e $f ]] && times+=("$f")
  done
  dirs+=("$dir") branches+=("$branch") counts+=("${#times[@]}")
}

times=() dirs=() branches=() counts=()
# The folder of each session, closed ones too, and the file that says when it began. The name of a
# session rises with time, so the last one counts.
declare -A used=()
for d in "$web"/*/dir; do IFS= read -r -d '' dir <"$d"; used[${dir%$'\n'}]=$d; done
for d in "$HOME"/workspace/*/*/; do show "${d%/}"; done
for d in "$HOME"/workspace/*/.git "$HOME"/*/.git; do show "${d%/.git}"; done
for d in "${!used[@]}"; do show "$d"; done
((${#dirs[@]})) || exit 0

# One stat for all of them: a box can have hundreds of repos.
mapfile -t at < <(stat -L -c %Y "${times[@]}")
i=0
for n in "${!dirs[@]}"; do
  last=0
  for (( ; i < counts[n]; i++)); do ((at[i] > last)) && last=${at[i]}; done
  printf '%s %s\t%s\0' "$last" "${branches[n]}" "${dirs[n]}"
done
