#!/usr/bin/env bash
# Makes a red or missing nightly reach someone: an open issue, commented on while it stays open.
# Run by ci.yml's `nightly` job on main:
#   EVENT=schedule|workflow_dispatch RESULT=<the check job's result>: red → the issue
#   EVENT=push: no scheduled run, or none for 36 h (GitHub drops a cron slot now and then) → the issue
# Env: GITHUB_REPOSITORY, RUN_URL (this run), GH_TOKEN; NOW (epoch seconds) for tests.
# Exit codes: 0 done (filed or nothing to file) · 64 an unknown EVENT · other: gh failed
set -euo pipefail
repo=${GITHUB_REPOSITORY:?}
title="CI: the nightly full gate is red or missing"
now=${NOW:-$(date +%s)}

file_issue() {
  local open
  open=$(gh issue list -R "$repo" --state open --search "\"$title\" in:title" \
    --json number,title --jq "map(select(.title == \"$title\"))[0].number // empty")
  if [[ -n $open ]]; then
    gh issue comment "$open" -R "$repo" --body "$1"
  else
    gh issue create -R "$repo" --title "$title" --body "$1"
  fi
}

case ${EVENT:-} in
  schedule | workflow_dispatch)
    [[ ${RESULT:-} == success ]] && exit 0
    file_issue "The nightly ended ${RESULT:-without a result}: ${RUN_URL:?}. \`bin/ci-failures --run ${RUN_URL##*/}\` names the causes, and the command that reproduces each."
    ;;
  push)
    last=$(gh run list -R "$repo" --workflow ci.yml --event schedule --limit 1 \
      --json createdAt,conclusion,url --jq '.[0] // empty | "\(.createdAt) \(.conclusion) \(.url)"')
    if [[ -z $last ]]; then
      file_issue "There is no nightly run of ci.yml at all; seen from ${RUN_URL:?}. Start one: \`gh workflow run ci.yml\`."
      exit 0
    fi
    read -r at conclusion url <<<"$last"
    # A red one filed its own issue when it ended; an old one is missing its successors.
    if ((now - $(date -d "$at" +%s) > 36 * 3600)); then
      file_issue "The nightly last ran $at ($conclusion, $url): GitHub skipped every slot since. Start one: \`gh workflow run ci.yml\`."
    fi
    ;;
  *)
    echo "nightly-watch: EVENT must be schedule, workflow_dispatch or push, not '${EVENT:-}'" >&2
    exit 64
    ;;
esac
