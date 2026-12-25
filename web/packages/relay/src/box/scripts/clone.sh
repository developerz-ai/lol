# Clones the GitHub repo $1, `org/repo`, to ~/workspace/org/repo. One that is there stays as it is.
dir=$HOME/workspace/$1
[[ -e $dir/.git ]] && exit 0
if [[ -d $dir && -n $(ls -A "$dir") ]]; then
  echo "$dir is there already, and it is no git repo." >&2
  exit 1
fi
command -v git >/dev/null || { echo 'git is not installed. Run the setup of the server again.' >&2; exit 1; }
mkdir -p "$(dirname "$dir")" || exit 1
export GIT_TERMINAL_PROMPT=0
# Beside its place and then moved there: a clone that is cut off leaves no half repo.
part=$(mktemp -d "$(dirname "$dir")/.clone.XXXXXX") || exit 1
trap 'rm -rf -- "$part"' EXIT
git clone -q "https://github.com/$1.git" "$part/repo" </dev/null || exit 1
[[ -d $dir ]] && rmdir "$dir"
mv -T "$part/repo" "$dir"
