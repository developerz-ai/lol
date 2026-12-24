// OpenSSL's AES-GCM for AVX-512 is 0.66 MiB of unrolled code, 4 % of lol, to encrypt gigabytes a
// second; lol reads a chat stream. These are the definitions OpenSSL itself assembles where the
// assembler is too old for that code (crypto/modes/asm/aes-gcm-avx512.pl): the CPU is said not to
// have it, and AES-NI with AVX does the work, as on every CPU without AVX-512. With all of that
// file's names defined here, the linker never takes it out of libcrypto.a; a name OpenSSL adds
// there later is a duplicate definition, and red. x86_64 only (CMakeLists.txt).
#include <cstdlib>

extern "C" {

int ossl_vaes_vpclmulqdq_capable() {
    return 0;
}

// Never called: the answer above is asked first.
[[noreturn]] void ossl_aes_gcm_init_avx512() {
    std::abort();
}

[[noreturn]] void ossl_aes_gcm_setiv_avx512() {
    std::abort();
}

[[noreturn]] void ossl_aes_gcm_update_aad_avx512() {
    std::abort();
}

[[noreturn]] void ossl_aes_gcm_encrypt_avx512() {
    std::abort();
}

[[noreturn]] void ossl_aes_gcm_decrypt_avx512() {
    std::abort();
}

[[noreturn]] void ossl_aes_gcm_finalize_avx512() {
    std::abort();
}

[[noreturn]] void ossl_gcm_gmult_avx512() {
    std::abort();
}

} // extern "C"
