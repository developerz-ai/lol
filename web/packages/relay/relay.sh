#!/bin/sh
# A lol relay on this machine, installed or updated:
#   curl -fsSL https://lol.developerz.ai/relay.sh | sh
# It needs ports 80 and 443, and puts Docker here when there is none. Run it again to update: the
# data and the password stay, and so does the relay there was, until the new one works. Settings go
# in as variables, and are kept for the next time:
#   curl -fsSL https://lol.developerz.ai/relay.sh | RELAY_HOST=relay.example.com sh
#   curl -fsSL https://lol.developerz.ai/relay.sh | sh -s -- --uninstall
set -eu

image=${RELAY_IMAGE:-ghcr.io/developerz-ai/lol-relay:latest}
name=lol-relay
# The one an update puts aside: it comes back when the new one does not work.
before=lol-relay-before
# The one that is asked. It is that one while it comes back.
at=$name
volume=lol-relay
settings='RELAY_HOST RELAY_NAME RELAY_HUB RELAY_PASSWORD RELAY_SECRET RELAY_LAN RELAY_ACME_CA'
rules='80/tcp 443/tcp 443/udp'
# It needs to write to its data and to /tmp, and to become nobody else.
confined='--read-only --tmpfs /tmp --cap-drop ALL --security-opt no-new-privileges'
env_file=''
aside=''
kept_data=''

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
		case $who in "the container $name" | "the container $before") continue ;; esac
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

# The variables given now, else those of the container $1, which is replaced. An empty one clears it.
write_settings() {
	env_file=$(mktemp)
	chmod 600 "$env_file"
	old=$(docker_ inspect --format '{{range .Config.Env}}{{println .}}{{end}}' "$1" 2>/dev/null) || old=''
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

# A command of the new image, on the data.
once() {
	# shellcheck disable=SC2086 # several words
	docker_ run --rm --network none -v "$volume:/data" --env-file "$env_file" $confined "$image" "$1"
}

# A copy of the data, as the new one may change it in a way that the one from before cannot read.
keep_data() {
	kept_data=yes # already: who stops the script now leaves no copy behind
	said=$(once keep 2>&1) && return 0
	# 2: an image older than this script, which knows no such command.
	[ $? = 2 ] || die "$1: $said"
	kept_data=''
}

# From here on `finish` brings it back, whatever ends this script. Its name goes first: by that the
# next run knows that there is one to bring back, wherever a power failure stops this one.
put_aside() {
	aside=yes
	docker_ rename "$name" "$before" || die 'the relay there is cannot be put aside'
	docker_ stop "$before" >/dev/null || die 'the relay there is cannot be stopped'
	# Once more, now that nobody writes: who joined or left since the first copy would else be gone, or
	# be a member again, when the new one does not work.
	[ "$kept_data" != yes ] || keep_data 'the data cannot be copied'
}

# The relay from before: first its data (where $1 is yes), then itself, and last its name, so that what
# is cut off here begins anew with the next run. Fails when it does not answer, or does not get its name:
# then `at` is still the other one.
come_back() {
	if docker_ inspect "$before" >/dev/null 2>&1; then
		docker_ rm -f "$name" >/dev/null 2>&1 || true
		at=$before
		# 2: an image that knows no such command. Then the data is as the update found it.
		[ "$1" != yes ] || said=$(once back 2>&1) || [ $? = 2 ] ||
			say "Its data could not be put back: $said" >&2
	fi
	docker_ start "$at" >/dev/null || true
	answered=yes
	wait_for_link 30 || answered=''
	[ "$at" = "$name" ] || docker_ rename "$before" "$name" || return 1
	at=$name
	[ "$answered" = yes ]
}

no_name="the relay from before did not get its name back, and is still $before"

bring_back() {
	aside=''
	if come_back "$kept_data"; then
		say 'The relay from before is back, with its settings and its data. Nothing was lost.' >&2
	elif [ "$at" != "$name" ]; then
		say "Careful: $no_name. Run this once more." >&2
	else
		say "The relay from before does not answer yet. Why: docker logs $name" >&2
	fi
}

# An update that a power failure cut off has left the relay from before aside. It works, as far as
# anybody knows: so it comes back first, on data it can read, and then all begins anew.
take_up() {
	docker_ inspect "$before" >/dev/null 2>&1 || return 0
	if answers && stays; then
		let_go
		return 0
	fi
	say 'an update was cut off: bringing back the relay from before ...'
	# Its settings, too.
	write_settings "$before"
	come_back yes && return 0
	[ "$at" = "$name" ] || die "$no_name" 'run this once more'
	die 'an update was cut off, and the relay from before does not start again' \
		"docker logs $name. Or run this once more: that puts the new one in its place, on the same data"
}

# The new one works: nobody goes back any more.
let_go() {
	docker_ rm -f "$before" >/dev/null 2>&1 || true
	# While the copy is there the relay lets nobody in: what they did would be lost with a way back. And
	# what a member has who leaves is in it, too. Where this is not reached, the relay deletes it itself
	# when it has answered for five minutes.
	docker_ exec "$name" relay forget >/dev/null 2>&1 || true
}

# The addresses are written out: Docker can be set to publish on 127.0.0.1 alone when they are not.
start() {
	set -- -p 0.0.0.0:80:80 -p 0.0.0.0:443:443 -p 0.0.0.0:443:443/udp
	if [ -n "$(cat /proc/net/if_inet6 2>/dev/null)" ]; then
		set -- "$@" -p '[::]:80:80' -p '[::]:443:443' -p '[::]:443:443/udp'
	fi
	# shellcheck disable=SC2086 # several words
	docker_ run -d --name "$name" --restart unless-stopped "$@" \
		-v "$volume:/data" --env-file "$env_file" $confined \
		--log-opt max-size=10m --log-opt max-file=3 \
		"$image" >/dev/null
}

# There is a link as soon as it runs and there is a certificate.
has_link() { link=$(docker_ exec "$at" relay join 2>/dev/null); }

# The link is only a file. Whether it also answers, over HTTP, is asked for itself. 2: an image that knows
# no such command. None that was released is one, but a relay is not down because it cannot be asked.
answers() {
	has_link || return 1
	docker_ exec "$at" relay health >/dev/null 2>&1 || [ $? = 2 ]
}

# How often Docker has started it again, because it ended by itself.
restarts() { docker_ inspect --format '{{.RestartCount}}' "$at" 2>/dev/null || echo 0; }

# With a certificate from before the link is there at once, also of one that falls over right after: so
# it has to be there ten seconds later, and to have been there all the time.
stays() {
	count=$(restarts)
	sleep 10
	answers && [ "$(restarts)" = "$count" ]
}

# Asks $1 times, every other second.
wait_for_link() {
	tries=0
	while [ "$tries" -lt "$1" ]; do
		tries=$((tries + 1))
		if answers; then
			if stays; then return 0; fi
			tries=$((tries + 5))
		fi
		# Nobody waits three minutes for one that falls over each time, while another one could run.
		if [ "$aside" = yes ] && [ "$(restarts)" -ge 5 ]; then return 1; fi
		sleep 2
	done
	return 1
}

no_link() {
	if why=$(docker_ exec "$name" relay join 2>&1); then
		why='it starts, and soon ends by itself'
		[ "$(restarts)" != 0 ] || why='it has a link, and does not answer'
	fi
	# Docker's own words are only that it does not run.
	case $why in *daemon* | *'No such container'*) why='' ;; esac
	why=${why:-the relay does not start}
	docker_ logs --tail 20 "$name" >&2 || true
	[ "$aside" != yes ] || die "the update did not work: $why"
	die "$why" "it goes on trying by itself. When that is put right: docker exec $name relay join"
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
	docker_ rm -f "$name" "$before" >/dev/null 2>&1 || true
	close_firewall
	say 'The relay is gone. What runs on your servers goes on.'
	say "Its data is still here, with your keys. To delete it: docker volume rm $volume"
}

