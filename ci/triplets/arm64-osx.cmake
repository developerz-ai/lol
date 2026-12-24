# vcpkg's own arm64-osx triplet plus lol's minimum macOS and what ci/triplets/arm64-linux.cmake adds:
# one section per function and object, so the release link (-dead_strip) drops what lol never calls,
# and OpenSSL without what a TLS client over TCP cannot reach. Every macOS build uses it (dev, CI and
# release): the deployment target must be one for all objects of the binary.
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Darwin)
set(VCPKG_OSX_ARCHITECTURES arm64)
set(VCPKG_OSX_DEPLOYMENT_TARGET 15.0)
set(VCPKG_BUILD_TYPE release)
set(VCPKG_C_FLAGS "-ffunction-sections -fdata-sections")
set(VCPKG_CXX_FLAGS "-ffunction-sections -fdata-sections")
if(PORT STREQUAL "openssl")
  set(VCPKG_CONFIGURE_MAKE_OPTIONS
    no-quic no-dtls no-srtp no-srp no-cms no-cmp no-ts no-ct no-legacy no-multiblock no-ssl-trace
    no-aria no-bf no-camellia no-cast no-idea no-md4 no-mdc2 no-rc2 no-rc4 no-seed no-whirlpool
    no-sm2 no-sm3 no-sm4 no-gost no-argon2 no-scrypt no-siphash no-siv no-ocb no-ec2m
    no-dsa no-ml-dsa no-slh-dsa)
endif()
