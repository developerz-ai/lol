# Signs gh in with the token on stdin, when it is not signed in yet, and lets git push with it.
# `status`: only tells whether it is. `token`: prints the token for another box of the same member.
export GH_PROMPT_DISABLED=1
have gh || skip 'gh is not installed'
signed_in() { timeout 20 gh auth token --hostname github.com 2>/dev/null; }
case $1 in
token)
  signed_in
  exit 0
  ;;
copy)
  [[ -n $(signed_in) ]] ||
    timeout 60 gh auth login --hostname github.com --git-protocol https --with-token <&3 2>/dev/null ||
    fail 'GitHub did not take the sign-in of the other server'
  ;;
esac
[[ -n $(signed_in) ]] || skip 'Not signed in to GitHub yet'
timeout 20 gh auth setup-git --hostname github.com &>/dev/null
# Who the commits are from, only where nobody has said it.
who=$(timeout 20 gh api user --jq '"\(.id)\t\(.login)\t\(.name // .login)"' 2>/dev/null)
IFS=$'\t' read -r id login name <<<"$who"
if [[ -n $login ]]; then
  git config --global user.name >/dev/null || git config --global user.name "$name"
  git config --global user.email >/dev/null ||
    git config --global user.email "$id+$login@users.noreply.github.com"
  echo "Signed in as $login"
else
  echo 'Signed in, but GitHub does not answer right now'
fi
