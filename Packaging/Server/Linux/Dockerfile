FROM debian:bookworm-slim@sha256:c67e92c8099ba22853ab4cfda7cfb494d253d6012ca82dee98ba8976772af018 AS base
ARG SOURCE_DATE_EPOCH=1794960000
ENV SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH}
# Signed snapshot repositories fix the complete transitive Debian dependency set.
RUN rm -f /etc/apt/sources.list.d/debian.sources && \
    printf '%s\n' \
      'deb [check-valid-until=no] http://snapshot.debian.org/archive/debian/20261118T000000Z/ bookworm main' \
      'deb [check-valid-until=no] http://snapshot.debian.org/archive/debian-security/20261118T000000Z/ bookworm-security main' > /etc/apt/sources.list

FROM base AS builder
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates cmake curl g++ libargon2-dev libsqlite3-dev libssl-dev make p7zip-full
WORKDIR /build
RUN curl --fail --location --retry 4 --output boost.7z https://archives.boost.io/release/1.91.0/source/boost_1_91_0.7z && \
    echo '9446c37fd86fecd95254ebe5d368a66ef9b09cec4592b2746979076657e24e65  boost.7z' | sha256sum -c - && \
    7z x -bd boost.7z 'boost_1_91_0/boost/*' 'boost_1_91_0/LICENSE_1_0.txt' >/dev/null
COPY Services/Hub /src/Services/Hub
RUN cmake -S /src/Services/Hub -B /build/hub -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=Release -DHUB_BOOST_INCLUDE_DIR=/build/boost_1_91_0 && \
    cmake --build /build/hub --parallel 2 && strip /build/hub/lanremote-hub

FROM base AS hub
RUN apt-get update && apt-get install -y --no-install-recommends libargon2-1 libsqlite3-0 libssl3 libstdc++6 && \
    rm -rf /var/lib/apt/lists/* /var/log/apt/* /var/log/dpkg.log
COPY --from=builder /build/hub/lanremote-hub /usr/local/bin/lanremote-hub
COPY --from=builder /build/boost_1_91_0/LICENSE_1_0.txt /usr/share/doc/lanremote-hub/boost-license.txt
USER 65534:65534
ENTRYPOINT ["/usr/local/bin/lanremote-hub"]

FROM base AS coturn
RUN apt-get update && apt-get install -y --no-install-recommends coturn && \
    rm -rf /var/lib/apt/lists/* /var/log/apt/* /var/log/dpkg.log
USER 65534:65534
ENTRYPOINT ["/usr/bin/turnserver"]

