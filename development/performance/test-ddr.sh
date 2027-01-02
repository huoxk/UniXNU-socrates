set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm "$tmp"/*.o "$tmp"/test 2>/dev/null || true; rmdir "$tmp"' EXIT
pkg=../../package
/usr/bin/clang -c "$pkg/QcomQmp.c" -o "$tmp/qmp.o"
/usr/bin/clang++ -std=c++17 -Wall -Werror -I"$pkg" test-ddr.cpp "$tmp/qmp.o" -o "$tmp/test"
"$tmp/test"
echo PASS DDR sync payload, gating, busy mailbox, ACK, timeout and late completion
