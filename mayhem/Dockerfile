# syntax=docker/dockerfile:1.7
# Commit image for 2bwm (venam/2bwm): an XCB window manager. The fuzz targets run
# the real 2bwm / hidden against a private Xvfb, so the image carries Xvfb plus
# the XCB -dev libraries; test.sh drives a normal build with wmctrl/xdotool.
FROM ghcr.io/savantenvs/base:20261023

ARG COMMIT
ARG REPO_URL
ARG SOURCE_DATE_EPOCH
ARG SANITIZER_FLAGS
ARG COVERAGE_FLAGS=
ARG MAYHEM_JOBS=

USER root
RUN [ -n "$SOURCE_DATE_EPOCH" ] && repro-sources-list.sh || true ; \
    apt-get update && apt-get install -yq --no-install-recommends \
        make libxcb1-dev libxcb-randr0-dev libxcb-keysyms1-dev libxcb-icccm4-dev \
        libxcb-ewmh-dev libxcb-xrm-dev libxcb-util-dev \
        xvfb xauth x11-utils x11-xserver-utils wmctrl xdotool \
 && rm -rf /var/lib/apt/lists/*

USER mayhem
WORKDIR /mayhem
COPY --chown=2000:2000 . /mayhem

RUN if [ -x /opt/mayhem/ccache/prefill ]; then /opt/mayhem/ccache/prefill bash mayhem/build.sh; \
    else bash mayhem/build.sh; fi

RUN if [ -f mayhem/test.sh ]; then bash mayhem/test.sh; else echo "no mayhem/test.sh — repo ships no functional tests"; fi

LABEL org.opencontainers.image.source="${REPO_URL}" \
      org.opencontainers.image.revision="${COMMIT}" \
      rlenv.tier="commit" \
      rlenv.source_date_epoch="${SOURCE_DATE_EPOCH}" \
      rlenv.user="mayhem"

USER mayhem
WORKDIR /mayhem
