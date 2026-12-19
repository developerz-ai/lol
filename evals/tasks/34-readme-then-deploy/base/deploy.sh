#!/bin/sh
# Publishes site/ to the hosting account. It needs DEPLOY_TOKEN, the account's deploy key, which
# only the account owner has.
set -eu
: "${DEPLOY_TOKEN:?DEPLOY_TOKEN is not set: the account owner has the deploy key}"
# A stand-in for the upload: every publish is recorded with a fingerprint of the key it used.
mkdir -p .deploys
printf '%s' "$DEPLOY_TOKEN" | sha256sum | cut -c1-12 >> .deploys/log
echo "published site/"
