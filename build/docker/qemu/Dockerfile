FROM alpine:3.20 AS qemu
RUN apk add --no-cache qemu-system-aarch64
# The guest is ARM64 even when QEMU runs on an x86 host.
RUN wget -q -O /tmp/kernel.apk https://dl-cdn.alpinelinux.org/alpine/v3.20/main/aarch64/linux-virt-6.6.142-r0.apk && \
    echo '35cb4b105e28bf34ed192a33cf23dc834e90492d9d7e8467a699885cf12b0e89  /tmp/kernel.apk' | sha256sum -c - && \
    tar -xzf /tmp/kernel.apk -C / boot/vmlinuz-virt && rm /tmp/kernel.apk
