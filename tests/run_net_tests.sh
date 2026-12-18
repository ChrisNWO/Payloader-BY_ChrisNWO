#!/bin/sh
# HTTPS client + catalog end-to-end tests (run by `make test` from build/test).
# Local CA, test HTTPS server on 127.0.0.1:18080/18443-18446.
set -e
T=$(cd ../../tests && pwd)      # project tests/
S=$(cd ../../src && pwd)        # project src/
B=$(cd .. && pwd)               # build/
M=$B/mbedtls-pc
ML="$M/library/libmbedtls.a $M/library/libmbedx509.a $M/library/libmbedcrypto.a"
rm -rf net && mkdir -p net/www && cd net
sh $T/net_certs.sh
python3 $T/net_expired.py
python3 $T/net_server.py $T/catalog_sample.json "$(pwd)/www" > srv.log 2>&1 &
SRV=$!
trap 'kill $SRV 2>/dev/null' EXIT
for i in 1 2 3 4 5 6 7 8 9 10; do grep -q ready srv.log 2>/dev/null && break; sleep 0.5; done
gcc -DPREVIEW -O1 -g -fsanitize=address,undefined -Wall -Werror -I$S -I$M/include \
    -o nettest $T/test_net.c $S/pl_net.c $ML -lpthread
ASAN_OPTIONS=detect_leaks=1 ./nettest ca.pem > net.out 2>&1 || { cat net.out; exit 1; }
tail -1 net.out
gcc -DPREVIEW -O1 -g -fsanitize=address,undefined -I$S -I$M/include -o cattest \
    $T/test_catalog.c $S/img.c $B/pc_assets.c $S/pl_net.c $ML -lpthread -w
ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 ./cattest ca.pem "$T/catalog_sample.json" > cat.out 2>&1 || { cat cat.out; exit 1; }
tail -1 cat.out
