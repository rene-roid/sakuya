# syntax=docker/dockerfile:1

FROM oven/bun:1 AS web-build
WORKDIR /app
COPY package.json bun.lock tsconfig.base.json ./
COPY apps/server/package.json apps/server/package.json
COPY apps/web/package.json apps/web/package.json
COPY packages/shared/package.json packages/shared/package.json
RUN bun install --frozen-lockfile
COPY apps/web apps/web
COPY packages/shared packages/shared
RUN bun run --cwd apps/web build

FROM nginx:1.27-alpine AS web
COPY --from=web-build /app/apps/web/dist /usr/share/nginx/html
COPY docker/nginx.conf /etc/nginx/conf.d/default.conf

# Debian and not Alpine: libvips and onnxruntime come prebuilt for glibc.
FROM debian:trixie-slim AS server-build
RUN apt-get update && apt-get install -y --no-install-recommends g++ cmake ninja-build ca-certificates curl xz-utils
WORKDIR /app/cpp
# Apart from the source, so that changing that downloads nothing again.
COPY cpp/tools/programs.sh tools/programs.sh
RUN tools/programs.sh "linux-$(uname -m | sed 's/x86_64/x64/; s/aarch64/arm64/')" /out/programs && rm /out/programs/curl
COPY package.json /app/
COPY cpp .
# nginx serves the page here, but the server answers on its own port too.
COPY --from=web-build /app/apps/web/dist /app/apps/web/dist
# The build folder outlives the image, so that an update downloads and compiles only what changed.
ARG TARGETARCH
RUN --mount=type=cache,target=/build,id=sakuya-build-$TARGETARCH \
    cmake -S . -B /build -G Ninja && ninja -C /build sakuya \
    && cmake --install /build --prefix /out/sakuya --strip --component Unspecified

FROM debian:trixie-slim AS server
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates curl && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY --from=server-build /out/programs/ /out/sakuya/ ./
# Settings come from sakuya.config.json, mounted at /app/sakuya.config.json by docker-compose.yml.
# SAKUYA_DOCKER is what lets SAKUYA_* environment variables override it — only inside this image.
# The three pinned here are container plumbing the file can't know about:
#   - host: loopback would make the published port unreachable; the container boundary is the isolation
#   - port: docker/nginx.conf proxies to server:3777
#   - data dir: wherever the host keeps it, it is mounted at /data
ENV SAKUYA_DOCKER=1 \
    SAKUYA_HOST=0.0.0.0 \
    SAKUYA_PORT=3777 \
    SAKUYA_DATA_DIR=/data
EXPOSE 3777

# /api/health answers without a login. Shell form on purpose: $SAKUYA_PORT is expanded at run time.
HEALTHCHECK --interval=30s --timeout=5s --start-period=30s --retries=3 \
  CMD curl --fail --silent --output /dev/null "http://127.0.0.1:${SAKUYA_PORT:-3777}/api/health"

CMD ["/app/sakuya"]
