# syntax=docker/dockerfile:1

# ---- Etap 1: builder -------------------------------------------------------
FROM ubuntu:24.04 AS builder

# GoogleTest nie jest tu potrzebny: testy są wyłączone (-DHTTPD_BUILD_TESTS=OFF),
# a find_package(GTest) jest wołane tylko przy włączonych testach.
RUN apt-get update \
 && apt-get install -y --no-install-recommends cmake build-essential \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /src
# Najpierw CMakeLists.txt, potem źródła: zmiana kodu nie unieważnia warstwy z apt.
COPY CMakeLists.txt ./
COPY include include
COPY src src

# Release, bez testów i spike'ów. libstdc++/libgcc linkowane statycznie, więc obraz
# uruchomieniowy potrzebuje tylko libc (ta sama wersja: oba etapy to ubuntu:24.04).
RUN cmake -S . -B build \
        -DCMAKE_BUILD_TYPE=Release \
        -DHTTPD_BUILD_TESTS=OFF \
        -DHTTPD_BUILD_SPIKES=OFF \
        -DCMAKE_EXE_LINKER_FLAGS="-static-libstdc++ -static-libgcc" \
 && cmake --build build --parallel --target httpd \
 && strip build/httpd

# ---- Etap 2: runner --------------------------------------------------------
# Ten sam system co builder, a nie debian:bookworm-slim: binarka zbudowana na glibc 2.39
# (std::strtoul linkuje się do __isoc23_strtoul, GLIBC_2.38) nie uruchomi się na glibc 2.36.
FROM ubuntu:24.04 AS runner

# Proces bez uprawnień roota (port 8080 > 1024, więc root nie jest potrzebny).
RUN useradd --system --no-create-home --shell /usr/sbin/nologin httpd

COPY --from=builder /src/build/httpd /usr/local/bin/httpd

USER httpd
EXPOSE 8080

# Forma exec: httpd jest PID 1 i dostaje SIGTERM od `docker stop` (zamyka się czysto).
# Argumenty można nadpisać: docker run <obraz> --port 9000 --workers 8
ENTRYPOINT ["/usr/local/bin/httpd"]
CMD ["--port", "8080", "--workers", "4"]
