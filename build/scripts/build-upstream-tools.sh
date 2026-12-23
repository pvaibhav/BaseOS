# shellcheck shell=sh
# Sourced by build-tools.sh when the upstream inputs change.
: "${tools_image:?run build-tools.sh}"
rm -rf "${TOOLS:?}/licenses"
mkdir -p "$TOOLS/licenses"

docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_AARCH64" -v "$TOOLS":/out "$tools_image" sh -euc '
  cp /bin/busybox.static /out/busybox

  cd /tmp
  curl -fsSLO https://matt.ucc.asn.au/dropbear/releases/dropbear-2024.85.tar.bz2
  tar xf dropbear-2024.85.tar.bz2
  cd dropbear-2024.85
  ./configure --enable-static --disable-lastlog --disable-wtmp >/dev/null
  make -j"$(nproc)" PROGRAMS="dropbear dropbearkey dbclient scp" MULTI=1 >/dev/null
  cp dropbearmulti /out/dropbearmulti
  mkdir -p /out/licenses/dropbear
  cp LICENSE /out/licenses/dropbear/LICENSE
  chmod 755 /out/busybox /out/dropbearmulti
'

# bash: static GNU Bash 5.2 so hardcoded #!/bin/bash scripts (such as
# PortMaster ports and frontend helpers) work directly on read-only / without
# overlayfs hacks; /bin/sh remains BusyBox ash for all BaseOS scripts.
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_AARCH64" -v "$TOOLS":/out "$tools_image" sh -euc '
  BASH_VERSION=5.2.37
  BASH_SHA256=9599b22ecd1d5787ad7d3b7bf0c59f312b3396d1e281175dd1f8a4014da621ff
  cd /tmp
  wget -q "https://ftp.gnu.org/gnu/bash/bash-$BASH_VERSION.tar.gz"
  echo "$BASH_SHA256  bash-$BASH_VERSION.tar.gz" | sha256sum -c -
  tar xf "bash-$BASH_VERSION.tar.gz"
  cd "bash-$BASH_VERSION"
  ./configure --without-bash-malloc --disable-nls --enable-static-link \
    CFLAGS="-O2" LDFLAGS="-static" >/dev/null
  make -j"$(nproc)" >/dev/null
  strip bash
  cp bash /out/bash
  mkdir -p /out/licenses/bash
  cp COPYING /out/licenses/bash/COPYING
  chmod 755 /out/bash
'

# curl: NextUI's HTTP layer invokes the CLI for RetroAchievements. Build it in
# a clean container so it cannot inherit configure state from another tool.
# The pinned static binary carries no StockMod or frontend ABI dependency.
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_AARCH64" -v "$TOOLS":/out "$tools_image" sh -euc '
  CURL_VERSION=8.21.0
  CURL_SHA256=aa1b66a70eace83dc624508745646c08ae561de512ab403adffb93ac87fc72e6
  cd /tmp
  wget -q "https://curl.se/download/curl-$CURL_VERSION.tar.xz"
  echo "$CURL_SHA256  curl-$CURL_VERSION.tar.xz" | sha256sum -c -
  tar xf "curl-$CURL_VERSION.tar.xz"
  cd "curl-$CURL_VERSION"
  ./configure \
    --disable-shared --enable-static --with-openssl --with-zlib \
    --without-libpsl --without-brotli --without-zstd --without-libidn2 \
    --without-nghttp2 --disable-ldap --disable-ldaps --disable-rtsp \
    --disable-dict --disable-telnet --disable-tftp --disable-pop3 \
    --disable-imap --disable-smb --disable-smtp --disable-gopher \
    --disable-mqtt --disable-manual >/dev/null
  make -j"$(nproc)" LDFLAGS=-all-static >/dev/null
  strip src/curl
  cp src/curl /out/curl
  mkdir -p /out/licenses/curl
  cp COPYING /out/licenses/curl/COPYING
  cp /etc/ssl/certs/ca-certificates.crt /out/ca-certificates.crt
  chmod 755 /out/curl
'

