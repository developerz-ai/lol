#!/bin/sh
# The release key's SSH signature of a file, on stdout: what `ssh-keygen -Y sign -n lol-release`
# would write, had OpenSSH a way to read the key's PEM (Ubuntu 24.04's has not).
#   sh ci/ssh-sign.sh <ed25519 private key, PEM> <file>
# install.sh checks it with `ssh-keygen -Y verify` where there is no OpenSSL 3, so on every Mac.
# The format is OpenSSH's PROTOCOL.sshsig; every string in it is its length in 4 bytes, then its bytes.
set -eu
key=${1:?a private key} file=${2:?a file to sign}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

context() { printf '\000\000\000\013lol-release\000\000\000\000\000\000\000\006sha512'; }
{
    printf 'SSHSIG'
    context
    printf '\000\000\000\100'
    openssl dgst -sha512 -binary "$file"
} >"$work/message"
openssl pkeyutl -sign -rawin -inkey "$key" -in "$work/message" -out "$work/signature"
# The key's last 32 bytes in DER are the key itself.
openssl pkey -in "$key" -pubout -outform DER | tail -c 32 >"$work/public"
if [ "$(wc -c <"$work/signature")" -ne 64 ] || [ "$(wc -c <"$work/public")" -ne 32 ]; then
    echo "ssh-sign: $key is no Ed25519 key" >&2
    exit 1
fi
echo "-----BEGIN SSH SIGNATURE-----"
{
    printf 'SSHSIG\000\000\000\001'
    printf '\000\000\000\063\000\000\000\013ssh-ed25519\000\000\000\040'
    cat "$work/public"
    context
    printf '\000\000\000\123\000\000\000\013ssh-ed25519\000\000\000\100'
    cat "$work/signature"
} | openssl base64
echo "-----END SSH SIGNATURE-----"
