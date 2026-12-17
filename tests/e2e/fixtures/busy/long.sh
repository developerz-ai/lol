#!/bin/sh
# A long check with a grandchild: only a whole-group kill stops it.
echo "long: running"
sleep 100001 &
# Deterministic readiness for the e2e test: the process table is not a signal (the kernel may
# not have scheduled the child yet). The marker is written once the child exists. One file per
# invocation, so four runs produce four markers.
if [ -n "${E2E_READY_DIR:-}" ]; then
  : > "$E2E_READY_DIR/long.$$"
fi
wait
