#!/bin/sh
# A long check with a grandchild: only a whole-group kill stops it.
echo "long: running"
sleep 100001 &
wait
