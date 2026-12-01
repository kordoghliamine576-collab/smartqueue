# SmartQueue Online - multi-stage image
# Build:  docker build -t smartqueue .
# Run:    docker run -p 8080:8080 -e SERVICE_ACTIVATION_CODE=... -v sqdata:/data smartqueue

FROM ubuntu:24.04 AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends gcc make libc6-dev libsqlite3-dev libsodium-dev \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY Makefile schema.sql ./
COPY include include
COPY src src
COPY third_party third_party
RUN make -j"$(nproc)" smartqueue

FROM ubuntu:24.04
RUN apt-get update \
 && apt-get install -y --no-install-recommends libsqlite3-0 libsodium23 sqlite3 \
 && rm -rf /var/lib/apt/lists/* \
 && useradd --system --uid 10001 --home-dir /app --shell /usr/sbin/nologin smartqueue \
 && mkdir -p /data && chown smartqueue:smartqueue /data
WORKDIR /app
COPY --from=build /src/smartqueue /app/smartqueue
COPY web /app/web
# Production defaults: HTTPS is terminated by Caddy / the host (Render),
# so the cookie is Secure and the client IP comes from X-Forwarded-For.
ENV PORT=8080 \
    DB_PATH=/data/smartqueue.db \
    LOG_PATH=/data/smartqueue.log \
    WEB_ROOT=/app/web \
    COOKIE_SECURE=1 \
    TRUST_PROXY=1
VOLUME ["/data"]
EXPOSE 8080
USER smartqueue
CMD ["/app/smartqueue"]