# e2fsck: the vendor initramfs used to check the root filesystem on every boot.
# BaseOS boots without it, so baseos-init runs this checker itself, and only when the
# filesystem carries recorded errors. Built alone and static; nothing else from
# e2fsprogs ships.
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_AARCH64" -v "$TOOLS":/out "$tools_image" sh -euc '
  E2FS_VERSION=1.47.2
  E2FS_SHA256=08242e64ca0e8194d9c1caad49762b19209a06318199b63ce74ae4ef2d74e63c
  cd /tmp
  wget -q "https://mirrors.edge.kernel.org/pub/linux/kernel/people/tytso/e2fsprogs/v$E2FS_VERSION/e2fsprogs-$E2FS_VERSION.tar.xz"
  echo "$E2FS_SHA256  e2fsprogs-$E2FS_VERSION.tar.xz" | sha256sum -c -
  tar xf "e2fsprogs-$E2FS_VERSION.tar.xz"
  cd "e2fsprogs-$E2FS_VERSION"
  ./configure --disable-nls --disable-debugfs --disable-imager --disable-resizer \
    --disable-defrag --disable-uuidd --disable-fuse2fs --disable-e2initrd-helper \
    --disable-mmp --disable-tdb --disable-fsck LDFLAGS=-static >/dev/null
  make -j"$(nproc)" libs >/dev/null 2>&1
  make -j"$(nproc)" -C e2fsck e2fsck >/dev/null 2>&1
  strip e2fsck/e2fsck
  cp e2fsck/e2fsck /out/e2fsck
  mkdir -p /out/licenses/e2fsprogs
  cp NOTICE /out/licenses/e2fsprogs/NOTICE
  chmod 755 /out/e2fsck
'

# sftp-server: dropbear 2024.85 ships the sftp subsystem execing
# SFTPSERVER_PATH=/usr/libexec/sftp-server, so the transport (owned by dropbear)
# hands each sftp session to this OpenSSH helper. It needs no crypto of its own,
# so build it without OpenSSL and without zlib for a small static binary.
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_AARCH64" -v "$TOOLS":/out "$tools_image" sh -euc '
  OPENSSH_VERSION=10.4p1
  OPENSSH_SHA256=ef6026dd2aea8d56059638d5d3262902c892ceba9f88395835e0d06d3fb63238
  cd /tmp
  wget -q "https://cdn.openbsd.org/pub/OpenBSD/OpenSSH/portable/openssh-$OPENSSH_VERSION.tar.gz"
  echo "$OPENSSH_SHA256  openssh-$OPENSSH_VERSION.tar.gz" | sha256sum -c -
  tar xf "openssh-$OPENSSH_VERSION.tar.gz"
  cd "openssh-$OPENSSH_VERSION"
  ./configure --without-openssl --without-zlib --without-pam LDFLAGS=-static >/dev/null
  make sftp-server >/dev/null
  strip sftp-server
  cp sftp-server /out/sftp-server
  mkdir -p /out/licenses/openssh
  cp LICENCE /out/licenses/openssh/LICENCE
  chmod 755 /out/sftp-server
'

# ewdbd: e-waste debug bridge (BrandonKowalski/ewdb). Drop-in replacement for
# adbd speaking current adb protocol (shell v2, exec, sync, forward/reverse)
# over USB FunctionFS only (no network listener), plus bundled tools (getprop,
# logcat, input, screencap, bugreportz). Pure Go, static, zero libc dependency;
# built from a pinned commit archive using its vendored modules (GOPROXY=off).
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
  -v "$TOOLS":/out "$BASEOS_GO_IMAGE" sh -euc '
  EWDB_COMMIT=d093294b176ad017a7ba5c80c083cffb27cb39b9
  EWDB_SHA256=b1e07f213af638f3b87eceae20958e3f4f005d8c4233b9d9a58afafce3489966
  cd /tmp
  wget -q -O "ewdb-$EWDB_COMMIT.tar.gz" \
    "https://github.com/BrandonKowalski/ewdb/archive/$EWDB_COMMIT.tar.gz"
  echo "$EWDB_SHA256  ewdb-$EWDB_COMMIT.tar.gz" | sha256sum -c -
  tar xf "ewdb-$EWDB_COMMIT.tar.gz"
  cd "ewdb-$EWDB_COMMIT"
  GOPROXY=off CGO_ENABLED=0 GOOS=linux GOARCH=arm64 \
    go build -mod=vendor -trimpath -buildvcs=false -ldflags="-s -w -buildid=" \
      -o /out/ewdbd ./cmd/ewdbd
  mkdir -p /out/licenses/ewdb
  cp LICENSE NOTICE /out/licenses/ewdb/
  chmod 755 /out/ewdbd
