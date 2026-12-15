FROM debian:bullseye@sha256:32fc609441a9c8417b2bb5faa62a60afd6af19013e8e82fdeed5d08dc7ac1ad9 AS sysroot
RUN printf "deb http://archive.debian.org/debian bullseye main\ndeb http://archive.debian.org/debian-security bullseye-security main\n" > /etc/apt/sources.list && \
    rm -f /etc/apt/sources.list.d/* && \
    apt-get update && apt-get install -y --no-install-recommends \
      libc6-dev libgcc-10-dev libstdc++-10-dev linux-libc-dev \
      zlib1g-dev libudev-dev libexpat1-dev && \
    rm -rf /var/lib/apt/lists/*

FROM ubuntu:24.04@sha256:cd04f18ea6639206fcecf4c148bde909cd08098e1d0569117c2af59242059558
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
      ca-certificates git python3 python3-mako python3-packaging python3-yaml python3-pip \
      bison flex pkg-config build-essential cmake ninja-build glslang-tools \
      zlib1g-dev libexpat1-dev \
      llvm-18-dev libclang-18-dev clang-18 libclc-18-dev libllvmspirvlib-18-dev llvm-spirv-18 libpolly-18-dev && \
    rm -rf /var/lib/apt/lists/*
RUN pip3 install --break-system-packages "meson==1.7.2"
COPY --from=sysroot /usr/include /sysroot/usr/include
COPY --from=sysroot /usr/lib/aarch64-linux-gnu /sysroot/usr/lib/aarch64-linux-gnu
COPY --from=sysroot /lib/aarch64-linux-gnu /sysroot/lib/aarch64-linux-gnu
COPY --from=sysroot /usr/lib/gcc/aarch64-linux-gnu /sysroot/usr/lib/gcc/aarch64-linux-gnu
RUN cp -a /usr/include/c++/13 /sysroot/usr/include/c++/13 && \
    mkdir -p /sysroot/usr/include/aarch64-linux-gnu/c++ && \
    cp -a /usr/include/aarch64-linux-gnu/c++/13 /sysroot/usr/include/aarch64-linux-gnu/c++/13
RUN find /sysroot -type l -lname "/*" | while read -r l; do ln -sfn "/sysroot$(readlink "$l")" "$l"; done
RUN ln -s aarch64-linux-gnu/ld-2.31.so /sysroot/lib/ld-linux-aarch64.so.1 && test -e /sysroot/lib/ld-linux-aarch64.so.1
