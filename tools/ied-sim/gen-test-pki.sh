#!/bin/sh
# Generates a throwaway PKI for the TLS simulator and the integration tests. The file names
# are the ones libIEC61850's tls_server_example loads from its working directory.
# The output contains private keys: keep it in the build tree, never commit it.
#
#   tools/ied-sim/gen-test-pki.sh build/test-pki
set -eu

out=${1:?usage: gen-test-pki.sh DIR}
mkdir -p "$out"
cd "$out"

if [ -f client_CA1_1.pem ] && openssl x509 -in client_CA1_1.pem -noout -checkend 86400 >/dev/null 2>&1; then
  exit 0
fi

subj="/O=iec61850d test PKI"
openssl req -x509 -newkey rsa:2048 -nodes -days 30 -keyout root_CA1.key -out root_CA1.pem \
  -subj "$subj/CN=test root CA" 2>/dev/null
for name in server_CA1_1 client_CA1_1 client_CA1_2; do
  openssl req -newkey rsa:2048 -nodes -keyout "$name.key" -out "$name.csr" -subj "$subj/CN=$name" 2>/dev/null
  openssl x509 -req -days 30 -in "$name.csr" -CA root_CA1.pem -CAkey root_CA1.key -CAcreateserial \
    -out "$name.pem" 2>/dev/null
done
rm -f ./*.csr ./*.srl root_CA1.key
chmod 644 ./*.key
echo "test PKI written to $out"
