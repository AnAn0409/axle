#!/usr/bin/env bash
# mTLS smoke test (CI, AXLE_WITH_TLS build). Generates a throwaway CA + server +
# client certs, runs axle_host + lamps_plugin with TLS/mTLS config, verifies a client-cert
# request succeeds. Requires openssl + ./build/lamps_plugin.so built with -DAXLE_WITH_TLS=ON.
set -euo pipefail
cd "$(dirname "$0")/../.."
D=$(mktemp -d)

openssl req -x509 -newkey rsa:2048 -nodes -keyout "$D/ca.key" -out "$D/ca.crt" \
  -days 2 -subj "/CN=axle-test-ca" 2>/dev/null
openssl req -newkey rsa:2048 -nodes -keyout "$D/server.key" -out "$D/server.csr" \
  -subj "/CN=localhost" -addext "subjectAltName=DNS:localhost,IP:127.0.0.1" 2>/dev/null
openssl x509 -req -in "$D/server.csr" -CA "$D/ca.crt" -CAkey "$D/ca.key" \
  -CAcreateserial -out "$D/server.crt" -days 2 \
  -extfile <(printf "subjectAltName=DNS:localhost,IP:127.0.0.1") 2>/dev/null
openssl req -newkey rsa:2048 -nodes -keyout "$D/client.key" -out "$D/client.csr" \
  -subj "/CN=axle-client" 2>/dev/null
openssl x509 -req -in "$D/client.csr" -CA "$D/ca.crt" -CAkey "$D/ca.key" \
  -CAcreateserial -out "$D/client.crt" -days 2 2>/dev/null

cat > "$D/axle.json" <<EOF
{ "transports": [ { "bind": "127.0.0.1", "port": 18443 } ],
  "admin": { "enabled": false },
  "plugins": [ "./build/lamps_plugin.so" ],
  "tls": { "cert": "$D/server.crt", "key": "$D/server.key", "client_ca": "$D/ca.crt" } }
EOF

./build/axle_host --config "$D/axle.json" & SRV=$!
trap 'kill "$SRV" 2>/dev/null||true' EXIT
sleep 1

code=$(curl -s -o /dev/null -w '%{http_code}' --cacert "$D/ca.crt" \
  --cert "$D/client.crt" --key "$D/client.key" -H "Authorization: Bearer lamp-secret" https://localhost:18443/lamps/1 || echo 000)
echo "mTLS (with client cert) status=$code"
if [ "$code" = 200 ]; then echo "tls_smoke: PASS"; else echo "tls_smoke: FAIL"; exit 1; fi
