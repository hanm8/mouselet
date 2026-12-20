#!/bin/bash
# Create the self-signed code-signing identity "Mouselet Local Signing" in the login keychain.
# DESIGN.md section 8.4. Run once, by hand: it changes your login keychain.
# A stable signing identity keeps the Input Monitoring / Accessibility grants across rebuilds.
# The first `make` that signs with it shows a keychain prompt: choose "Always Allow".
set -euo pipefail

NAME="Mouselet Local Signing"
KEYCHAIN="$HOME/Library/Keychains/login.keychain-db"
OPENSSL=/usr/bin/openssl

if security find-identity -p codesigning 2>/dev/null | grep -q "\"$NAME\""; then
    echo "Identity \"$NAME\" already exists; nothing to do."
    exit 0
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
chmod 700 "$tmp"

cat > "$tmp/req.cnf" <<EOF
[req]
distinguished_name = dn
x509_extensions    = ext
prompt             = no
[dn]
CN = $NAME
[ext]
basicConstraints = critical,CA:false
keyUsage         = critical,digitalSignature
extendedKeyUsage = critical,codeSigning
EOF

"$OPENSSL" req -x509 -newkey rsa:2048 -nodes -days 3650 \
    -config "$tmp/req.cnf" -keyout "$tmp/key.pem" -out "$tmp/cert.pem" 2>/dev/null

pw=$("$OPENSSL" rand -hex 16)
"$OPENSSL" pkcs12 -export -name "$NAME" -inkey "$tmp/key.pem" -in "$tmp/cert.pem" \
    -out "$tmp/id.p12" -passout "pass:$pw"

security import "$tmp/id.p12" -k "$KEYCHAIN" -P "$pw" -T /usr/bin/codesign

echo "Created \"$NAME\". Rebuild with: make clean && make"
