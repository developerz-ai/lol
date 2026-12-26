#!/bin/sh
# A lol relay on this machine, installed or updated:
#   curl -fsSL https://lol.developerz.ai/relay.sh | sh
# It needs ports 80 and 443, and puts Docker here when there is none. Run it again to update: the
# data and the password stay. Settings go in as variables, and are kept for the next time:
#   curl -fsSL https://lol.developerz.ai/relay.sh | RELAY_HOST=relay.example.com sh
#   curl -fsSL https://lol.developerz.ai/relay.sh | sh -s -- --uninstall
set -eu

image=${RELAY_IMAGE:-ghcr.io/developerz-ai/lol-relay:latest}
name=lol-relay
volume=lol-relay
settings='RELAY_HOST RELAY_NAME RELAY_HUB RELAY_PASSWORD RELAY_SECRET RELAY_LAN RELAY_ACME_CA'
rules='80/tcp 443/tcp 443/udp'
env_file=''

say() { printf '%s\n' "$*"; }

die() {
	printf 'relay.sh: %s\n' "$1" >&2
	[ $# -lt 2 ] || printf '  fix: %s\n' "$2" >&2
	exit 1
}

has() { command -v "$1" >/dev/null 2>&1; }

root() {
	if [ "$(id -u)" = 0 ]; then
		"$@"
	elif has sudo; then
		sudo "$@"
	else
		die "this needs root: $*" 'run it as root'
	fi
}

# A member of the docker group needs no root for it.
docker_() {
	if [ "$docker_as_root" = yes ]; then root docker "$@"; else docker "$@"; fi
}

find_docker() {
	docker_as_root=no
	if docker info >/dev/null 2>&1; then return 0; fi
	docker_as_root=yes
	[ "$(id -u)" = 0 ] || has sudo || die 'this needs root' 'run it as root'
	root docker info >/dev/null 2>&1
}

install_docker() {
	if ! has docker; then
		say 'installing Docker (get.docker.com) ...'
		script=$(mktemp)
		curl -fsSL https://get.docker.com -o "$script" || die 'get.docker.com does not answer'
		root sh "$script" >/dev/null || die 'Docker could not be installed' \
			'install it by hand (https://docs.docker.com/engine/install/), then run this again'
		rm -f "$script"
	fi
	find_docker && return 0
	if has systemctl; then root systemctl start docker || true; fi
	find_docker || die 'Docker does not run' 'systemctl status docker'
}

# What listens on a port: a container's name, else the program's.
holder() {
	container=''
	if has docker; then
		container=$(docker_ ps --filter "publish=$1" --format '{{.Names}}' | head -n 1)
	fi
	if [ -n "$container" ]; then
		say "the container $container"
		return 0
	fi
	has ss || return 0
	root ss -Hltnp "sport = :$1" | sed -n 's/.*users:((\("[^"]*"\).*/\1/p; t
s/.*/another program/p' | tr -d '"' | head -n 1
}

check_ports() {
	for port in 80 443; do
		who=$(holder "$port")
		[ -n "$who" ] || continue
		[ "$who" != "the container $name" ] || continue
		die "port $port is taken by $who" \
			"stop it, or run the relay behind it with RELAY_TLS=off (see the README of the relay)"
	done
}

# Marked as ours, so that --uninstall closes these and no rule that was there before.
open_firewall() {
	has ufw || return 0
	root ufw status | grep -q '^Status: active' || return 0
	there=$(root ufw show added)
	opened=''
	for rule in $rules; do
		printf '%s\n' "$there" | grep -Eq "^ufw allow $rule( |\$)" && continue
		root ufw allow "$rule" comment "$name" >/dev/null
		opened="$opened $rule"
	done
	[ -z "$opened" ] || say "opened in ufw:$opened"
}

close_firewall() {
	has ufw || return 0
	there=$(root ufw show added)
	closed=''
	for rule in $rules; do
		printf '%s\n' "$there" | grep -Fqx "ufw allow $rule comment '$name'" || continue
		root ufw delete allow "$rule" >/dev/null
		closed="$closed $rule"
	done
	[ -z "$closed" ] || say "closed in ufw:$closed"
}

# The variables given now, else those of the container that is replaced. An empty one clears it.
write_settings() {
	env_file=$(mktemp)
	chmod 600 "$env_file"
	old=$(docker_ inspect --format '{{range .Config.Env}}{{println .}}{{end}}' "$name" 2>/dev/null) || old=''
	kept=''
	for setting in $settings; do
		eval "given=\${$setting+yes} value=\${$setting:-}"
		if [ -n "$given" ]; then
			[ -z "$value" ] || printf '%s=%s\n' "$setting" "$value" >>"$env_file"
		elif printf '%s\n' "$old" | grep "^$setting=" >>"$env_file"; then
			kept="$kept $setting"
		fi
	done
	[ -z "$kept" ] || say "kept from before:$kept (to clear one: ${kept##* }= in front of sh)"
}

image_of() { docker_ inspect --format '{{.Image}}' "$name" 2>/dev/null || true; }

# The image that was replaced, when nothing else runs on it: they would pile up with the updates.
# One that still has a tag is somebody's way back, and `rmi` by the id would take the tag along.
drop_old() {
	[ -n "$1" ] && [ "$1" != "$(image_of)" ] || return 0
	[ "$(docker_ image inspect --format '{{len .RepoTags}}' "$1" 2>/dev/null)" = 0 ] || return 0
	docker_ rmi "$1" >/dev/null 2>&1 || true
}

# It needs to write to its data and to /tmp, and to become nobody else.
# The addresses are written out: Docker can be set to publish on 127.0.0.1 alone when they are not.
start() {
	set -- -p 0.0.0.0:80:80 -p 0.0.0.0:443:443 -p 0.0.0.0:443:443/udp
	if [ -n "$(cat /proc/net/if_inet6 2>/dev/null)" ]; then
		set -- "$@" -p '[::]:80:80' -p '[::]:443:443' -p '[::]:443:443/udp'
	fi
	docker_ rm -f "$name" >/dev/null 2>&1 || true
	docker_ run -d --name "$name" --restart unless-stopped "$@" \
		-v "$volume:/data" --env-file "$env_file" \
		--read-only --tmpfs /tmp --cap-drop ALL --security-opt no-new-privileges \
		--log-opt max-size=10m --log-opt max-file=3 \
		"$image" >/dev/null || die 'the container did not start' "docker logs $name"
}

# There is a link as soon as there is a certificate.
wait_for_link() {
	tries=0
	while [ "$tries" -lt 90 ]; do
		tries=$((tries + 1))
		if link=$(docker_ exec "$name" relay join 2>/dev/null); then return 0; fi
		sleep 2
	done
	why=$(docker_ exec "$name" relay join 2>&1) || true
	docker_ logs --tail 20 "$name" >&2 || true
	die "${why:-the relay does not start}" \
		"it goes on trying by itself. When that is put right: docker exec $name relay join"
}

# At the address the page will use, not at localhost, where a relay answers that nobody reaches.
check_from_outside() {
	host=${link#*#/join/}
	host=${host%%~*}
	origin="https://$host"
	# Certificates of a test authority are trusted by nobody.
	insecure=''
	if grep -q '^RELAY_ACME_CA=.' "$env_file"; then insecure='-k'; fi
	tries=0
	while [ "$tries" -lt 5 ]; do
		tries=$((tries + 1))
		# shellcheck disable=SC2086 # one word or none
		if curl -fsS $insecure -m 10 "$origin/healthz" >/dev/null 2>&1; then return 0; fi
		sleep 2
	done
	say ''
	say "Careful: $origin does not answer from this machine."
	say 'Open port 443 in the firewall of your provider. If it is open there, this is only a network'
	say 'that does not lead a machine back to itself, and the link works all the same.'
}

uninstall() {
	find_docker || die 'Docker does not run, so there is no relay to remove'
	docker_ rm -f "$name" >/dev/null 2>&1 || true
	close_firewall
	say 'The relay is gone. What runs on your servers goes on.'
	say "Its data is still here, with your keys. To delete it: docker volume rm $volume"
}

main() {
	trap '[ -z "$env_file" ] || rm -f "$env_file"' EXIT
	case ${1:-} in
	'') ;;
	--uninstall)
		uninstall
		return 0
		;;
	*) die "unknown option $1" 'there is one: --uninstall' ;;
	esac
	[ "$(uname -s)" = Linux ] || die 'a relay runs on Linux'
	has curl || die 'curl is missing'
	# Before anything is downloaded: a taken port ends it here.
	has docker || check_ports
	install_docker
	check_ports
	say "getting $image ..."
	docker_ pull -q "$image" >/dev/null || die "$image cannot be downloaded"
	open_firewall
	write_settings
	old_image=$(image_of)
	start
	say 'starting, and getting a certificate (up to three minutes) ...'
	wait_for_link
	drop_old "$old_image"
	check_from_outside
	say ''
	say "Your relay runs at $origin"
	say 'Open this link to join. Give it to whoever may use the relay, and to nobody else:'
	say ''
	say "  $link"
}

main "$@"
