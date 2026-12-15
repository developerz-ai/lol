#!/bin/sh
# A dev server that never exits on its own and starts a grandchild, like `npm run dev`.
echo "devserver: listening"
sleep 100000 &
wait
