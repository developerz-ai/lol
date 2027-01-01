# The relay's image: one compiled binary and Caddy, nothing else. What it reads from its
# environment and how it runs behind an ingress: packages/relay/README.md.
#
#   docker buildx build -f docker/relay.Dockerfile --build-arg BUILD_ID=$(git rev-parse HEAD) .
#
# syntax=docker/dockerfile:1

# The tag names the series for the reader; the digest is what builds. Dependabot moves both.
FROM caddy:2.11-alpine@sha256:003a97808e781aa9f7e75cc2f43d34d461099031faf5e20faefb9f61126836f0 AS caddy

# ---------- what Caddy is made of: each module that its binary names, for its licence ----------
FROM golang:1.27-alpine@sha256:8a75a689dd0c842764e6df05ff6d8a06fd2c2824f3668352f747bef28e6b39fa AS modules
COPY --from=caddy /usr/bin/caddy /caddy
RUN go version -m /caddy | awk '$1 == "dep" { m[++n] = $2 "@" $3 } $1 == "=>" { m[n] = $2 "@" $3 } \
      END { for (i = 1; i <= n; i++) print m[i] }' > /modules \
 && grep -q '^github.com/caddyserver/caddy/' /modules \
 && go mod download $(cat /modules) \
 && rm -rf /go/pkg/mod/cache \
 && mkdir "/go/pkg/mod/go@$(go version /caddy | sed 's/.* go//')" \
 && cp /usr/local/go/LICENSE /go/pkg/mod/go@*/

# ---------- manifests: every workspace package.json, as the lockfile names them all ----------
FROM oven/bun:1.5-slim@sha256:87bb0c95059d336a4f0eeb75385e4035a6027e7323ac0d91587c2fa83e44123d AS manifests
WORKDIR /app
COPY . .
RUN find . ! -type d ! -name package.json ! -name bunfig.toml -delete \
 && find . -type d -empty -delete

# ---------- build ----------
FROM oven/bun:1.5-slim@sha256:87bb0c95059d336a4f0eeb75385e4035a6027e7323ac0d91587c2fa83e44123d AS build
WORKDIR /app
COPY --from=manifests /app ./
COPY bun.lock ./
COPY docker/notices.ts docker/
RUN --mount=type=bind,from=modules,source=/go/pkg/mod,target=/modules \
    bun install --frozen-lockfile --production --filter @web/relay \
 && bun docker/notices.ts node_modules /modules > /THIRD-PARTY-NOTICES
COPY tsconfig.json ./
COPY packages/protocol packages/protocol
COPY packages/relay packages/relay
# Production takes the image with the newest `created`: above the last RUN, and part of what it
# writes, so that every build has a time of its own.
ARG BUILD_ID=dev
ENV BUILD_ID=${BUILD_ID}
# Bytecode, as `relay health` starts it twice a minute: a start costs half the CPU, for 4 MB more.
RUN bun build packages/relay/main.ts --compile --minify --bytecode --sourcemap=inline \
      --external cpu-features --outfile /out/relay \
 && mkdir -p /out/data \
 && printf %s "$BUILD_ID" > /out/build-id

# ---------- runtime ----------
# No shell and no package manager: glibc, certificates and time zones only.
FROM gcr.io/distroless/cc-debian13@sha256:d3060f1f46d2e4b2e11b5dfc1244df4402ec9f3e3cc2ecca5eae6bd1ee76890a
COPY --from=caddy /usr/bin/caddy /usr/local/bin/caddy
COPY --from=build /out/relay /usr/local/bin/relay
COPY --from=build /THIRD-PARTY-NOTICES /
# A new named volume takes over the owner of the directory it covers.
COPY --from=build --chown=10001:10001 /out/data /data
# A COPY is cached by content: without this one, a binary that comes out the same as an earlier one
# would give the image that one's time.
COPY --from=build /out/build-id /etc/lol-relay-build
ARG BUILD_ID=dev
ENV BUILD_ID=${BUILD_ID} HOME=/tmp
USER 10001:10001
VOLUME /data
EXPOSE 80 443 443/udp 8080
HEALTHCHECK --interval=30s --timeout=5s --start-period=10s CMD ["relay", "health"]
# It answers SIGTERM itself, and Caddy is its only child, which it waits for: no init is needed.
ENTRYPOINT ["relay"]
