# A part of a file as it is, for the page: <path> <at> <length> <stamp or nothing>. A line with its
# size and its stamp, then the bytes in base64: fewer at its end. 3: not there. 4: not allowed.
# 11: it is not the file the stamp was given for, or it became another one while it was read.
[[ -f $1 ]] || exit 3
# Opened once, so all of this is about one file, whatever takes its name meanwhile.
{ exec 3<"$1"; } 2>/dev/null || exit 4
# The last number is of its last change, which nobody can put back as `touch` does the one before.
now() { stat -Lc '%s %d-%i-%.9Y-%.9Z' /dev/fd/3; }

was=$(now) || exit 1
[[ -z $4 || ${was#* } == "$4" ]] || exit 11
printf '%s\n' "$was"
(($3 == 0)) && exit 0
# A file is not read up to there: `tail` goes to the place.
tail -c "+$(($2 + 1))" <&3 | head -c "$3" | base64 -w0
[[ $(now) == "$was" ]] || exit 11
