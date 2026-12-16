#!/bin/sh
# Pulls one Docker official image and prints the reference that worked, for `docker run`.
#   image=$(sh ci/pull-image.sh alpine:3.23)
# Docker Hub refuses shared CI runners now and then, so each round tries it and then two mirrors
# of the same images. A mirror may lag on a tag: pin name:tag@sha256:… where the bytes matter.
set -eu
image=${1:?usage: pull-image.sh <name:tag[@digest]>}

for pause in 15 45 0; do # seconds to wait after a round in which all three refused
    for registry in docker.io mirror.gcr.io public.ecr.aws/docker; do
        ref=$registry/library/$image
        if timeout 300 docker pull -q "$ref" >&2; then # a stalled pull counts as a refusal
            echo "$ref"
            exit 0
        fi
        echo "pull-image: $ref: pull failed" >&2
    done
    sleep "$pause"
done
echo "pull-image: no registry served $image" >&2
exit 1
