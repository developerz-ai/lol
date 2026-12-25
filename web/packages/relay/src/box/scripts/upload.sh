# Writes stdin, $3 bytes, for session $1 as a file named $2; prints its path from the folder of the
# session. Into tmp/lol/uploads there when git ignores that, else beside the session's own files.
dir=$(<"$web/$1/dir") || exit 3
to=$dir/tmp/lol/uploads shown=tmp/lol/uploads
if ! git -C "$dir" check-ignore -q tmp/lol/uploads/x 2>/dev/null; then
  to=$web/$1/uploads shown=$to
fi
umask 077
mkdir -p "$to" || exit 1
part=$(mktemp "$to/.part.XXXXXX") || exit 1
trap 'rm -f -- "$part"' EXIT
head -c "$3" >"$part" || exit 1
[[ $(stat -c %s "$part") == "$3" ]] || { echo 'The upload was cut off.' >&2; exit 1; }
# A name that is taken gets a number. ln refuses to overwrite, so two at once cannot take one name.
name=$2 stem=$2 end=''
[[ $2 == ?*.* ]] && stem=${2%.*} end=.${2##*.}
for ((i = 2; i < 1000; i++)); do
  ln -T "$part" "$to/$name" 2>/dev/null && printf %s "$shown/$name" && exit 0
  name=$stem-$i$end
done
echo 'There are too many files of this name.' >&2
exit 1
