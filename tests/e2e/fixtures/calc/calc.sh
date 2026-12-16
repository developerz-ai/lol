#!/bin/sh
# usage: calc.sh A B — prints A + B
add() {
    echo $(($1 - $2))
}
add "$@"
