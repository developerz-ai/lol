// Proves the asan preset (with UBSan) reports undefined behaviour: ctest expects the report.
#include <climits>

#include <cstdlib>

int main(int argc, char** /*argv*/) {
    int big = INT_MAX - 1 + argc; // INT_MAX at runtime, unknown to the optimizer
    big += argc;                  // signed overflow
    return big == 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
