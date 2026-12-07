#!/bin/sh
# Build the pinned test server in a new directory; do not install system-wide.
set -eu
[ "$#" -eq 1 ] || { echo 'Usage: sh tools/prepare_postgres.sh NEW_BUILD_DIRECTORY' >&2; exit 2; }
mkdir -- "$1"
cd -- "$1"
version=18.7
archive=postgresql-$version.tar.bz2
curl --proto '=https' --proto-redir '=https' --fail --silent --show-error --location \
  --max-time 120 "https://ftp.postgresql.org/pub/source/v$version/$archive" -o "$archive"
printf '%s  %s\n' '441dfae4280cae3e0425e5f876f80559fb0731c140f1aae22b3e5a54d0411bfd' "$archive" | sha256sum --check
root=$PWD
tar -xjf "$archive"
cd "postgresql-$version"
./configure --prefix="$root/prefix" --without-icu --without-readline --without-zlib \
  --without-gssapi --without-ldap --without-pam --without-systemd --without-libxml
make -j3
make install
"$root/prefix/bin/postgres" --version