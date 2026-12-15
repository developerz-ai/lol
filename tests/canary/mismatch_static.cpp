// Proves Clang still refuses a new[]/delete mismatch at compile time with lol's own flags (GCC's
// copy of the warning is off for bug 109224). Never built by default: ctest builds it and expects
// the diagnostic.

int main() {
    int* block = new int[16]{}; // NOLINT(cppcoreguidelines-owning-memory)
    delete block;               // NOLINT(cppcoreguidelines-owning-memory): the planted mismatch
    return 0;
}
