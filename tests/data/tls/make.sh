#!/bin/sh
# Regenerates the test certificates. They are for the TLS tests only: the
# keys are public in this repository, so nothing may ever trust this CA.
# Valid for 100 years, so the tests don't start failing on a date.
set -eu
cd "$(dirname "$0")"
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 36500 \
  -subj "/CN=bridge test CA" -keyout ca.key -out ca.pem
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 36500 \
  -subj "/CN=other test CA" -keyout /dev/null -out other-ca.pem
# server: for the address the tests connect to. other-host: signed by the
# same CA, but for another host, which a client must refuse just the same.
for cert in server:IP:127.0.0.1 other-host:DNS:other.example; do
  name=${cert%%:*}
  openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes \
    -subj "/CN=$name" -keyout "$name.key" -out "$name.csr"
  printf 'subjectAltName = %s\nextendedKeyUsage = serverAuth\n' "${cert#*:}" |
    openssl x509 -req -in "$name.csr" -CA ca.pem -CAkey ca.key -CAcreateserial -days 36500 \
      -extfile /dev/stdin -out "$name.pem"
  rm "$name.csr"
done
rm ca.key ca.srl
