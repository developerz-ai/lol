# In a terminal: signs gh in with a code to type on GitHub's page. gh prints it and then waits.
export GH_BROWSER=true BROWSER=true GH_NO_UPDATE_NOTIFIER=1 NO_COLOR=1 PATH=$PATH:$HOME/.local/bin
unset GH_PROMPT_DISABLED
exec gh auth login --hostname github.com --git-protocol https --web --scopes workflow
