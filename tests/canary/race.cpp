// Proves the tsan preset fails a data race: ctest expects the report.
#include <cstdio>
#include <thread>

int main() {
    int counter = 0;
    std::thread writer([&counter] { ++counter; });
    ++counter; // races with the writer: no synchronisation
    writer.join();
    std::printf("%d\n", counter);
    return 0;
}
