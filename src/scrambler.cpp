#include "scrambler.h"

#include "pe.h"

#include <algorithm>
#include <random>

namespace {

constexpr DWORD kImportDescriptorSize = 20;

uint32_t AlignUp(uint32_t value, uint32_t alignment) {
    if (alignment == 0) {
        return value;
    }
    const uint32_t remainder = value % alignment;
    return remainder == 0 ? value : value + (alignment - remainder);
}

template <typename T>
T ReadAt(const std::vector<uint8_t>& data, size_t offset) {
    T value{};
    if (offset <= data.size() && data.size() - offset >= sizeof(T)) {
        std::memcpy(&value, data.data() + offset, sizeof(T));
    }
    return value;
}

template <typename T>
bool ReadAtChecked(const std::vector<uint8_t>& data, size_t offset, T& value) {
    if (offset > data.size() || data.size() - offset < sizeof(T)) {
        return false;
    }
    std::memcpy(&value, data.data() + offset, sizeof(T));
    return true;
}

template <typename T>
void WriteAt(std::vector<uint8_t>& data, size_t offset, T value) {
    if (offset <= data.size() && data.size() - offset >= sizeof(T)) {
        std::memcpy(data.data() + offset, &value, sizeof(T));
    }
}

bool RvaToOffset(const std::vector<IMAGE_SECTION_HEADER>& sections, uint32_t rva, size_t fileSize, size_t& offset) {
    for (const IMAGE_SECTION_HEADER& section : sections) {
        if (section.SizeOfRawData == 0) {
            continue;
        }
        const uint32_t span = (std::max)(section.Misc.VirtualSize, section.SizeOfRawData);
        if (rva >= section.VirtualAddress && rva - section.VirtualAddress < span) {
            const uint32_t delta = rva - section.VirtualAddress;
            if (delta >= section.SizeOfRawData) {
                return false;
            }
            const uint64_t fileOffset = static_cast<uint64_t>(section.PointerToRawData) + delta;
            if (fileOffset + 1 > fileSize) {
                return false;
            }
            offset = static_cast<size_t>(fileOffset);
            return true;
        }
    }
    return false;
}

std::string ReadCStringAt(const std::vector<uint8_t>& data, size_t offset, size_t maxLen = 512) {
    std::string text;
    while (offset + text.size() < data.size() && text.size() < maxLen) {
        const char c = static_cast<char>(data[offset + text.size()]);
        if (c == '\0') {
            break;
        }
        text.push_back(c);
    }
    return text;
}

struct OriginalImport {
    struct Entry {
        bool byOrdinal = false;
        WORD ordinal = 0;
        WORD hint = 0;
        std::string name;
    };
    std::string module;
    DWORD firstThunk = 0;
    std::vector<Entry> entries;
};

bool ParseOriginalImports(const std::vector<uint8_t>& data, const std::vector<IMAGE_SECTION_HEADER>& sections,
                          DWORD importRva, DWORD importSize, std::vector<OriginalImport>& imports, std::wstring& error) {
    imports.clear();
    if (importRva == 0 || importSize < kImportDescriptorSize) {
        return true;
    }
    size_t offset = 0;
    if (!RvaToOffset(sections, importRva, data.size(), offset)) {
        error = L"The original import directory points outside the file data.";
        return false;
    }
    const bool is64 = ReadAt<WORD>(data, static_cast<size_t>(ReadAt<DWORD>(data, 0x3C)) + 24) == IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    const size_t width = is64 ? 8 : 4;
    const uint64_t ordinalFlag = is64 ? 0x8000000000000000ull : 0x80000000ull;
    const DWORD maxDescriptors = (std::min)(importSize / kImportDescriptorSize, static_cast<DWORD>(4096));

    for (DWORD index = 0; index < maxDescriptors; ++index) {
        const size_t descOffset = offset + static_cast<size_t>(index) * kImportDescriptorSize;
        if (descOffset + kImportDescriptorSize > data.size()) {
            break;
        }
        const DWORD originalFirstThunk = ReadAt<DWORD>(data, descOffset + 0);
        const DWORD nameRva = ReadAt<DWORD>(data, descOffset + 12);
        const DWORD firstThunk = ReadAt<DWORD>(data, descOffset + 16);
        if (originalFirstThunk == 0 && nameRva == 0 && firstThunk == 0) {
            break;
        }
        if (nameRva == 0) {
            error = L"The original import descriptor has no module name.";
            return false;
        }
        size_t nameOffset = 0;
        if (!RvaToOffset(sections, nameRva, data.size(), nameOffset)) {
            error = L"The original imported module name lies outside the file data.";
            return false;
        }
        OriginalImport import;
        import.module = ReadCStringAt(data, nameOffset);
        import.firstThunk = firstThunk;
        if (import.module.empty()) {
            error = L"The original imported module name is empty.";
            return false;
        }

        const DWORD nameTableRva = originalFirstThunk != 0 ? originalFirstThunk : firstThunk;
        size_t thunkOffset = 0;
        if (nameTableRva == 0 || !RvaToOffset(sections, nameTableRva, data.size(), thunkOffset)) {
            error = L"An original import thunk table lies outside the file data.";
            return false;
        }
        for (size_t slot = 0; slot < 65536; ++slot) {
            uint64_t value = 0;
            bool readOk = false;
            if (is64) {
                uint64_t wide = 0;
                readOk = ReadAtChecked(data, thunkOffset + slot * width, wide);
                value = wide;
            } else {
                uint32_t narrow = 0;
                readOk = ReadAtChecked(data, thunkOffset + slot * width, narrow);
                value = narrow;
            }
            if (!readOk) {
                error = L"An original import thunk table is truncated.";
                return false;
            }
            if (value == 0) {
                break;
            }
            OriginalImport::Entry entry;
            if ((value & ordinalFlag) != 0) {
                entry.byOrdinal = true;
                entry.ordinal = static_cast<WORD>(value & 0xFFFFu);
            } else {
                const uint32_t hintNameRva = static_cast<uint32_t>(value & 0x7FFFFFFFull);
                size_t hintOffset = 0;
                if (!RvaToOffset(sections, hintNameRva, data.size(), hintOffset) || hintOffset + 3 > data.size()) {
                    error = L"An original import hint/name entry lies outside the file data.";
                    return false;
                }
                entry.hint = ReadAt<WORD>(data, hintOffset);
                entry.name = ReadCStringAt(data, hintOffset + 2);
                if (entry.name.empty()) {
                    error = L"An original import name is empty.";
                    return false;
                }
            }
            import.entries.push_back(std::move(entry));
        }
        imports.push_back(std::move(import));
    }
    return true;
}

struct SectionBlob {
    std::vector<uint8_t> bytes;
    struct Patch {
        size_t offset = 0;
        uint32_t addend = 0;
        bool wide = false;
    };
    std::vector<Patch> patches;

