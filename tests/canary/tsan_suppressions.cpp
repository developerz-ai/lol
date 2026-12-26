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
    return "race:^ossl_ht_get$\n"
           "race:^match_key$\n";
}
