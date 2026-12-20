# IED simulator for development and CI: libIEC61850's example servers, one per port.
# Build from the repository root (the context needs third_party/):
#   docker build -f tools/ied-sim/Dockerfile -t iec61850-ied-sim .
#   tools/ied-sim/gen-test-pki.sh build/test-pki
#   docker run --rm -p 10102-10106:10102-10106 -p 3782:3782 \
#     -v "$PWD/build/test-pki:/opt/ied-sim/tls:ro" iec61850-ied-sim
# The TLS server only starts when a PKI is mounted at /opt/ied-sim/tls.
FROM ubuntu:24.04 AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends cmake ninja-build gcc g++ libc6-dev \
 && rm -rf /var/lib/apt/lists/*
COPY third_party/libiec61850 /src/libiec61850
COPY third_party/mbedtls /src/libiec61850/third_party/mbedtls/mbedtls-3.6.0
RUN cmake -S /src/libiec61850 -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_EXAMPLES=ON \
 && cmake --build /build --target server_example_basic_io server_example_control server_example_sg \
      server_example_files server_example_password_auth tls_server_example

FROM ubuntu:24.04
WORKDIR /opt/ied-sim
COPY --from=build /build/examples/server_example_basic_io/server_example_basic_io \
                  /build/examples/server_example_control/server_example_control \
                  /build/examples/server_example_setting_groups/server_example_sg \
                  /build/examples/server_example_files/server_example_files \
                  /build/examples/server_example_password_auth/server_example_password_auth \
                  /build/examples/tls_server_example/tls_server_example \
                  bin/
COPY tools/ied-sim/vmd-filestore/ vmd-filestore/
COPY tools/ied-sim/entrypoint.sh ./
RUN chmod +x entrypoint.sh
EXPOSE 10102 10103 10104 10105 10106 3782
ENTRYPOINT ["/opt/ied-sim/entrypoint.sh"]
