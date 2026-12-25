#include "pe.h"

namespace {

constexpr uint64_t kMaxImageFileSize = 256ull * 1024ull * 1024ull;

bool Fail(std::wstring& err, const std::wstring& message) {
    err = message;
    return false;
}

}

bool ReadFileBytes(const std::wstring& path, std::vector<uint8_t>& out, std::wstring& err) {
    out.clear();
    UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) {
        return Fail(err, L"Cannot open file: " + FormatWin32Error(GetLastError()));
    }

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.get(), &size)) {
        return Fail(err, L"Cannot read file size: " + FormatWin32Error(GetLastError()));
    }
    if (size.QuadPart <= 0) {
        return Fail(err, L"File is empty.");
    }
    if (static_cast<uint64_t>(size.QuadPart) > kMaxImageFileSize) {
        return Fail(err, L"File is larger than 256 MiB.");
    }

    out.resize(static_cast<size_t>(size.QuadPart));
    size_t offset = 0;
    while (offset < out.size()) {
        const DWORD want = static_cast<DWORD>((out.size() - offset) > 0x10000000 ? 0x10000000 : (out.size() - offset));
        DWORD got = 0;
        if (!ReadFile(file.get(), out.data() + offset, want, &got, nullptr)) {
            const std::wstring message = L"ReadFile failed: " + FormatWin32Error(GetLastError());
            out.clear();
            return Fail(err, message);
        }
        if (got == 0) {
            out.clear();
            return Fail(err, L"Unexpected end of file while reading.");
        }
        offset += got;
    }
    return true;
}

bool ParsePeHeaders(const std::vector<uint8_t>& data, PeInfo& info, std::wstring& err) {
    info = PeInfo{};
    if (data.size() < sizeof(IMAGE_DOS_HEADER)) {
        return Fail(err, L"Not a PE file: shorter than a DOS header.");
    }

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(data.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return Fail(err, L"Not a PE file: missing MZ signature.");
    }
    if (dos->e_lfanew <= 0 || static_cast<size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS32) > data.size()) {
        return Fail(err, L"Invalid PE header offset (e_lfanew).");
    }

    const size_t ntOffset = static_cast<size_t>(dos->e_lfanew);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(data.data() + ntOffset);
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        return Fail(err, L"Not a PE file: missing PE signature.");
    }

    const WORD magic = nt->OptionalHeader.Magic;
    const WORD machine = nt->FileHeader.Machine;
    if (magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC && magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return Fail(err, L"Unknown optional header magic.");
    }
    if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC && machine == IMAGE_FILE_MACHINE_I386) {
        return Fail(err, L"PE header mismatch: x86 machine with a PE32+ optional header.");
    }
    if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC && (machine == IMAGE_FILE_MACHINE_AMD64 || machine == IMAGE_FILE_MACHINE_ARM64)) {
        return Fail(err, L"PE header mismatch: 64-bit machine with a PE32 optional header.");
    }

    info.machine = machine;
    info.is64 = magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    info.isDll = (nt->FileHeader.Characteristics & IMAGE_FILE_DLL) != 0;
    info.sectionCount = nt->FileHeader.NumberOfSections;

    const size_t ntHeadersSize = info.is64 ? sizeof(IMAGE_NT_HEADERS64) : sizeof(IMAGE_NT_HEADERS32);
    if (ntOffset + ntHeadersSize > data.size()) {
        return Fail(err, L"Truncated PE optional header.");
    }

    const IMAGE_SECTION_HEADER* sections = nullptr;
    if (info.is64) {
        const auto* nt64 = reinterpret_cast<const IMAGE_NT_HEADERS64*>(data.data() + ntOffset);
        info.sizeOfImage = nt64->OptionalHeader.SizeOfImage;
        info.sizeOfHeaders = nt64->OptionalHeader.SizeOfHeaders;
        info.imageBase = nt64->OptionalHeader.ImageBase;
        info.entryPointRva = nt64->OptionalHeader.AddressOfEntryPoint;
        info.sectionAlignment = nt64->OptionalHeader.SectionAlignment;
        sections = IMAGE_FIRST_SECTION(nt64);
    } else {
        info.sizeOfImage = nt->OptionalHeader.SizeOfImage;
        info.sizeOfHeaders = nt->OptionalHeader.SizeOfHeaders;
        info.imageBase = nt->OptionalHeader.ImageBase;
        info.entryPointRva = nt->OptionalHeader.AddressOfEntryPoint;
        info.sectionAlignment = nt->OptionalHeader.SectionAlignment;
        sections = IMAGE_FIRST_SECTION(nt);
    }

    if (info.sizeOfImage == 0 || info.sizeOfImage > kMaxImageFileSize) {
        return Fail(err, L"Invalid SizeOfImage.");
    }
    if (info.sizeOfHeaders == 0 || info.sizeOfHeaders > info.sizeOfImage || info.sizeOfHeaders > data.size()) {
        return Fail(err, L"Invalid SizeOfHeaders.");
    }
    if (info.entryPointRva >= info.sizeOfImage) {
        return Fail(err, L"Entry point lies outside the image.");
    }
    if (info.sectionCount > 1024) {
        return Fail(err, L"Too many PE sections.");
    }

    const size_t sectionTableEnd = ntOffset + ntHeadersSize + static_cast<size_t>(info.sectionCount) * sizeof(IMAGE_SECTION_HEADER);
    if (sectionTableEnd > data.size()) {
        return Fail(err, L"Section table is outside the file.");
    }

    for (WORD i = 0; i < info.sectionCount; ++i) {
        const IMAGE_SECTION_HEADER& section = sections[i];
        const uint64_t rawEnd = static_cast<uint64_t>(section.PointerToRawData) + section.SizeOfRawData;
        if (section.SizeOfRawData != 0 && rawEnd > data.size()) {
            return Fail(err, L"Section " + std::to_wstring(i) + L" raw data lies outside the file.");
        }
        const uint64_t virtualEnd = static_cast<uint64_t>(section.VirtualAddress) + section.Misc.VirtualSize;
        if (virtualEnd > info.sizeOfImage) {
            return Fail(err, L"Section " + std::to_wstring(i) + L" virtual size exceeds SizeOfImage.");
        }
    }

    err.clear();
    return true;
}
