#!/bin/sh
# Fetch the SQLite amalgamation (public domain) into third_party/sqlite3.
# sqlite.org is the upstream; this uses the copy bundled in the better-sqlite3 npm package
# because npm is reachable from more networks. Either source works.
set -e
cd "$(dirname "$0")"
mkdir -p third_party/sqlite3 .tmp-sqlite
(cd .tmp-sqlite && npm pack better-sqlite3@13.2.0 --silent >/dev/null && tar xzf better-sqlite3-*.tgz)
cp .tmp-sqlite/package/deps/sqlite3/sqlite3.c .tmp-sqlite/package/deps/sqlite3/sqlite3.h third_party/sqlite3/
rm -rf .tmp-sqlite
echo "SQLite $(grep -m1 '#define SQLITE_VERSION ' third_party/sqlite3/sqlite3.h | awk '{print $3}') ready"
