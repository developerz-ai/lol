# What git knows, for the page: changed <dir> <most parts> <bytes of a file> <bytes of all>,
# before <path> <most>, or restore <path> <gone, text or time> <its stamp, or when it was written>.
# 3: the last commit has no such file. 4: not allowed. 6: too large. 14: a file has the name of a folder
# it is in. 17: it is not what was seen, and a word for that.
# An agent may be at work there: git writes nothing for a look, not even its index. And it speaks
# English, whatever the language of the server: the relay reads what went wrong.
export GIT_OPTIONAL_LOCKS=0 LC_ALL=C

# What `git $3…` says, up to $1 parts that each end in a NUL, in `said`. It fails when git did, or was
# not done in $2 seconds.
ask() {
  local most=$1 time=$2 end
  shift 2
  mapfile -d '' -t said < <(
    timeout "$time" git "$@" 2>/dev/null | head -zn "$most"
    printf %s "${PIPESTATUS[0]}"
  )
  end=${said[-1]}
  unset 'said[-1]'
  # 141: it had more to say than anybody listens to.
  [[ $end == 0 || $end == 141 ]]
}

parts() { (($# == 0)) || printf '%s\0' "$@"; }
# Its size, when it was last written, its kind and its name, for each that is there.
stats() { parts "$@" | xargs -0r stat --printf '%s %.3Y %A %n\0' -- 2>/dev/null; }

# The file that is meant by $1, in `path`: of a link the page shows what it leads to.
meant() {
  path=$1
  [[ ! -L $path || ! -f $path ]] || IFS= read -rd '' path < <(realpath -ez -- "$path" 2>/dev/null)
}

# Goes to the root of the repository that the file $1 is in, and has its name from there in `name`. Its
# folder may be gone: then the first one above it that is there tells. `taken`: it is no folder now.
place() {
  local dir=${1%/*} rest=${1##*/} top
  taken=
  until [[ -d $dir/ ]]; do
    [[ ! -e $dir && ! -L $dir ]] || taken=1
    rest=${dir##*/}/$rest dir=${dir%/*}
  done
  cd -P -- "$dir/" 2>/dev/null || exit 4
  name=$(git rev-parse --show-prefix 2>/dev/null)$rest
  top=$(git rev-parse --show-toplevel 2>/dev/null) && cd -- "$top" || return
}

# What the last commit has by the name `name`, in `blob`: a file, or where a link leads.
has() {
  blob=$(git rev-parse -q --verify "HEAD:$name" 2>/dev/null) &&
    [[ $(git cat-file -t "$blob" 2>/dev/null) == blob ]]
}

not() { printf %s "$1" && exit 17; }

# git's own list has a text of `name`, or rights, that are neither the last commit's nor the folder's.
apart() {
  # `<mode> <blob> <stage>\t<name>`: nothing where it is gone from the list as well.
  local listed
  listed=$(git --literal-pathspecs ls-files -s -- "$name")
  [[ $listed && $listed != "$mode $blob 0"$'\t'* ]] || return 1
  [[ -e $name || -L $name ]] || return 0
  # Where two branches meet, each of its texts is in a commit.
  [[ $listed == *' 0'$'\t'* ]] && ! git --literal-pathspecs diff --quiet --no-ext-diff -- "$name"
}

# Begins git's next list as git does: beside the one of now, by the name that keeps every other git from
# writing one until `anew` puts it in its place, or this script ends. Fails while another git has it.
hold() {
  list=$(realpath -m -- "$(git rev-parse --git-path index)") || exit 1
  (set -C && : >"$list.lock") || exit 1
  trap 'rm -f -- "$list.lock"' EXIT
  if [[ -e $list ]]; then
    # With its time: by that git knows which files were written so late that their own time says nothing.
    cp -p -- "$list" "$list.lock" || exit 1
  else
    # Who has taken a broken one away has none: to git that is one with nothing in it.
    GIT_INDEX_FILE=$list.lock git read-tree --empty || exit 1
  fi
}

# Writes `name` as the last commit has it, where nothing is, and has it in the list again: both or
# neither. Over what is there by then `git restore` would write; this does not.
anew() {
  local why
  # The size is noted anew by that as well: one of another size is another file to git, even when only
  # the ends of its lines are.
  if why=$(export GIT_INDEX_FILE=$list.lock &&
    git update-index --add --cacheinfo "$mode,$blob,$name" 2>&1 && git checkout-index -- "$name" 2>&1); then
    # From the moment it has its place the lock can be another git's: then it is not ours to take away,
    # whatever ends this script.
    trap '' HUP INT PIPE TERM
    mv -f -- "$list.lock" "$list" && trap - EXIT && return
  fi
  [[ $why == *index.lock* || ($why != *' already exists, no checkout'* && $why != *': File exists'*) ]] ||
    not seen
  printf '%s\n' "$why" >&2 && exit 1
}

case $1 in
  changed)
    root=$(git -C "$2" rev-parse --show-toplevel 2>/dev/null) && cd -- "$root" || exit 0
    ask "$3" 10 -c status.renames=true -c status.aheadBehind=true \
      status --porcelain=v2 --branch -z -uall ||
      { echo 'git could not say what has changed there.' >&2 && exit 1; }
    parts "$root" "${said[@]}" ''
    old=() was=() new=()
    for ((i = 0; i < ${#said[@]}; i++)); do
      each=${said[i]}
      case $each in
        '? '*/) ;; # a repository in the repository, which git does not look into
        '? '*) new+=("./${each:2}") ;;
        '1 '*) old+=("./${each#* * * * * * * * }") ;;
        '2 '*) old+=("./${each#* * * * * * * * * }") was+=("./${said[++i]-}") ;; # its old name comes next
        'u '*) old+=("./${each#* * * * * * * * * * }") ;;
      esac
    done
    stats "${old[@]}" "${was[@]}"
    mapfile -d '' -t new < <(stats "${new[@]}")
    parts "${new[@]}" ''
    # How many lines is nice to know, and never worth the wait: without them the names are told.
    ((${#old[@]})) && ask "$3" 3 --literal-pathspecs diff --numstat -z -M --no-ext-diff HEAD -- \
      "${old[@]}" "${was[@]}" && parts "${said[@]}"
    parts ''
    # git does not count what it does not have. A link is not followed: it can lead to anything.
    count=() all=0
    for each in "${new[@]}"; do
      name=${each#* * * }
      [[ -L $name ]] || ((${each%% *} > $4 || (all += ${each%% *}) > $5)) || count+=("$name")
    done
    parts "${count[@]}" | timeout 2 xargs -0r grep -cHIZ '' -- 2>/dev/null
    exit 0
    ;;
  before)
    meant "$2"
    place "$path" && has || exit 0
    (($(git cat-file -s "$blob") <= $3)) || exit 6
    echo
    # As a checkout would write it, with the ends of lines that .gitattributes asks for: else each line
    # of such a file would be another one. Where that needs a program that is not there, as it is kept.
    text=$(GIT_LFS_SKIP_SMUDGE=1 timeout 10 git cat-file --filters "HEAD:$name" 2>/dev/null | base64 -w0; exit "${PIPESTATUS[0]}") ||
      text=$(git cat-file blob "$blob" | base64 -w0)
    printf %s "$text"
    ;;
  restore)
    path=$2
    [[ $3 != text ]] || meant "$2"
    place "$path" && has || exit 3
    # git would take what has its place out of the way, and say nothing: only what was seen may go.
    [[ -z $taken ]] || exit 14
    case $3 in
      gone) [[ ! -e $name && ! -L $name ]] || not seen ;;
      text)
        now=$([[ -f $name ]] && sha256sum <"$name")
        [[ ${now%% *} == "$4" ]] || not seen
        ;;
      time)
        now=$([[ ! -d $name || -L $name ]] && stat -c %.3Y -- "./$name" 2>/dev/null)
        [[ $now == *.* ]] || not seen
        ((10#${now/./} == $4)) || not seen
        ;;
      *) exit 1 ;;
    esac
    read -r mode _ <<<"$(git --literal-pathspecs ls-tree HEAD -- "$name")" # and `blob <blob>\t<name>`
    [[ $3 != gone ]] || hold # before it is asked what is staged: that stays so then
    [[ $5 ]] || ! apart || not staged
    if [[ $3 == gone ]]; then
      anew
    else
      git --literal-pathspecs restore --source=HEAD --staged --worktree -- "$name" || exit 1
    fi
    ;;
esac
