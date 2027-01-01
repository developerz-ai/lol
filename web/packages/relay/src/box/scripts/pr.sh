# The pull request of the branch $2, as gh tells it in the folder $1. 17: another branch is checked out
# there by now, and the word for that.
cd -- "$1" 2>/dev/null || exit 3
is_out() { [[ $(git symbolic-ref -q --short HEAD 2>/dev/null) == "$1" ]] || { printf branch && exit 17; }; }
is_out "$2"
# It asks nobody here, and no news of itself: what it says is read by a program.
said=$(GH_PROMPT_DISABLED=1 GH_NO_UPDATE_NOTIFIER=1 NO_COLOR=1 timeout 10 gh pr view \
  --json number,title,url,state,isDraft,statusCheckRollup </dev/null 2>/dev/null)
code=$?
# gh goes by what is checked out while it runs, also when it says that there is none.
is_out "$2"
((code == 0)) || exit 1
printf %s "$said"
