#!/bin/sh
# A dev server that never exits on its own and starts a grandchild, like `npm run dev`.
echo "devserver: listening"
sleep 100000 &
# Same readiness marker as long.sh: this is the signal the e2e test waits for.
if [ -n "${E2E_READY_DIR:-}" ]; then
  : > "$E2E_READY_DIR/devserver.$$"
fi
wait