    uint32_t Append(const void* data, size_t size) {
        const uint32_t offset = static_cast<uint32_t>(bytes.size());
        const auto* raw = static_cast<const uint8_t*>(data);
        bytes.insert(bytes.end(), raw, raw + size);
        return offset;
    }
    uint32_t AppendZeros(size_t size) {
        const uint32_t offset = static_cast<uint32_t>(bytes.size());
        bytes.insert(bytes.end(), size, 0);
        return offset;
    }
    uint32_t AppendString(const std::string& text) {
        return Append(text.c_str(), text.size() + 1);
    }
    void Patch32(uint32_t at, uint32_t addend) { patches.push_back(Patch{at, addend, false}); }
    void Patch64(uint32_t at, uint32_t addend) { patches.push_back(Patch{at, addend, true}); }
    void Apply(uint32_t baseRva) {
        for (const Patch& patch : patches) {
            const uint64_t value = static_cast<uint64_t>(baseRva) + patch.addend;
            if (patch.wide) {
                const uint64_t narrow = value;
                std::memcpy(bytes.data() + patch.offset, &narrow, sizeof(narrow));
            } else {
                const uint32_t narrow = static_cast<uint32_t>(value);
                std::memcpy(bytes.data() + patch.offset, &narrow, sizeof(narrow));
            }
        }
    }
};

std::vector<uint8_t> BuildImportSection(const std::vector<OriginalImport>& imports, bool is64, uint32_t baseRva,
                                        uint32_t& directorySize) {
    const size_t width = is64 ? 8 : 4;
    const uint64_t ordinalFlag = is64 ? 0x8000000000000000ull : 0x80000000ull;
    SectionBlob blob;

    const size_t descriptorCount = imports.size() + 2;
    const uint32_t descriptorsOffset = blob.AppendZeros(descriptorCount * kImportDescriptorSize);
    directorySize = static_cast<uint32_t>(descriptorCount * kImportDescriptorSize);

    const auto writeDescriptor = [&](size_t index, uint32_t originalFirstThunkAt, uint32_t nameAt, DWORD firstThunk) {
        const size_t at = descriptorsOffset + index * kImportDescriptorSize;
        blob.Patch32(static_cast<uint32_t>(at + 0), originalFirstThunkAt);
        blob.Patch32(static_cast<uint32_t>(at + 12), nameAt);
        WriteAt<DWORD>(blob.bytes, at + 16, firstThunk);
    };

    const auto appendImport = [&](size_t index, const std::string& module, DWORD preservedFirstThunk,
                                  const std::vector<OriginalImport::Entry>& entries) -> size_t {
        const uint32_t iltOffset = blob.AppendZeros((entries.size() + 1) * width);
        for (size_t slot = 0; slot < entries.size(); ++slot) {
            const OriginalImport::Entry& entry = entries[slot];
            const size_t slotOffset = iltOffset + slot * width;
            if (entry.byOrdinal) {
                const uint64_t value = ordinalFlag | entry.ordinal;
                std::memcpy(blob.bytes.data() + slotOffset, &value, width);
            } else {
                std::vector<uint8_t> hintName(2 + entry.name.size() + 1, 0);
                std::memcpy(hintName.data(), &entry.hint, sizeof(WORD));
                std::memcpy(hintName.data() + 2, entry.name.c_str(), entry.name.size());
                const uint32_t hintNameOffset = blob.Append(hintName.data(), hintName.size());
                if (is64) {
                    blob.Patch64(static_cast<uint32_t>(slotOffset), hintNameOffset);
                } else {
                    blob.Patch32(static_cast<uint32_t>(slotOffset), hintNameOffset);
                }
            }
        }
        const uint32_t nameOffset = blob.AppendString(module);
        DWORD firstThunk = preservedFirstThunk;
        if (firstThunk == 0) {
            const uint32_t iatOffset = blob.AppendZeros((entries.size() + 1) * width);
            firstThunk = baseRva + iatOffset;
        }
        writeDescriptor(index, iltOffset, nameOffset, firstThunk);
        return iltOffset;
    };

    for (size_t i = 0; i < imports.size(); ++i) {
        appendImport(i, imports[i].module, imports[i].firstThunk, imports[i].entries);
    }

    std::vector<OriginalImport::Entry> dummy(1);
    dummy[0].byOrdinal = false;
    dummy[0].hint = 0;
    dummy[0].name = "GetCurrentProcessId";
    appendImport(imports.size(), "KERNEL32.dll", 0, dummy);

    blob.Apply(baseRva);
    return blob.bytes;
}

struct OutSection {
    IMAGE_SECTION_HEADER header{};
    std::vector<uint8_t> raw;
    uint32_t virtualSize = 0;
    uint32_t rva = 0;
    bool isNew = false;

