#!/bin/sh
# Runs the packed command line in containers that have nothing installed: `sh scripts/try-linux.sh ARCHIVE`.
set -eu
archive=$(realpath "$1")
version=$(sed -n 's/^project(quarry VERSION \([^ )]*\).*/\1/p' "$(dirname "$0")/../CMakeLists.txt")
for system in ubuntu:24.04 debian:13-slim fedora:42; do
  docker run --rm --network none --volume "$archive:/quarry.tar.gz:ro" --env "VERSION=$version" "$system" sh -c '
    set -eu
    is() {
      test "$1" = "$2" || { echo "\"$1\" instead of \"$2\"" >&2; exit 1; }
    }
    mkdir /try && tar -xzf /quarry.tar.gz -C /try --strip-components=1 && cd /try
    is "$(./quarry --version)" "quarry $VERSION"
    ./quarry music.qry --sample -c "create table one as select count(*) as plays from plays" > /dev/null
    is "$(./quarry music.qry --format csv --threads 4 --memory 1MB -c "select plays from one")" "plays
600000"
    # A sort that writes to files loses no row.
    is "$(./quarry music.qry --format csv --threads 4 --memory 1MB -c "select count(*) as c, sum(listeners) as s from
      (select * from plays order by listeners, track_id limit 600000) x")" "$(./quarry music.qry --format csv \
      -c "select count(*) as c, sum(listeners) as s from plays")"'
  echo "$system: ok"
done
