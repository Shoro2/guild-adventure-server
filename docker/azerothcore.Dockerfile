# syntax=docker/dockerfile:1.7
# Multi-stage build for AzerothCore + mod-playerbots + mod-guild-adventure.
# Uses pinned commits matching tools/pins.json, Clang + Ninja, and BuildKit ccache mounts.

FROM ubuntu:24.04 AS builder

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates \
    ccache \
    clang \
    cmake \
    git \
    libboost-all-dev \
    libbz2-dev \
    libmysqlclient-dev \
    libncurses-dev \
    libreadline-dev \
    libssl-dev \
    make \
    ninja-build \
    patch \
    zlib1g-dev \
    && rm -rf /var/lib/apt/lists/*

# Pinned revisions (keep in sync with tools/pins.json)
ARG AC_UPSTREAM_REPO=https://github.com/mod-playerbots/azerothcore-wotlk.git
ARG AC_UPSTREAM_BRANCH=Playerbot
ARG AC_UPSTREAM_COMMIT=e7e2e288e7d9ec30e2dfe6f417178a95986fcbb2
ARG AC_GA_REPO=https://github.com/Shoro2/azerothcore-ga.git
ARG AC_GA_BRANCH=ga/main
ARG AC_USE_GA_FORK=0

ARG PLAYERBOTS_REPO=https://github.com/mod-playerbots/mod-playerbots.git
ARG PLAYERBOTS_COMMIT=405f81196161017eebae3ee7a612d786a3ed2a9d

ARG AHBOT_REPO=https://github.com/NathanHandley/mod-ah-bot-plus.git
ARG AHBOT_COMMIT=f685832994c825f90aa5a3dc0e1620aa568e875b

ARG AUTOLEARN_REPO=https://github.com/poorhatsoap/mod-autolearn-skills.git
ARG AUTOLEARN_COMMIT=394e6349b883b104ac3c03d832263be04e6a0e0a

WORKDIR /src

# Copy local module and patches from the repository root build context
COPY modules/mod-guild-adventure /ga-src/modules/mod-guild-adventure
COPY patches /ga-src/patches

# 1. Fetch AzerothCore source and apply Guild Adventure core patch when present
RUN set -eu; \
    if [ "${AC_USE_GA_FORK}" = "1" ] || [ ! -f /ga-src/patches/azerothcore/0001-guild-adventure-core.patch ]; then \
        git clone --depth 1 --branch "${AC_GA_BRANCH}" "${AC_GA_REPO}" /src/azerothcore; \
    else \
        git clone --branch "${AC_UPSTREAM_BRANCH}" "${AC_UPSTREAM_REPO}" /src/azerothcore; \
        git -C /src/azerothcore checkout "${AC_UPSTREAM_COMMIT}"; \
        git -C /src/azerothcore apply --whitespace=nowarn /ga-src/patches/azerothcore/0001-guild-adventure-core.patch; \
    fi

# 2. Fetch pinned modules and apply mod-playerbots patches
RUN set -eu; \
    git clone "${PLAYERBOTS_REPO}" /src/azerothcore/modules/mod-playerbots; \
    git -C /src/azerothcore/modules/mod-playerbots checkout "${PLAYERBOTS_COMMIT}"; \
    for p in /ga-src/patches/mod-playerbots/*.patch; do \
        [ -f "$p" ] && git -C /src/azerothcore/modules/mod-playerbots apply --whitespace=nowarn "$p"; \
    done; \
    git clone "${AHBOT_REPO}" /src/azerothcore/modules/mod-ah-bot-plus; \
    git -C /src/azerothcore/modules/mod-ah-bot-plus checkout "${AHBOT_COMMIT}"; \
    git clone "${AUTOLEARN_REPO}" /src/azerothcore/modules/mod-autolearn-skills; \
    git -C /src/azerothcore/modules/mod-autolearn-skills checkout "${AUTOLEARN_COMMIT}"; \
    cp -a /ga-src/modules/mod-guild-adventure /src/azerothcore/modules/mod-guild-adventure

# 3. Configure and build with Clang + Ninja + BuildKit ccache
RUN --mount=type=cache,target=/ccache \
    CCACHE_DIR=/ccache \
    cmake -S /src/azerothcore -B /src/build -G Ninja \
        -DCMAKE_INSTALL_PREFIX=/azerothcore \
        -DCMAKE_C_COMPILER=clang \
        -DCMAKE_CXX_COMPILER=clang++ \
        -DCMAKE_C_COMPILER_LAUNCHER=ccache \
        -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DAPPS_BUILD=all \
        -DTOOLS_BUILD=none \
        -DSCRIPTS=static \
        -DMODULES=static \
        -DUSE_COREPCH=1 \
        -DUSE_SCRIPTPCH=1 \
    && CCACHE_DIR=/ccache cmake --build /src/build -j "$(nproc)" \
    && cmake --install /src/build

# Keep SQL trees for AzerothCore's built-in DB auto-updater
RUN mkdir -p /azerothcore/source/data /azerothcore/source/modules && \
    cp -a /src/azerothcore/data/sql /azerothcore/source/data/sql && \
    for mod in /src/azerothcore/modules/*; do \
        name="$(basename "$mod")"; \
        if [ -d "$mod/data/sql" ]; then \
            mkdir -p "/azerothcore/source/modules/$name/data"; \
            cp -a "$mod/data/sql" "/azerothcore/source/modules/$name/data/sql"; \
        fi; \
    done

# ------------------------------------------------------------------------------
# Runtime image
# ------------------------------------------------------------------------------
FROM ubuntu:24.04 AS runtime

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates \
    libboost-filesystem1.83.0 \
    libboost-iostreams1.83.0 \
    libboost-program-options1.83.0 \
    libboost-regex1.83.0 \
    libboost-system1.83.0 \
    libboost-thread1.83.0 \
    libbz2-1.0 \
    libmysqlclient21 \
    libncurses6 \
    libreadline8 \
    libssl3 \
    mysql-client \
    python3 \
    zlib1g \
    && rm -rf /var/lib/apt/lists/*

COPY --from=builder /azerothcore /azerothcore
COPY docker/entrypoint.sh /usr/local/bin/ga-entrypoint.sh
RUN chmod +x /usr/local/bin/ga-entrypoint.sh && \
    mkdir -p /azerothcore/data /azerothcore/logs /azerothcore/conf-overrides

WORKDIR /azerothcore
ENTRYPOINT ["/usr/local/bin/ga-entrypoint.sh"]
