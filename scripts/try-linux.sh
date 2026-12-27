#!/bin/sh
# Runs the packed command line in containers that have nothing installed: `sh scripts/try-linux.sh ARCHIVE`.
set -eu
archive=$(realpath "$1")
for system in ubuntu:24.04 debian:13-slim fedora:42; do
  echo "$system"
  docker run --rm --network none --volume "$archive:/quarry.tar.gz:ro" "$system" sh -c '
    set -eu
    mkdir /try && tar -xzf /quarry.tar.gz -C /try --strip-components=1 && cd /try
    ./quarry --version
    ./quarry music.qry --sample -c "create table one as select count(*) as plays from plays" > /dev/null
    ./quarry music.qry --format csv --threads 4 --memory 1MB -c "select plays from one"'
done