finish() {
	code=$?
	set +e
	trap - EXIT
	trap '' HUP INT PIPE TERM # half a way back is none
	if [ "$aside" = yes ]; then
		bring_back
	elif [ "$kept_data" = yes ]; then
		once back >/dev/null 2>&1 # the old one never stopped, and the copy holds keys
	fi
	[ -z "$env_file" ] || rm -f "$env_file"
	exit "$code"
}

main() {
	trap finish EXIT
	trap 'exit 1' HUP INT PIPE TERM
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
	take_up
	[ -n "$env_file" ] || write_settings "$name"
	old_image=$(image_of)
	if has_link; then
		# That it can be copied shows that the new image runs here, with these settings, while the old
		# one still answers.
		keep_data 'the new relay does not start here, so nothing was changed'
		put_aside
	else
		# It does not work, or there is none: nothing to come back to.
		docker_ rm -f "$name" >/dev/null 2>&1 || true
	fi
	say 'starting, and getting a certificate (up to three minutes) ...'
	if ! start; then
		[ "$aside" != yes ] || die 'the update did not work: the new container does not start'
		die 'the container did not start' "docker logs $name"
	fi
	wait_for_link 90 || no_link
	# Both at once: a copy that is put back now would go over the data of a relay that runs.
	aside='' kept_data=''
	let_go
	drop_old "$old_image"
	check_from_outside
	say ''
	say "Your relay runs at $origin"
	say 'Open this link to join. Give it to whoever may use the relay, and to nobody else:'
	say ''
	say "  $link"
}

main "$@"
