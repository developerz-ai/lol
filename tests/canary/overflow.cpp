// Proves the asan preset instruments memory accesses: ctest expects the heap-buffer-overflow
// report. (The leak canary alone would pass with only the ASan runtime linked and no
// instrumentation.)

namespace {
// volatile: the compiler may not fold the read away, and the block's size is unknown at the read,
// so UBSan's object-size check stays silent and ASan's shadow check is what fires.
volatile int index_past_end = 16; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
int* volatile block = nullptr;    // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
} // namespace

int main() {
    block = new int[16]{}; // NOLINT(cppcoreguidelines-owning-memory)
    const int value = block[index_past_end];
    delete[] block; // NOLINT(cppcoreguidelines-owning-memory)
    return value;
}
