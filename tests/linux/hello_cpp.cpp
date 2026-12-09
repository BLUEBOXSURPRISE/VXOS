// A dynamically linked C++ program: libstdc++, libm, libgcc_s and libc
// all come from shared libraries loaded by ld-linux at start-up.
#include <cmath>
#include <iostream>
#include <map>
#include <string>
#include <vector>

int main(int argc, char **argv)
{
    std::map<std::string, int> count;
    std::vector<std::string> words = {"vxos", "runs", "linux", "libs", "vxos"};
    for (const auto &w : words)
        count[w]++;
    std::cout << "Hello from C++ with shared libraries!\n";
    for (const auto &kv : count)
        std::cout << "  " << kv.first << " x" << kv.second << "\n";
    std::cout << "sqrt(2) = " << std::sqrt(2.0) << "\n";
    try {
        throw std::string("exceptions work too");
    } catch (const std::string &e) {
        std::cout << e << "\n";
    }
    std::cout << "argc = " << argc << ", argv[0] = " << argv[0] << "\n";
    return 0;
}
