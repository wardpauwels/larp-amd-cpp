// embed IN OUT: writes the bytes of IN as a comma-separated list for
// `#include` inside a C++ array initializer (MSVC has no #embed yet).
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: embed IN OUT\n");
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "embed: cannot read %s\n", argv[1]);
        return 1;
    }
    const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::FILE* out = nullptr;
    if (fopen_s(&out, argv[2], "wb") != 0 || !out) {
        std::fprintf(stderr, "embed: cannot write %s\n", argv[2]);
        return 1;
    }
    for (size_t i = 0; i < bytes.size(); ++i) {
        std::fprintf(out, "%u,%s", unsigned(bytes[i]), (i % 32 == 31) ? "\n" : "");
    }
    std::fprintf(out, "\n");
    std::fclose(out);
    return 0;
}