'

# avahi-daemon: fully static (musl), without D-Bus. Runtime configuration limits
# publishing to the WiFi hostname/address records; no static service definitions
# are shipped. Build just libdaemon's library: its legacy tests need glibc headers.
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_AARCH64" \
  -v "$TOOLS":/out "$tools_image" sh -euc '

  LIBDAEMON_VERSION=0.14
  LIBDAEMON_SHA256=fd23eb5f6f986dcc7e708307355ba3289abe03cc381fc47a80bca4a50aa6b834
  cd /tmp
  wget -q "https://0pointer.de/lennart/projects/libdaemon/libdaemon-$LIBDAEMON_VERSION.tar.gz"
  echo "$LIBDAEMON_SHA256  libdaemon-$LIBDAEMON_VERSION.tar.gz" | sha256sum -c -
  tar xf "libdaemon-$LIBDAEMON_VERSION.tar.gz"
  cd "libdaemon-$LIBDAEMON_VERSION"
  # The 2008-era config.guess cannot parse a modern kernel release string.
  ./configure --build=aarch64-unknown-linux-gnu \
    --disable-shared --enable-static --prefix=/usr >/dev/null
  make -C libdaemon -j"$(nproc)" >/dev/null
  make -C libdaemon install >/dev/null
  mkdir -p /out/licenses/libdaemon
  cp LICENSE /out/licenses/libdaemon/LICENSE

  AVAHI_VERSION=0.8
  AVAHI_SHA256=060309d7a333d38d951bc27598c677af1796934dbd98e1024e7ad8de798fedda
  cd /tmp
  curl -fsSL --connect-timeout 10 -o "avahi-$AVAHI_VERSION.tar.gz" \
    "https://github.com/lathiat/avahi/releases/download/v$AVAHI_VERSION/avahi-$AVAHI_VERSION.tar.gz" ||
    curl -fsSL --connect-timeout 10 -o "avahi-$AVAHI_VERSION.tar.gz" \
      "https://deb.debian.org/debian/pool/main/a/avahi/avahi_${AVAHI_VERSION}.orig.tar.gz"
  echo "$AVAHI_SHA256  avahi-$AVAHI_VERSION.tar.gz" | sha256sum -c -
  tar xf "avahi-$AVAHI_VERSION.tar.gz"
  cd "avahi-$AVAHI_VERSION"
  ./configure --build=aarch64-unknown-linux-gnu \
    --prefix=/usr --sysconfdir=/etc --localstatedir=/var \
    --disable-dbus --disable-glib --disable-gobject --disable-gtk3 \
    --disable-qt4 --disable-qt5 \
    --disable-python --disable-python-dbus --disable-pygobject \
    --disable-gdbm \
    --disable-manpages --disable-doxygen-doc --disable-xmltoman \
    --disable-compat-howl --disable-compat-libdns_sd \
    --disable-shared --enable-static \
    --with-distro=none \
    LIBDAEMON_CFLAGS=-I/usr/include \
    LIBDAEMON_LIBS=-ldaemon >/dev/null
  make -j"$(nproc)" >/dev/null
  # libtool eats a bare -static on program links; relink the daemon fully
  # static so it carries no runtime library dependencies.
  touch avahi-daemon/main.c
  make -C avahi-daemon LDFLAGS=-all-static avahi-daemon >/dev/null
  strip avahi-daemon/avahi-daemon
  cp avahi-daemon/avahi-daemon /out/avahi-daemon
  mkdir -p /out/licenses/avahi
  cp LICENSE /out/licenses/avahi/LICENSE
  chmod 755 /out/avahi-daemon
'
