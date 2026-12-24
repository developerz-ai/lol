# vcpkg's own arm64-linux triplet plus one section per function and object in every dependency, so the
# release link (--gc-sections) drops what lol never calls inside OpenSSL's and SQLite's files.
# Used by ci/build-musl.sh only. The other arch's file repeats this one: vcpkg hashes the triplet
# file itself, so a shared include would not rebuild the packages when it changes.
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Linux)
set(VCPKG_BUILD_TYPE release)
set(VCPKG_C_FLAGS "-ffunction-sections -fdata-sections")
set(VCPKG_CXX_FLAGS "-ffunction-sections -fdata-sections")
# C that no exception goes through: OpenSSL's and SQLite's callbacks into lol do not throw. Their
# unwind tables are 0.3 MiB nothing reads. md4c and isocline keep theirs.
if(PORT MATCHES "^(openssl|sqlite3)$")
  string(APPEND VCPKG_C_FLAGS " -fno-asynchronous-unwind-tables -fno-unwind-tables")
endif()
# OpenSSL without what a TLS client over TCP cannot reach: QUIC, DTLS, SRP, S/MIME, CMP, time stamps,
# the legacy ciphers and digests, DSA, the post-quantum signatures no CA issues, and TLS 1.0's
# multi-block CBC assembly. ML-KEM stays: servers negotiate X25519MLKEM768 today.
if(PORT STREQUAL "openssl")
  set(VCPKG_CONFIGURE_MAKE_OPTIONS
    no-quic no-dtls no-srtp no-srp no-cms no-cmp no-ts no-ct no-legacy no-multiblock no-ssl-trace
    no-aria no-bf no-camellia no-cast no-idea no-md4 no-mdc2 no-rc2 no-rc4 no-seed no-whirlpool
    no-sm2 no-sm3 no-sm4 no-gost no-argon2 no-scrypt no-siphash no-siv no-ocb no-ec2m
    no-dsa no-ml-dsa no-slh-dsa)
endif()
