#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

using Bytes = std::vector<unsigned char>;

static int fail(const char *message) {
    std::fprintf(stderr, "%s\n", message);
    return 1;
}

static void put16(Bytes &bytes, std::size_t offset, unsigned value) {
    bytes[offset + 0] = static_cast<unsigned char>(value);
    bytes[offset + 1] = static_cast<unsigned char>(value >> 8);
}

static void put32(Bytes &bytes, std::size_t offset, std::uint32_t value) {
    for (int i = 0; i < 4; i++)
        bytes[offset + i] = static_cast<unsigned char>(value >> (8 * i));
}

static std::uint32_t get32(const Bytes &bytes, std::size_t offset) {
    std::uint32_t value = 0;
    for (int i = 0; i < 4; i++)
        value |= static_cast<std::uint32_t>(bytes[offset + i]) << (8 * i);
    return value;
}

static void put_phdr(Bytes &bytes, std::size_t offset, std::uint32_t type,
                     std::uint32_t file_offset, std::uint32_t vaddr, std::uint32_t filesz,
                     std::uint32_t memsz, std::uint32_t flags, std::uint32_t align) {
    put32(bytes, offset + 0, type);
    put32(bytes, offset + 4, file_offset);
    put32(bytes, offset + 8, vaddr);
    put32(bytes, offset + 12, vaddr);
    put32(bytes, offset + 16, filesz);
    put32(bytes, offset + 20, memsz);
    put32(bytes, offset + 24, flags);
    put32(bytes, offset + 28, align);
}

static int make_fixture(const char *path) {
    Bytes bytes(0x4000, 0);
    const unsigned char ident[] = {0x7f, 'E', 'L', 'F', 1, 1, 1, 3};
    const unsigned char code[] = {0xb8, 0x01, 0x00, 0x00, 0x00, 0x31, 0xdb, 0xcd, 0x80, 0xf4};
    std::memcpy(bytes.data(), ident, sizeof(ident));
    std::memcpy(bytes.data() + 0x100, code, sizeof(code));
    put16(bytes, 16, 2);
    put16(bytes, 18, 3);
    put32(bytes, 20, 1);
    put32(bytes, 24, 0x08048100);
    put32(bytes, 28, 52);
    put16(bytes, 40, 52);
    put16(bytes, 42, 32);
    put16(bytes, 44, 3);
    put_phdr(bytes, 52, 6, 0x34, 0x08048034, 0x60, 0x60, 5, 4);
    put_phdr(bytes, 84, 1, 0x100, 0x08048100, 0x3000, 0x3000, 5, 0x1000);
    put_phdr(bytes, 116, 1, 0x3100, 0x0804b100, 0x100, 0x200, 6, 0x1000);
    std::ofstream output(path, std::ios::binary);
    if (!output.write(reinterpret_cast<const char *>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size())))
        return fail("cannot write fixture");
    output.close();
#if !defined(_WIN32)
    if (chmod(path, 0755) != 0)
        return fail("cannot chmod fixture");
#endif
    return 0;
}

static int check_fixture(const char *path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input)
        return fail("cannot open packed file");
    const std::streamoff size = input.tellg();
    if (size < 52)
        return fail("packed file is too short");
    Bytes bytes(static_cast<std::size_t>(size));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char *>(bytes.data()), size))
        return fail("cannot read packed file");
    const std::uint32_t phoff = get32(bytes, 28);
    const std::size_t phentsize = static_cast<std::size_t>(bytes[42] | (bytes[43] << 8));
    const std::size_t phnum = static_cast<std::size_t>(bytes[44] | (bytes[45] << 8));
    if (phnum < 1 || phentsize < 32 || phoff > bytes.size() ||
        phnum * phentsize > bytes.size() - phoff)
        return fail("invalid program header table");
    if (get32(bytes, phoff) != 1)
        return fail("first program header is not PT_LOAD");
    if (get32(bytes, phoff + 4) != 0)
        return fail("first PT_LOAD p_offset is not 0");
    const std::uint32_t vaddr = get32(bytes, phoff + 8);
    const std::uint32_t paddr = get32(bytes, phoff + 12);
    if (vaddr != 0x00401000 || paddr != 0x00401000) {
        std::fprintf(stderr, "first PT_LOAD vaddr=%#x paddr=%#x, expected 0x401000\n", vaddr,
                     paddr);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 3)
        return fail("usage: linux_execve_fixture make|check file");
    if (std::strcmp(argv[1], "make") == 0)
        return make_fixture(argv[2]);
    if (std::strcmp(argv[1], "check") == 0)
        return check_fixture(argv[2]);
    return fail("unknown mode");
}
