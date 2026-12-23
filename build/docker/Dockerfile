FROM alpine:3.20 AS compiler
RUN apk add --no-cache build-base linux-headers pkgconf

FROM compiler AS tools
RUN apk add --no-cache busybox-static ca-certificates curl tar gzip bzip2 xz perl \
    zlib-dev zlib-static openssl-dev openssl-libs-static \
    expat-dev expat-static libevent-dev libevent-static

FROM compiler AS splash
RUN apk add --no-cache freetype-dev freetype-static zlib-static libpng-static \
    bzip2-static brotli-static imagemagick

FROM compiler AS regression
RUN apk add --no-cache busybox-static python3 file e2fsprogs e2fsprogs-extra

FROM alpine:3.20 AS rootfs
RUN apk add --no-cache binutils python3

FROM alpine:3.20 AS filesystems
RUN apk add --no-cache python3 e2fsprogs e2fsprogs-extra dosfstools mtools \
    sgdisk squashfs-tools busybox-static tar zstd

FROM alpine:3.20 AS qemu
RUN apk add --no-cache qemu-system-aarch64
