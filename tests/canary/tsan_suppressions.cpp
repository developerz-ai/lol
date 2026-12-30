// The only race reports the tsan preset drops. Compiled into every binary it builds, because the
// end-to-end tests start lol with an environment of their own: TSAN_OPTIONS never reaches it.
// Add a line only for a false alarm proven in the library's source: one function, never a whole
// library. TSan drops a report when any frame of either stack matches, which takes a symbolizer:
// without llvm-symbolizer every frame is <null> and no line here matches anything. So lol's own
// code keeps out of the reported paths where it can (net/digest.hpp: digests fetched once).

extern "C" const char*
__tsan_default_suppressions(); // NOLINT(bugprone-reserved-identifier): TSan's hook

extern "C" const char* __tsan_default_suppressions() { // NOLINT(bugprone-reserved-identifier)
    // OpenSSL 3.5.10, crypto/hashtable/hashtable.c: an insert fills a new entry, then publishes it
    // with a release store (ossl_rcu_assign_ptr); ossl_ht_get loads it with acquire
    // (ossl_rcu_deref). vcpkg's OpenSSL is not built with TSan, so TSan sees the entry's memcpy
    // and memcmp, but not the atomics that order them.
    // No upstream issue: the cause is our uninstrumented build, and one built with TSan needs no
    // line here. It also hides a table freed during a lookup: OpenSSL frees it only at exit, so
    // join every thread that hashes or uses TLS before that.
    // match_key is its memcmp, static in that file: a function of its own at the triplets' -Os
    // (ci/triplets).
    //
    // libstdc++, libsupc++/eh_ptr.cc: threads that hold the same exception count their references
    // to it with atomics, and _M_release of the last one frees it. No libstdc++ we link is built
    // with TSan, so TSan sees one thread read what it caught (system_error::code(),
    // tools/executor.cpp) and another free it, but not the count that orders the two. Correct code
    // of 20 lines gives the same report: two threads, an exception_ptr each, one rethrows and
    // reads, one lets go. It also hides an exception read by who holds no reference to it, while
    // its last holder lets go, and a race inside an exception's own destructor. ASan sees the first
    // when it happens.
    return "race:^ossl_ht_get$\n"
           "race:^match_key$\n"
           "race:^std::__exception_ptr::exception_ptr::_M_release()$\n";
}
