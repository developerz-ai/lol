// Without libFuzzer (GCC, or a build without LOL_FUZZ): runs a target over its corpus once, so
// every input the fuzzer ever kept stays a regression test (findings/tests.md QA9).
//   lol_fuzz_<name> <file or dir>...   → 0 when every input ran, 1 on a missing path
// A crash or sanitizer report fails the run as it would under the fuzzer.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

namespace {

void run_one(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    const std::string bytes(std::istreambuf_iterator<char>(in), {});
    // NOLINTNEXTLINE(*-reinterpret-cast): the target takes bytes
    (void)LLVMFuzzerTestOneInput(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
}

} // namespace

int main(int argc, char** argv) {
    std::size_t ran = 0;
    for (int i = 1; i < argc; ++i) {
        const std::filesystem::path path(argv[i]); // NOLINT(*-pointer-arithmetic): argv
        std::error_code ec;
        if (std::filesystem::is_directory(path, ec)) {
            std::vector<std::filesystem::path> files;
            for (const auto& entry : std::filesystem::recursive_directory_iterator(path, ec)) {
                if (entry.is_regular_file()) {
                    files.push_back(entry.path());
                }
            }
            for (const auto& f : files) {
                run_one(f);
                ++ran;
            }
        } else if (std::filesystem::is_regular_file(path, ec)) {
            run_one(path);
            ++ran;
        } else {
            std::fprintf(stderr, "fuzz replay: no such file or directory: %s\n", argv[i]); // NOLINT
            return 1;
        }
    }
    std::printf("fuzz replay: %zu inputs ran\n", ran); // NOLINT(*-vararg)
    return 0;
}