    OutSection() { std::memset(&header, 0, sizeof(header)); }
};

std::string RandomName(std::mt19937& rng, const std::vector<std::string>& used) {
    static const char kAlphabet[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    for (int attempt = 0; attempt < 64; ++attempt) {
        std::string name;
        name.push_back('.');
        for (int i = 0; i < 6; ++i) {
            name.push_back(kAlphabet[rng() % (sizeof(kAlphabet) - 1)]);
        }
        bool duplicate = false;
        for (const std::string& existing : used) {
            if (existing == name) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) {
            return name;
        }
    }
    return ".ghostx";
}

std::string SectionNameOf(const IMAGE_SECTION_HEADER& header) {
    char name[9] = {};
    std::memcpy(name, header.Name, 8);
    return std::string(name);
}

void SetSectionName(IMAGE_SECTION_HEADER& header, const std::string& name) {
    std::memset(header.Name, 0, sizeof(header.Name));
    std::memcpy(header.Name, name.c_str(), (std::min)(name.size(), static_cast<size_t>(8)));
}

}

bool ScrambleDllFile(const std::wstring& sourcePath, const ScrambleOptions& options, std::vector<uint8_t>& out,
                     std::wstring& error) {
    out.clear();
    std::vector<uint8_t> data;
    if (!ReadFileBytes(sourcePath, data, error)) {
        return false;
    }
    PeInfo info;
    if (!ParsePeHeaders(data, info, error)) {
        return false;
    }
    if (!info.isDll) {
        error = L"File is a PE image but not a DLL: " + sourcePath;
        return false;
    }

    const size_t ntOffset = ReadAt<DWORD>(data, 0x3C);
    if (ntOffset == 0 || ntOffset + sizeof(IMAGE_NT_HEADERS32) > data.size()) {
        error = L"Invalid PE header offset.";
        return false;
    }
    const WORD magic = ReadAt<WORD>(data, ntOffset + 24);
    const bool is64 = magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    const size_t optOffset = ntOffset + 24;
    const size_t sectionTable = optOffset + ReadAt<WORD>(data, ntOffset + 20);
    const WORD sectionCount = ReadAt<WORD>(data, ntOffset + 6);
    const DWORD originalSizeOfImage = ReadAt<DWORD>(data, optOffset + 56);
    const DWORD originalSizeOfHeaders = ReadAt<DWORD>(data, optOffset + 60);
    const DWORD sectionAlignment = ReadAt<DWORD>(data, optOffset + 32);
    const DWORD fileAlignment = ReadAt<DWORD>(data, optOffset + 36);
    if (fileAlignment == 0 || sectionAlignment == 0 || sectionTable + sectionCount * sizeof(IMAGE_SECTION_HEADER) > data.size()) {
        error = L"Malformed section table or alignment values.";
        return false;
    }
    const size_t dataDirectory = optOffset + (is64 ? 112 : 96);
    const DWORD directoryCount = ReadAt<DWORD>(data, optOffset + (is64 ? 108 : 92));
    const auto directoryAt = [&](DWORD index) -> IMAGE_DATA_DIRECTORY {
        IMAGE_DATA_DIRECTORY entry{};
        if (index < directoryCount && index < 16) {
            entry.VirtualAddress = ReadAt<DWORD>(data, dataDirectory + index * 8);
            entry.Size = ReadAt<DWORD>(data, dataDirectory + index * 8 + 4);
        }
        return entry;
    };
    const auto setDirectory = [&](std::vector<uint8_t>& target, DWORD index, DWORD rva, DWORD size) {
        if (index < directoryCount && index < 16) {
            WriteAt<DWORD>(target, dataDirectory + index * 8, rva);
            WriteAt<DWORD>(target, dataDirectory + index * 8 + 4, size);
        }
    };

    std::vector<IMAGE_SECTION_HEADER> origHeaders(sectionCount);
    for (WORD i = 0; i < sectionCount; ++i) {
        std::memcpy(&origHeaders[i], data.data() + sectionTable + i * sizeof(IMAGE_SECTION_HEADER), sizeof(IMAGE_SECTION_HEADER));
    }
    std::vector<OutSection> sections(sectionCount);
    uint32_t maxVirtualEnd = 0;
    uint64_t maxRawEnd = 0;
    for (WORD i = 0; i < sectionCount; ++i) {
        OutSection& section = sections[i];
        section.header = origHeaders[i];
        section.virtualSize = section.header.Misc.VirtualSize;
        section.raw.assign(
            (section.header.SizeOfRawData != 0 && section.header.PointerToRawData + section.header.SizeOfRawData <= data.size())
                ? data.begin() + section.header.PointerToRawData
                : data.begin(),
            (section.header.SizeOfRawData != 0 && section.header.PointerToRawData + section.header.SizeOfRawData <= data.size())
                ? data.begin() + section.header.PointerToRawData + section.header.SizeOfRawData
                : data.begin());
        maxVirtualEnd = (std::max)(
            maxVirtualEnd, static_cast<uint32_t>(section.header.VirtualAddress + section.header.Misc.VirtualSize));
        if (section.header.SizeOfRawData != 0) {
            maxRawEnd = (std::max)(maxRawEnd, static_cast<uint64_t>(section.header.PointerToRawData) + section.header.SizeOfRawData);
        }
    }

    std::mt19937 rng(static_cast<uint32_t>(GetTickCount64() ^ (reinterpret_cast<uintptr_t>(&data) * 2654435761u) ^
                                           GetCurrentProcessId()));
    std::vector<std::string> usedNames;
    for (const IMAGE_SECTION_HEADER& header : origHeaders) {
        usedNames.push_back(SectionNameOf(header));
    }

    for (OutSection& section : sections) {
        if (options.renameSections) {
            const std::string name = RandomName(rng, usedNames);
            usedNames.push_back(name);
            SetSectionName(section.header, name);
        }
        if (options.stripSectionCharacteristics) {
            section.header.Characteristics &= 0xE00000E0u;
        }
    }

    uint32_t nextRva = AlignUp((std::max)(static_cast<uint32_t>(originalSizeOfImage), maxVirtualEnd), sectionAlignment);
    struct NewDirectory {
        DWORD index = 0;
        DWORD rva = 0;
        DWORD size = 0;
    };
    std::vector<NewDirectory> newDirectories;
    const auto reserveRva = [&](uint32_t size) {
        const uint32_t rva = AlignUp(nextRva, sectionAlignment);
        nextRva = rva + AlignUp((std::max)(size, 1u), sectionAlignment);
        return rva;
    };

    if (options.modifyImportTable) {
        const IMAGE_DATA_DIRECTORY importDirectory = directoryAt(IMAGE_DIRECTORY_ENTRY_IMPORT);
        std::vector<OriginalImport> imports;
        if (!ParseOriginalImports(data, origHeaders, importDirectory.VirtualAddress, importDirectory.Size, imports, error)) {
            return false;
        }
        uint32_t importDirectorySize = 0;
        size_t importSize = BuildImportSection(imports, is64, 0, importDirectorySize).size();
        const uint32_t importRva = reserveRva(static_cast<uint32_t>(importSize));
        std::vector<uint8_t> importBytes = BuildImportSection(imports, is64, importRva, importDirectorySize);
        OutSection section;
        section.raw = std::move(importBytes);
        section.virtualSize = static_cast<uint32_t>(section.raw.size());
        section.rva = importRva;
        section.isNew = true;
        SetSectionName(section.header, ".ghimp");
        section.header.Misc.VirtualSize = section.virtualSize;
        section.header.VirtualAddress = importRva;
        section.header.Characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE;
        sections.push_back(std::move(section));
        newDirectories.push_back(NewDirectory{IMAGE_DIRECTORY_ENTRY_IMPORT, importRva, importDirectorySize});
    }

    if (options.insertExtraSections) {
        for (int extra = 0; extra < 2; ++extra) {
            const uint32_t size = (1 + static_cast<uint32_t>(rng() % 3)) * 0x1000u;
            OutSection section;
            section.raw.resize(size);
            for (uint8_t& byte : section.raw) {
                byte = static_cast<uint8_t>(rng() & 0xFF);
            }
            section.virtualSize = size;
            section.rva = reserveRva(size);
            section.isNew = true;
            const std::string name = RandomName(rng, usedNames);
            usedNames.push_back(name);
            SetSectionName(section.header, name);
            section.header.Misc.VirtualSize = size;
            section.header.VirtualAddress = section.rva;
            section.header.Characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ;
            sections.push_back(std::move(section));
        }
    }

    const uint32_t totalSections = static_cast<uint32_t>(sections.size());
    if (totalSections > 96) {
        error = L"Too many sections after scrambling.";
        return false;
    }
    const DWORD newSizeOfImage = (std::max)(nextRva, static_cast<uint32_t>(originalSizeOfImage));
    const size_t sectionTableEnd = sectionTable + static_cast<size_t>(totalSections) * sizeof(IMAGE_SECTION_HEADER);
    const uint32_t newSizeOfHeaders =
        AlignUp(static_cast<uint32_t>((std::max)(static_cast<size_t>(originalSizeOfHeaders), sectionTableEnd)), fileAlignment);

    uint32_t cursor = newSizeOfHeaders;
    for (size_t i = 0; i < sections.size(); ++i) {
        OutSection& section = sections[i];
        if (section.raw.empty() && section.header.SizeOfRawData == 0 && !section.isNew) {
            section.header.PointerToRawData = 0;
            section.header.SizeOfRawData = 0;
            continue;
        }
        uint32_t rawSize = AlignUp(static_cast<uint32_t>(section.raw.size()), fileAlignment);
        if (rawSize == 0) {
            rawSize = fileAlignment;
        }
        if (options.shiftSectionData && i > 0) {
            cursor += static_cast<uint32_t>(1 + rng() % 4) * fileAlignment;
        }
        section.raw.resize(rawSize, 0);
        section.header.PointerToRawData = cursor;
        section.header.SizeOfRawData = rawSize;
        cursor += rawSize;
    }

    std::vector<uint8_t> overlay;
    if (!options.removeUselessData && maxRawEnd < data.size()) {
        overlay.assign(data.begin() + static_cast<std::ptrdiff_t>(maxRawEnd), data.end());
    }
    const size_t totalSize = static_cast<size_t>(cursor) + overlay.size();
    out.assign(totalSize, 0);

    const size_t headerCopy = (std::min)(static_cast<size_t>(originalSizeOfHeaders), data.size());
    std::memcpy(out.data(), data.data(), headerCopy);

    WriteAt<WORD>(out, ntOffset + 6, static_cast<WORD>(totalSections));
    if (options.scrambleHeaders) {
        const uint32_t timestamp = rng();
        WriteAt<DWORD>(out, ntOffset + 8, timestamp);
        WriteAt<DWORD>(out, optOffset + 64, rng());
        for (size_t i = 2; i < 0x3C; ++i) {
            out[i] = static_cast<uint8_t>(rng() & 0xFF);
        }
        for (size_t i = 0x40; i < ntOffset && i < out.size(); ++i) {
            out[i] = static_cast<uint8_t>(rng() & 0xFF);
        }
    }
    WriteAt<DWORD>(out, optOffset + 56, newSizeOfImage);
    WriteAt<DWORD>(out, optOffset + 60, newSizeOfHeaders);

    if (options.removeUselessData) {
        setDirectory(out, IMAGE_DIRECTORY_ENTRY_SECURITY, 0, 0);
    }
    if (options.removeDebugData) {
        setDirectory(out, IMAGE_DIRECTORY_ENTRY_DEBUG, 0, 0);
    }
    if (options.modifyImportTable) {
        setDirectory(out, IMAGE_DIRECTORY_ENTRY_BOUND_IMPORT, 0, 0);
        for (const NewDirectory& directory : newDirectories) {
            setDirectory(out, directory.index, directory.rva, directory.size);
        }
    }

    for (size_t i = 0; i < sections.size(); ++i) {
        const OutSection& section = sections[i];
        std::memcpy(out.data() + sectionTable + i * sizeof(IMAGE_SECTION_HEADER), &section.header, sizeof(IMAGE_SECTION_HEADER));
        if (!section.raw.empty()) {
            std::memcpy(out.data() + section.header.PointerToRawData, section.raw.data(), section.raw.size());
        }
    }
    if (!overlay.empty()) {
        std::memcpy(out.data() + cursor, overlay.data(), overlay.size());
    }

    PeInfo verification;
    std::wstring verifyError;
    if (!ParsePeHeaders(out, verification, verifyError) || !verification.isDll) {
        out.clear();
        error = L"The scrambled DLL failed self-validation: " + verifyError;
        return false;
    }
    error.clear();
    return true;
}

bool WriteDllFile(const std::wstring& path, const std::vector<uint8_t>& bytes, std::wstring& error) {
    UniqueHandle file(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) {
        error = L"Cannot create " + path + L": " + FormatWin32Error(GetLastError());
        return false;
    }
    size_t offset = 0;
    while (offset < bytes.size()) {
        const DWORD chunk = static_cast<DWORD>((std::min)(bytes.size() - offset, static_cast<size_t>(0x10000000)));
        DWORD written = 0;
        if (WriteFile(file.get(), bytes.data() + offset, chunk, &written, nullptr) == FALSE || written == 0) {
            error = L"Cannot write " + path + L": " + FormatWin32Error(GetLastError());
            return false;
        }
        offset += written;
    }
    if (FlushFileBuffers(file.get()) == FALSE) {
        error = L"Cannot flush " + path + L": " + FormatWin32Error(GetLastError());
        return false;
    }
    error.clear();
    return true;
}
