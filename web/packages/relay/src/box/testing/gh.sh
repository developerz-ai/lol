#!/usr/bin/env bash
# A gh for the tests. Signed in is who has a line in ~/gh-token. The code of a sign-in counts as
# typed when ~/gh-typed is there; ~/gh-refuses: GitHub takes no token.
case "$1 $2" in
'auth token') [[ -s $HOME/gh-token ]] && cat "$HOME/gh-token" ;;
'auth setup-git') echo setup-git >>"$HOME/gh-did" ;;
'api user') printf '42\tocto\tOcto Cat\n' ;;
'auth login')
  conf=$HOME/.config
  mkdir -p "$conf/gh"
  if [[ $* == *--with-token* ]]; then
    [[ -e $HOME/gh-refuses ]] && exit 1
    cat >"$HOME/gh-token"
  else
    printf '? Authenticate Git with your GitHub credentials? (Y/n) '
    read -r _
    printf '\n\e[0;33m!\e[0m First copy your one-time code: \e[0;1;39mAB12-CD34\e[0m\n'
    printf 'Press Enter to open https://github.com/login/device in your browser... '
    read -r _
    until [[ -e $HOME/gh-typed ]]; do sleep 0.02; done
    [[ $(cat "$HOME/gh-typed") == yes ]] || exit 1
    echo by-code >"$HOME/gh-token"
  fi
  printf 'github.com:\n    user: octo\n    git_protocol: https\n' >"$conf/gh/hosts.yml"
  ;;
*) exit 1 ;;
esac
