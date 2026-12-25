#!/bin/sh
# make.sh VERSION OUT.tar.gz - package "boosteroid" for xreal-installer (paths from /usrdata).
set -eu
here=$(cd "$(dirname "$0")/.." && pwd); s=$(mktemp -d); p=$s/root
mkdir -p "$p/pkg" "$p/opt/bin" "$p/opt/packages/boosteroid"
echo boosteroid > "$p/pkg/ID"; echo "$1" > "$p/pkg/VERSION"; : > "$p/pkg/conffiles"
install -m 755 "$here/dist/xreal-boosteroid" "$p/opt/bin/xreal-boosteroid"
install -m 644 "$here/device/app.conf" "$p/opt/packages/boosteroid/app.conf"
( cd "$p" && tar czf "$2" --owner=0 --group=0 pkg opt ); rm -rf "$s"
