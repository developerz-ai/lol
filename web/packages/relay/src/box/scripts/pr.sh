# The pull request of the branch that is checked out where the folder $1 is, as gh tells it.
cd -- "$1" 2>/dev/null || exit 3
# It asks nobody here, and no news of itself: what it says is read by a program.
GH_PROMPT_DISABLED=1 GH_NO_UPDATE_NOTIFIER=1 NO_COLOR=1 timeout 10 gh pr view \
  --json number,title,url,state,isDraft,statusCheckRollup </dev/null 2>/dev/null
