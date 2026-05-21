FROM debian:bookworm-slim

RUN apt-get update && apt-get install -y \
    build-essential \
    kmod \
    util-linux \
    linux-headers-amd64 \
    linux-image-amd64 \
    qemu-system-x86 \
    busybox-static \
    cpio \
    xz-utils \
    && rm -rf /var/lib/apt/lists/*

COPY . /simplefs
WORKDIR /simplefs

RUN chmod +x scripts/docker_entrypoint.sh
RUN chmod +x scripts/docker_interactive.sh

ENTRYPOINT ["/simplefs/scripts/docker_entrypoint.sh"]