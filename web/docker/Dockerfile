# The hub's image: the pages, the sign-in and the tokens, and with ROLE=migrate its migrations.
#
#   docker buildx build -f docker/Dockerfile --build-arg BUILD_ID=$(git rev-parse HEAD) .
#
# What it needs from its environment: docker/README.md.
#
# syntax=docker/dockerfile:1

# ---------- manifests: every workspace package.json, as the lockfile names them all ----------
# The install is keyed on these alone, so an edit to a page does not install everything again. The
# tag names the series for the reader; the digest is what builds. Dependabot moves both.
FROM oven/bun:1.5-alpine@sha256:7e147893b5d516a55e86dddb9e2613c9ff255533f43d88ae870f5fc86e897645 AS manifests
WORKDIR /app
COPY . .
RUN find . ! -type d ! -name package.json ! -name bunfig.toml -delete \
 && find . -type d -empty -delete

# ---------- runtime ----------
FROM oven/bun:1.5-alpine@sha256:7e147893b5d516a55e86dddb9e2613c9ff255533f43d88ae870f5fc86e897645
WORKDIR /app
COPY --from=manifests /app ./
COPY bun.lock ./
COPY docker/notices.ts docker/
# The relay is an image of its own: only its installer is in here.
# pdf.js brings a canvas of 35 MB for Node; here it only ever runs in a browser. Bun's cache has it
# once more, with every other package: 68 MB that no build reads again.
RUN bun install --frozen-lockfile --production --filter '!@web/relay' \
 && rm -rf node_modules/.bun/@napi-rs+canvas* ~/.bun/install/cache \
 && bun docker/notices.ts node_modules > /THIRD-PARTY-NOTICES
COPY . .

# Every script and stylesheet the pages use, made once here and not at each start. It has to run
# above NODE_ENV: without an environment app.config.ts asks for no secret.
RUN bun node_modules/@ultimat3/cli/src/bin.ts build --target prebuilt

# Production takes the image with the newest `created`: above the last RUN, and part of what it
# writes, so that every build has a time of its own.
ARG BUILD_ID=
ENV NODE_ENV=production \
    ROLE=web \
    PORT=3000 \
    BUILD_ID=${BUILD_ID}

# The one directory of /app that is written to. With a read-only root both it and /tmp are mounts.
RUN mkdir -p /app/.x && printf %s "$BUILD_ID" > /app/.x/build-id && chown -R 1000:1000 /app/.x

EXPOSE 3000
# /readyz says 503 from SIGTERM on, before the socket closes: a restart drops no request.
HEALTHCHECK --interval=10s --timeout=3s --start-period=30s --retries=3 CMD \
  bun --eval "fetch('http://127.0.0.1:'+(process.env.PORT||3000)+'/readyz').then(r=>process.exit(r.ok?0:1),()=>process.exit(1))"

# By number: a kubelet can check that it is not root.
USER 1000:1000
ENTRYPOINT ["bun", "apps/web/server.ts"]
