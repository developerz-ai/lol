# vcpkg's own arm64-linux triplet plus one section per function and object in every dependency, so the
# release link (--gc-sections) drops what lol never calls inside OpenSSL's and SQLite's files. Every
# Linux build uses it (dev, CI and release). The other arch's file repeats this one: vcpkg hashes the
# triplet file itself, so a shared include would not rebuild the packages when it changes.
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Linux)
set(VCPKG_BUILD_TYPE release)
set(VCPKG_C_FLAGS "-ffunction-sections -fdata-sections")
set(VCPKG_CXX_FLAGS "-ffunction-sections -fdata-sections")
# C that no exception goes through: OpenSSL's and SQLite's callbacks into lol do not throw. Their
# unwind tables are 0.3 MiB nothing reads. md4c and isocline keep theirs.
# Both at -Os: vcpkg builds a release at -O3, where SQLite is 1.3 MiB instead of 0.6 and OpenSSL's C
# 0.8 MiB more; the assembler (AES-GCM, ChaCha20, SHA-2, P-256, X25519) is the same. The price, in
# instructions: opening lol.db 2 %, a TLS handshake 20 % (1.1 M, about 0.3 ms), saving a message 20 %
# (3,300). Nothing else is: what runs on each streamed chunk (Boost.JSON, md4c) keeps its speed.
if(PORT MATCHES "^(openssl|sqlite3)$")
  string(APPEND VCPKG_C_FLAGS " -fno-asynchronous-unwind-tables -fno-unwind-tables")
  set(VCPKG_CMAKE_CONFIGURE_OPTIONS "-DCMAKE_C_FLAGS_RELEASE=-Os -DNDEBUG")
endif()
# OpenSSL without what a TLS 1.2+ client over TCP cannot reach: QUIC, DTLS, TLS 1.0 and 1.1, SRP, NPN,
# compression, S/MIME, CMP, OCSP and its HTTP client, time stamps, engines and other loadable modules,
# the legacy ciphers and digests, DSA, the post-quantum signatures no CA issues, and TLS 1.0's
# multi-block CBC assembly. ML-KEM stays: servers negotiate X25519MLKEM768 today.
if(PORT STREQUAL "openssl")
  set(VCPKG_CONFIGURE_MAKE_OPTIONS
    no-quic no-dtls no-srtp no-srp no-cms no-cmp no-ts no-ct no-legacy no-multiblock no-ssl-trace
    no-aria no-bf no-camellia no-cast no-idea no-md4 no-mdc2 no-rc2 no-rc4 no-seed no-whirlpool
    no-sm2 no-sm3 no-sm4 no-gost no-argon2 no-scrypt no-siphash no-siv no-ocb no-ec2m
    no-dsa no-ml-dsa no-slh-dsa
    no-tls1 no-tls1_1 no-nextprotoneg no-comp no-ocsp no-http no-engine no-dso no-ui-console
    no-des no-blake2 no-rmd160)
endif()
