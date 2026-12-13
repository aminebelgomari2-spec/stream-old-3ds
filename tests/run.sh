#!/bin/sh
# Test de bout en bout sur macOS (utilise par GitHub Actions). Il faut : brew install jpeg-turbo
set -e
cd "$(dirname "$0")/.."
J=$(brew --prefix jpeg-turbo)
mac/build.sh
cc -O2 -Wall -I"$J/include" tests/client_test.c source/codec.c -L"$J/lib" -lturbojpeg -o client_test
export HOME=$(mktemp -d)
./mac/stream3ds-mac --test --code 4321 > server.log 2>&1 &
PID=$!
trap 'kill $PID 2>/dev/null || true' EXIT
sleep 2
./client_test || { cat server.log; exit 1; }
sleep 1
cat server.log
grep -q "TOUCHE space bas" server.log
grep -q "TOUCHE space haut" server.log
grep -q "^SOURIS " server.log
grep -q "Commandes de la 3DS bien recues" server.log
echo "OK : images, code, touches et souris"
