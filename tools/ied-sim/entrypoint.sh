#!/bin/sh
# Starts every simulator server and exits when any of them stops.
#
#   10102  server_example_basic_io       GGIO, reports, controls, files
#   10103  server_example_control        all control models (direct, SBO, enhanced security)
#   10104  server_example_sg             setting groups
#   10105  server_example_files          file services
#   10106  server_example_password_auth  ACSE password authentication
#   3782   tls_server_example            MMS over TLS (its port is fixed; needs gen-test-pki.sh output in tls/)
#
# Binaries and working directory can be overridden for running outside the container:
#   SIM_BIN=build/sim/bin SIM_HOME=/tmp/ied-sim tools/ied-sim/entrypoint.sh
set -eu

bin=${SIM_BIN:-/opt/ied-sim/bin}
home=${SIM_HOME:-/opt/ied-sim}
cd "$home"

pids=""
start() {
  name=$1; shift
  "$bin/$name" "$@" > "$home/$name.log" 2>&1 &
  pids="$pids $!"
  echo "started $name $*"
}

start server_example_basic_io 10102
start server_example_control 10103
start server_example_sg 10104
start server_example_files 10105
start server_example_password_auth 10106
if [ -f "$home/tls/root_CA1.pem" ]; then
  (cd "$home/tls" && exec "$bin/tls_server_example" > "$home/tls_server_example.log" 2>&1) &
  pids="$pids $!"
  echo "started tls_server_example 3782"
fi

trap 'kill $pids 2>/dev/null; exit 0' INT TERM
while :; do
  for p in $pids; do
    if ! kill -0 "$p" 2>/dev/null; then
      echo "a simulator server stopped; see $home/*.log" >&2
      kill $pids 2>/dev/null
      exit 1
    fi
  done
  sleep 2
done
