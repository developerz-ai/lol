# Makes, moves and deletes for the page: make <file or dir> <path>, move <from> <to>, or
# delete <file or dir> <path> [when it was last written, in milliseconds].
# 3: not there. 4: not allowed. 12: that name is taken. 13: it will not, and says a word for why.
# 14: a file has the name of a folder on the way. 15: some of it is still there. 17: it is not what was
# asked about, and a word for that.
export LC_ALL=C # the relay reads what went wrong

no() { printf %s "$1" && exit 13; }
is() { [[ -e $1 || -L $1 ]]; }

# The folder $1 is a repository, or one without a folder to work in, as they are pushed to.
repo() { is "$1/.git" || { is "$1/HEAD" && [[ -d $1/objects && -d $1/refs ]]; }; }

# Where $1 is without a link on the way, in `at`; what it is itself may be one. Goes to its folder, or
# to the first one above that is there.
real() {
  local dir=${1%/*} rest=/${1##*/}
  until [[ -d $dir/ ]]; do
    ! is "$dir" || return 1
    rest=/${dir##*/}$rest dir=${dir%/*}
  done
  cd -P -- "$dir/" 2>/dev/null || exit 4
  at=${PWD%/}$rest
}

# Ends here when $1 is more than a person means who points at one thing in a tree.
one() {
  local home each
  home=$(cd -P -- "$HOME" && pwd)
  [[ $1 != / && $home/ != "$1"/* ]] || no home
  [[ $1/ != */.git/* ]] || no git
  if [[ -d $1 ]]; then
    for each in "${home%/}/workspace" "$(cd -P -- "$HOME/workspace" 2>/dev/null && pwd)"; do
      [[ -z $each || ($1 != "$each" && ${1%/*} != "$each") ]] || no workspace
    done
  fi
  while read -r _ _ _ _ each _; do
    printf -v each %b "$each" # a space in it is written \040
    [[ $each/ != "$1"/* ]] || no mount
  done </proc/self/mountinfo
  # Of a link to a folder only the link goes.
  [[ -d $1 && ! -L $1 ]] || return 0
  ! repo "$1" || no repo
}

case $1 in
  make)
    real "$3" || exit 14
    ! is "$at" || exit 12
    mkdir -p -- "${at%/*}/" || exit 1
    # Both fail when somebody was faster.
    if [[ $2 == dir ]]; then
      mkdir -- "$at"
    else
      set -C
      : >"$at"
    fi || { ! is "$at" || exit 12 && exit 1; }
    ;;
  move)
    real "$2" && is "$at" || exit 3
    from=$at
    one "$from"
    real "$3" || exit 14
    ! is "$at" || exit 12
    [[ $at/ != "$from"/* ]] || no itself
    [[ $at/ != */.git/* ]] || no git
    # From one disk to another it is a copy and a delete, which can end in the middle.
    [[ $(stat -c %d -- "$from") == "$(stat -c %d .)" ]] || no disk
    mkdir -p -- "${at%/*}/" || exit 1
    was=$(stat -c %i -- "$from")
    mv -nT -- "$from" "$at"
    # Not every mv says that it left it where it was.
    if [[ $(stat -c %i -- "$at" 2>/dev/null) != "$was" ]]; then ! is "$at" || exit 12 && exit 1; fi
    ;;
  delete)
    real "$3" && is "$at" || exit 3
    one "$at"
    # As the tree has it: a link is what it leads to, and one that leads nowhere is a file.
    if [[ -d $at ]]; then kind='dir'; else kind='file'; fi
    [[ $kind == "$2" ]] || { printf kind && exit 17; }
    if [[ ${4-} ]]; then
      now=$(stat -c %.3Y -- "$at" 2>/dev/null)
      [[ $now == *.* && $((10#${now/./})) == "$4" ]] || { printf seen && exit 17; }
    fi
    if [[ $kind == dir && ! -L $at ]]; then
      # A worktree has a file of that name, and work in it that is nowhere else.
      while IFS= read -rd '' each; do
        [[ $each ]] || { echo 'It takes too long to see what is in it.' >&2 && exit 1; }
        ! repo "${each%/*}" || no holds
      done < <(
        timeout 30 find "$at" -xdev -mindepth 1 \( -name .git -o -name HEAD \) -print0 2>/dev/null
        (($? != 124)) || printf '\0'
      )
      rm -rf --one-file-system -- "$at" || { ! is "$at" || exit 15 && exit 1; }
    else
      rm -f -- "$at" || exit 1
    fi
    ;;
esac
