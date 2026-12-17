# Containerized build environment for the H700 fast native bootloader,
# capsule, and mainline U-Boot SPL (bootloader/).
# Built host-native so clang, lld, and the AArch64 cross-compiler run at full speed.
FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends \
      bc \
      bison \
      build-essential \
      ca-certificates \
      clang \
      curl \
      device-tree-compiler \
      flex \
      gcc-aarch64-linux-gnu \
      libgnutls28-dev \
      liblz4-dev \
      libssl-dev \
      lld \
      python3 \
      python3-dev \
      python3-pip \
      python3-setuptools \
      swig \
      uuid-dev \
    && pip3 install --no-cache-dir --break-system-packages capstone==5.0.9 \
    && rm -rf /var/lib/apt/lists/*
