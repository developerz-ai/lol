# The one way into a lol: docs/idea/15-contracts.md § 14, `in`.

# Somebody reads the FIFO $1. Opening one that nobody reads would wait for ever; this open fails.
read_there() { dd if=/dev/null of="$1" oflag=nonblock conv=notrunc status=none 2>/dev/null; }

# Writes the line $2 into the `in` of session directory $1 and gives up after $3 seconds. For lol the
# line is whole or it is none:
# - It begins with a line end. Whatever a writer before this one left unfinished ends there, and lol
#   refuses it; an empty line it passes over.
# - Up to 4 KiB is one write for the kernel, so a writer that is killed leaves only whole blocks of
#   that. The last one is never the line end alone: without it the line would lack nothing but its
#   end, and the next writer would send it off.
# 3: no lol reads there. 7: lol takes nothing in now, as lines wait for its prompt already.
into() (
  LC_ALL=C
  line=$2
  (((${#line} + 2) % 4096 != 1)) || line=" $line"
  flock -w "$(($3 + 5))" 8 || exit 7
  read_there "$1/in" || exit 3
  printf '\n%s\n' "$line" | timeout "$3" dd of="$1/in" bs=4096 iflag=fullblock conv=notrunc status=none 2>/dev/null 8>&-
  case ${PIPESTATUS[1]} in
  0) exit 0 ;;
  124) read_there "$1/in" && exit 7 ;;
  esac
  exit 3
) 8>"$1/.in"

