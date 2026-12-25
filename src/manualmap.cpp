#include "manualmap.h"

#include <algorithm>
#include <cstring>

namespace {

constexpr DWORD kManualMapTimeoutMs = 10000;
constexpr DWORD kPollIntervalMs = 25;
constexpr size_t kMaxTlsCallbacks = 32;
constexpr DWORD kResultSentinel = 0xFFFFFFFFu;
constexpr size_t kStubBufferSize = 0x1000;
constexpr size_t kStubResultOffset = 0x800;

size_t AlignUp(size_t value, size_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

bool RangeOk(size_t size, uint64_t offset, uint64_t length) {
    return offset <= size && length <= size - offset;
}

bool ReadImageCString(const std::vector<uint8_t>& image, DWORD rva, std::string& out) {
    out.clear();
    if (rva >= image.size()) {
        return false;
    }
    size_t offset = rva;
    while (offset < image.size()) {
        const char c = static_cast<char>(image[offset++]);
        if (c == '\0') {
            return true;
        }
        out.push_back(c);
        if (out.size() > 512) {
            return false;
        }
    }
    return false;
}

bool ReadImagePointer(const std::vector<uint8_t>& image, size_t offset, uintptr_t& value) {
    if (!RangeOk(image.size(), offset, sizeof(uintptr_t))) {
        return false;
    }
    std::memcpy(&value, image.data() + offset, sizeof(value));
    return true;
}

bool WriteImagePointer(std::vector<uint8_t>& image, size_t offset, uintptr_t value) {
    if (!RangeOk(image.size(), offset, sizeof(uintptr_t))) {
        return false;
    }
    std::memcpy(image.data() + offset, &value, sizeof(value));
    return true;
}

struct CodeBuilder {
    std::vector<uint8_t> bytes;

    void u8(uint8_t value) { bytes.push_back(value); }
    void u32(uint32_t value) {
        for (int i = 0; i < 4; ++i) {
            u8(static_cast<uint8_t>(value >> (8 * i)));
        }
    }
    void u64(uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            u8(static_cast<uint8_t>(value >> (8 * i)));
        }
    }

    void prologue() {
        if constexpr (kInjectorIs64) {
            u8(0x48); u8(0x83); u8(0xEC); u8(0x28);
        }
    }

    void call3(uintptr_t fn, uintptr_t a1, uint32_t a2, uintptr_t a3) {
        if constexpr (kInjectorIs64) {
            u8(0x48); u8(0xB9); u64(a1);
            u8(0xBA); u32(a2);
            u8(0x49); u8(0xB8); u64(a3);
            u8(0x48); u8(0xB8); u64(fn);
            u8(0xFF); u8(0xD0);
        } else {
            u8(0x68); u32(static_cast<uint32_t>(a3));
            u8(0x68); u32(a2);
            u8(0x68); u32(static_cast<uint32_t>(a1));
            u8(0xB8); u32(static_cast<uint32_t>(fn));
            u8(0xFF); u8(0xD0);
        }
    }

    void movEax(uint32_t value) {
        u8(0xB8);
        u32(value);
    }

    void storeEax(uintptr_t resultAddress) {
        if constexpr (kInjectorIs64) {
            u8(0x48); u8(0xB9); u64(resultAddress);
            u8(0x89); u8(0x01);
        } else {
            u8(0xB9); u32(static_cast<uint32_t>(resultAddress));
            u8(0x89); u8(0x01);
        }
    }

    void spin() {
        u8(0xEB); u8(0xFE);
    }
};

DWORD ProtectionForSection(DWORD characteristics) {
    const bool execute = (characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
    const bool read = (characteristics & IMAGE_SCN_MEM_READ) != 0;
    const bool write = (characteristics & IMAGE_SCN_MEM_WRITE) != 0;
    if (execute) {
        if (write) return PAGE_EXECUTE_READWRITE;
        return read ? PAGE_EXECUTE_READ : PAGE_EXECUTE;
    }
    if (write) return PAGE_READWRITE;
    return read ? PAGE_READONLY : PAGE_NOACCESS;
}

}

bool ManualMapDll(const TargetProcess& target, const std::vector<uint8_t>& file, const PeInfo& pe,
                  const std::wstring& dllPath, bool eraseHeaders, bool disableExceptionSupport, bool disableSehValidation,
                  const LogFn& log, std::wstring& summary, std::wstring& err) {
    const auto emit = [&](const std::wstring& line) {
        if (log) {
            log(line);
        }
    };

    if (pe.is64 != kInjectorIs64) {
        err = L"DLL bitness does not match this injector build.";
        return false;
    }

    const size_t imageSize = pe.sizeOfImage;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(file.data());
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(file.data() + static_cast<size_t>(dos->e_lfanew));
    const IMAGE_DATA_DIRECTORY* directories = nt->OptionalHeader.DataDirectory;
    const IMAGE_SECTION_HEADER* sections = IMAGE_FIRST_SECTION(nt);
    const uint64_t preferredBase = pe.imageBase;
    const size_t headersSize = pe.sizeOfHeaders;

    std::vector<uint8_t> image(imageSize, 0);
    if (headersSize > file.size() || headersSize > imageSize) {
        err = L"SizeOfHeaders exceeds the file or image.";
        return false;
    }
    std::memcpy(image.data(), file.data(), headersSize);
    for (WORD i = 0; i < pe.sectionCount; ++i) {
        const IMAGE_SECTION_HEADER& section = sections[i];
        if (section.SizeOfRawData == 0) {
            continue;
        }
        const size_t destination = section.VirtualAddress;
        if (destination >= imageSize) {
            err = L"Section " + std::to_wstring(i) + L" starts outside SizeOfImage.";
            return false;
        }
        const size_t copySize = std::min<size_t>(section.SizeOfRawData, imageSize - destination);
        std::memcpy(image.data() + destination, file.data() + section.PointerToRawData, copySize);
    }

    std::vector<DWORD> tlsCallbackRvas;
    {
        const IMAGE_DATA_DIRECTORY& tlsDirectory = directories[IMAGE_DIRECTORY_ENTRY_TLS];
        if (tlsDirectory.VirtualAddress != 0) {
            if (tlsDirectory.Size < sizeof(IMAGE_TLS_DIRECTORY) ||
                !RangeOk(imageSize, tlsDirectory.VirtualAddress, sizeof(IMAGE_TLS_DIRECTORY))) {
                err = L"TLS directory is malformed or lies outside the image.";
                return false;
            }
            const auto* tls = reinterpret_cast<const IMAGE_TLS_DIRECTORY*>(image.data() + tlsDirectory.VirtualAddress);
            const uint64_t callbacksVa = tls->AddressOfCallBacks;
            if (callbacksVa != 0) {
                if (callbacksVa < preferredBase ||
                    !RangeOk(imageSize, callbacksVa - preferredBase, sizeof(uintptr_t))) {
                    err = L"TLS callback array lies outside the image.";
                    return false;
                }
                size_t offset = static_cast<size_t>(callbacksVa - preferredBase);
                for (;;) {
                    uintptr_t callback = 0;
                    if (!ReadImagePointer(image, offset, callback)) {
                        err = L"TLS callback array is not terminated inside the image.";
                        return false;
                    }
                    if (callback == 0) {
                        break;
                    }
                    if (tlsCallbackRvas.size() >= kMaxTlsCallbacks) {
                        err = L"DLL has more than 32 TLS callbacks.";
                        return false;
                    }
                    if (callback < preferredBase || callback - preferredBase >= imageSize) {
                        err = L"TLS callback address lies outside the image.";
                        return false;
                    }
                    tlsCallbackRvas.push_back(static_cast<DWORD>(callback - preferredBase));
                    offset += sizeof(uintptr_t);
                }
            }
        }
    }

    DWORD exceptionTableRva = 0;
    DWORD exceptionEntryCount = 0;
    if constexpr (kInjectorIs64) {
        const IMAGE_DATA_DIRECTORY& exceptionDirectory = directories[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
        if (!disableSehValidation && exceptionDirectory.VirtualAddress != 0 && exceptionDirectory.Size >= 12) {
            if (!RangeOk(imageSize, exceptionDirectory.VirtualAddress, exceptionDirectory.Size)) {
                err = L"Exception directory lies outside the image.";
                return false;
            }
            exceptionTableRva = exceptionDirectory.VirtualAddress;
            exceptionEntryCount = exceptionDirectory.Size / 12;
        }
    }

    const uintptr_t remoteBase = target.Alloc(imageSize, PAGE_EXECUTE_READWRITE);
    if (remoteBase == 0) {
        err = L"VirtualAllocEx(" + std::to_wstring(imageSize) + L" bytes) failed: " + FormatWin32Error(GetLastError());
        return false;
    }
    const auto failBase = [&](std::wstring message) {
        target.Free(remoteBase);
        err = std::move(message);
        return false;
    };
    emit(L"Remote image allocated at " + HexValue(remoteBase) + L" (" + std::to_wstring(imageSize) + L" bytes).");

    const int64_t delta = static_cast<int64_t>(remoteBase - preferredBase);
    size_t relocationCount = 0;
    if (delta != 0) {
        const IMAGE_DATA_DIRECTORY& relocDirectory = directories[IMAGE_DIRECTORY_ENTRY_BASERELOC];
        if (relocDirectory.VirtualAddress == 0) {
            return failBase(L"The DLL needs relocations (preferred base " + HexValue(static_cast<uintptr_t>(preferredBase)) +
                            L") but has no base relocation directory.");
        }
        if (!RangeOk(imageSize, relocDirectory.VirtualAddress, relocDirectory.Size)) {
            return failBase(L"Base relocation directory lies outside the image.");
        }
        const size_t end = static_cast<size_t>(relocDirectory.VirtualAddress) + relocDirectory.Size;
        size_t offset = relocDirectory.VirtualAddress;
        while (offset + sizeof(IMAGE_BASE_RELOCATION) <= end) {
            IMAGE_BASE_RELOCATION block{};
            std::memcpy(&block, image.data() + offset, sizeof(block));
            if (block.SizeOfBlock < sizeof(IMAGE_BASE_RELOCATION) || offset + block.SizeOfBlock > end) {
                return failBase(L"Malformed base relocation block.");
            }
            const size_t entryCount = (block.SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / sizeof(WORD);
            const auto* entries = reinterpret_cast<const WORD*>(image.data() + offset + sizeof(IMAGE_BASE_RELOCATION));
            for (size_t i = 0; i < entryCount; ++i) {
                const WORD entry = entries[i];
                const WORD type = static_cast<WORD>(entry >> 12);
                const WORD pageOffset = static_cast<WORD>(entry & 0x0FFF);
                if (type == IMAGE_REL_BASED_ABSOLUTE) {
                    continue;
                }
                const size_t targetOffset = static_cast<size_t>(block.VirtualAddress) + pageOffset;
                if constexpr (kInjectorIs64) {
                    if (type != IMAGE_REL_BASED_DIR64) {
                        return failBase(L"Unsupported relocation type " + std::to_wstring(type) + L" in this x64 DLL.");
                    }
                    if (!RangeOk(imageSize, targetOffset, sizeof(uint64_t))) {
                        return failBase(L"Relocation target lies outside the image.");
                    }
                    int64_t value = 0;
                    std::memcpy(&value, image.data() + targetOffset, sizeof(value));
                    value += delta;
                    std::memcpy(image.data() + targetOffset, &value, sizeof(value));
                } else {
                    if (type != IMAGE_REL_BASED_HIGHLOW) {
                        return failBase(L"Unsupported relocation type " + std::to_wstring(type) + L" in this x86 DLL.");
                    }
                    if (!RangeOk(imageSize, targetOffset, sizeof(uint32_t))) {
                        return failBase(L"Relocation target lies outside the image.");
                    }
                    int32_t value = 0;
                    std::memcpy(&value, image.data() + targetOffset, sizeof(value));
                    value += static_cast<int32_t>(delta);
                    std::memcpy(image.data() + targetOffset, &value, sizeof(value));
                }
                ++relocationCount;
            }
            offset += block.SizeOfBlock;
        }
    }

    std::vector<std::pair<std::wstring, ModuleEntry>> moduleCache;
    const auto resolveModule = [&](const std::wstring& moduleName, ModuleEntry& module) {
        const std::wstring key = ToLower(moduleName);
        for (const auto& cached : moduleCache) {
            if (cached.first == key) {
                module = cached.second;
                return true;
            }
        }
        std::wstring localError;
        if (!target.EnsureModuleLoaded(moduleName, module, log, localError)) {
            err = localError;
            return false;
        }
        moduleCache.emplace_back(key, module);
        return true;
    };

    using ResolveThunkFn = std::function<bool(const ModuleEntry&, uintptr_t, uintptr_t&)>;
    const ResolveThunkFn resolveThunk = [&](const ModuleEntry& module, uintptr_t thunk, uintptr_t& resolved) {
        std::wstring localError;
        if (thunk & (static_cast<uintptr_t>(1) << (sizeof(uintptr_t) * 8 - 1))) {
            const WORD ordinal = static_cast<WORD>(thunk & 0xFFFF);
            if (!target.ResolveExportByOrdinal(module, ordinal, resolved, log, localError)) {
                err = L"Import " + module.name + L" ordinal " + std::to_wstring(ordinal) + L": " + localError;
                return false;
            }
            return true;
        }
        if (!RangeOk(imageSize, thunk, 2)) {
            err = L"Import name RVA lies outside the image for " + module.name + L".";
            return false;
        }
        std::string functionName;
        if (!ReadImageCString(image, static_cast<DWORD>(thunk + 2), functionName)) {
            err = L"Malformed import name for " + module.name + L".";
            return false;
        }
        if (!target.ResolveExport(module, functionName, resolved, log, localError)) {
            err = L"Import " + module.name + L"!" + WidenAscii(functionName) + L": " + localError;
            return false;
        }
        return true;
    };

    size_t importCount = 0;
    const IMAGE_DATA_DIRECTORY& importDirectory = directories[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (importDirectory.VirtualAddress != 0) {
        if (importDirectory.Size < sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
            return failBase(L"Import directory is too small.");
        }
        for (DWORD index = 0; index < 256; ++index) {
            const size_t descriptorOffset =
                static_cast<size_t>(importDirectory.VirtualAddress) + static_cast<size_t>(index) * sizeof(IMAGE_IMPORT_DESCRIPTOR);
            if (!RangeOk(imageSize, descriptorOffset, sizeof(IMAGE_IMPORT_DESCRIPTOR))) {
                return failBase(L"Import descriptor lies outside the image.");
            }
            IMAGE_IMPORT_DESCRIPTOR descriptor{};
            std::memcpy(&descriptor, image.data() + descriptorOffset, sizeof(descriptor));
            if (descriptor.Name == 0 && descriptor.FirstThunk == 0) {
                break;
            }
            if (descriptor.Name == 0 || descriptor.FirstThunk == 0) {
                return failBase(L"Malformed import descriptor.");
            }
            std::string moduleNameAscii;
            if (!ReadImageCString(image, descriptor.Name, moduleNameAscii)) {
                return failBase(L"Cannot read an imported module name.");
            }
            const std::wstring moduleName = WidenAscii(moduleNameAscii);
            ModuleEntry module{};
            if (!resolveModule(moduleName, module)) {
                return failBase(err);
            }
            const DWORD nameTableRva = descriptor.OriginalFirstThunk != 0 ? descriptor.OriginalFirstThunk : descriptor.FirstThunk;
            for (size_t slot = 0; slot < 65536; ++slot) {
                uintptr_t thunk = 0;
                if (!ReadImagePointer(image, static_cast<size_t>(nameTableRva) + slot * sizeof(uintptr_t), thunk)) {
                    return failBase(L"Import thunk table for " + moduleName + L" lies outside the image.");
                }
                if (thunk == 0) {
                    break;
                }
                uintptr_t resolved = 0;
                if (!resolveThunk(module, thunk, resolved)) {
                    return failBase(err);
                }
                if (!WriteImagePointer(image, static_cast<size_t>(descriptor.FirstThunk) + slot * sizeof(uintptr_t), resolved)) {
                    return failBase(L"Import address table for " + moduleName + L" lies outside the image.");
                }
                ++importCount;
            }
        }
    }

    struct DelayDescriptor {
        DWORD attributes;
        DWORD dllName;
        DWORD moduleHandle;
        DWORD iat;
        DWORD intTable;
        DWORD boundIat;
        DWORD unloadIat;
        DWORD timestamp;
    };
    size_t delayImportCount = 0;
    const IMAGE_DATA_DIRECTORY& delayDirectory = directories[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
    if (delayDirectory.VirtualAddress != 0) {
        if (delayDirectory.Size < sizeof(DelayDescriptor)) {
            return failBase(L"Delay-import directory is too small.");
        }
        for (DWORD index = 0; index < 256; ++index) {
            const size_t descriptorOffset =
                static_cast<size_t>(delayDirectory.VirtualAddress) + static_cast<size_t>(index) * sizeof(DelayDescriptor);
            if (!RangeOk(imageSize, descriptorOffset, sizeof(DelayDescriptor))) {
                return failBase(L"Delay-import descriptor lies outside the image.");
            }
            DelayDescriptor descriptor{};
            std::memcpy(&descriptor, image.data() + descriptorOffset, sizeof(descriptor));
            if (descriptor.dllName == 0 && descriptor.iat == 0) {
                break;
            }
            const bool rvaBased = (descriptor.attributes & 1) != 0;
            const auto toRva = [&](DWORD value) -> DWORD {
                if (rvaBased) {
                    return value;
                }
                if (value < preferredBase) {
                    return 0;
                }
                const uint64_t rva = value - preferredBase;
                return rva < imageSize ? static_cast<DWORD>(rva) : 0;
            };
            const DWORD nameRva = toRva(descriptor.dllName);
            const DWORD nameTableRva = toRva(descriptor.intTable);
            const DWORD iatRva = toRva(descriptor.iat);
            if (nameRva == 0 || nameTableRva == 0 || iatRva == 0) {
                return failBase(L"Malformed delay-import descriptor (unsupported attributes 0x" +
                                HexValue(descriptor.attributes) + L").");
            }
            std::string moduleNameAscii;
            if (!ReadImageCString(image, nameRva, moduleNameAscii)) {
                return failBase(L"Cannot read a delay-imported module name.");
            }
            const std::wstring moduleName = WidenAscii(moduleNameAscii);
            ModuleEntry module{};
            if (!resolveModule(moduleName, module)) {
                return failBase(err);
            }
            for (size_t slot = 0; slot < 65536; ++slot) {
                uintptr_t thunk = 0;
                if (!ReadImagePointer(image, static_cast<size_t>(nameTableRva) + slot * sizeof(uintptr_t), thunk)) {
                    return failBase(L"Delay-import name table for " + moduleName + L" lies outside the image.");
                }
                if (thunk == 0) {
                    break;
                }
                uintptr_t resolved = 0;
                if (!resolveThunk(module, thunk, resolved)) {
                    return failBase(err);
                }
                if (!WriteImagePointer(image, static_cast<size_t>(iatRva) + slot * sizeof(uintptr_t), resolved)) {
                    return failBase(L"Delay-import address table for " + moduleName + L" lies outside the image.");
                }
                ++delayImportCount;
            }
        }
    }

    if (!target.Write(remoteBase, image.data(), image.size())) {
        return failBase(L"WriteProcessMemory(" + std::to_wstring(image.size()) + L" bytes) failed: " +
                        FormatWin32Error(GetLastError()));
    }

    if (eraseHeaders) {
        const size_t eraseSize = std::min(headersSize, imageSize);
        std::vector<uint8_t> zeros(eraseSize, 0);
        if (!target.Write(remoteBase, zeros.data(), zeros.size())) {
            return failBase(L"Zeroing the PE headers failed: " + FormatWin32Error(GetLastError()));
        }
        emit(L"Erased PE headers (" + std::to_wstring(eraseSize) + L" bytes).");
    }

    if (nt->OptionalHeader.SectionAlignment >= 0x1000) {
        for (WORD i = 0; i < pe.sectionCount; ++i) {
            const IMAGE_SECTION_HEADER& section = sections[i];
            size_t size = section.Misc.VirtualSize != 0 ? section.Misc.VirtualSize : section.SizeOfRawData;
            if (size == 0 || section.VirtualAddress >= imageSize) {
                continue;
            }
            size = std::min<size_t>(size, imageSize - section.VirtualAddress);
            size = std::min<size_t>(AlignUp(size, 0x1000), imageSize - section.VirtualAddress);
            const DWORD protection = ProtectionForSection(section.Characteristics);
            if (!target.Protect(remoteBase + section.VirtualAddress, size, protection)) {
                emit(L"Warning: VirtualProtectEx failed for section " + std::to_wstring(i) + L" at " +
                     HexValue(remoteBase + section.VirtualAddress) + L": " + FormatWin32Error(GetLastError()) +
                     L"; page left writable.");
            }
        }
        if (!target.Protect(remoteBase, headersSize, PAGE_READONLY)) {
            emit(L"Warning: VirtualProtectEx failed for the header page: " + FormatWin32Error(GetLastError()) + L".");
        }
    } else {
        emit(L"Note: SectionAlignment is below 0x1000; image pages were left RWX.");
    }

    uintptr_t rtlAddFunctionTable = 0;
    bool registerUnwind = false;
    if constexpr (kInjectorIs64) {
        if (!disableExceptionSupport && exceptionEntryCount > 0) {
            std::wstring localError;
            if (target.ResolveImport(L"ntdll.dll", "RtlAddFunctionTable", rtlAddFunctionTable, log, localError)) {
                registerUnwind = true;
            } else {
                emit(L"Warning: RtlAddFunctionTable is unavailable (" + localError +
                     L"); x64 unwind tables are not registered.");
            }
        }
    }

    const uintptr_t stubBase = target.Alloc(kStubBufferSize, PAGE_EXECUTE_READWRITE);
    if (stubBase == 0) {
        return failBase(L"VirtualAllocEx for the loader stub failed: " + FormatWin32Error(GetLastError()));
    }
    const uintptr_t resultAddress = stubBase + kStubResultOffset;

    CodeBuilder code;
    code.prologue();
    for (const DWORD rva : tlsCallbackRvas) {
        code.call3(remoteBase + rva, remoteBase, 1, 0);
    }
    if constexpr (kInjectorIs64) {
        if (registerUnwind) {
            code.call3(rtlAddFunctionTable, remoteBase + exceptionTableRva, exceptionEntryCount, remoteBase);
        }
    }
    if (pe.entryPointRva != 0) {
        code.call3(remoteBase + pe.entryPointRva, remoteBase, 1, 0);
    } else {
        code.movEax(1);
    }
    code.storeEax(resultAddress);
    code.spin();

    if (code.bytes.size() > kStubResultOffset) {
        target.Free(stubBase);
        return failBase(L"Internal error: loader stub exceeds its buffer.");
    }

    const DWORD sentinel = kResultSentinel;
    if (!target.Write(stubBase, code.bytes.data(), code.bytes.size()) ||
        !target.Write(resultAddress, &sentinel, sizeof(sentinel))) {
        const DWORD error = GetLastError();
        target.Free(stubBase);
        return failBase(L"Writing the loader stub failed: " + FormatWin32Error(error));
    }

    emit(L"Image written: " + std::to_wstring(relocationCount) + L" relocation(s), " + std::to_wstring(importCount) +
         L" import(s), " + std::to_wstring(delayImportCount) + L" delay import(s), " +
         std::to_wstring(tlsCallbackRvas.size()) + L" TLS callback(s)" +
         (registerUnwind ? L", " + std::to_wstring(exceptionEntryCount) + L" unwind entries" : std::wstring()) + L".");
    if (pe.entryPointRva != 0) {
        emit(L"Running loader stub at " + HexValue(stubBase) + L"; entry point " + HexValue(remoteBase + pe.entryPointRva) + L".");
    } else {
        emit(L"Running loader stub at " + HexValue(stubBase) + L"; DLL has no entry point.");
    }

    DWORD threadId = 0;
    UniqueHandle thread(CreateRemoteThread(target.handle(), nullptr, 0,
                                           reinterpret_cast<LPTHREAD_START_ROUTINE>(stubBase), nullptr, 0, &threadId));
    if (!thread) {
        const DWORD error = GetLastError();
        target.Free(stubBase);
        return failBase(L"CreateRemoteThread(loader stub) failed: " + FormatWin32Error(error));
    }

    DWORD result = kResultSentinel;
    const ULONGLONG start = GetTickCount64();
    bool finished = false;
    bool crashed = false;
    DWORD exitCode = STILL_ACTIVE;
    while (GetTickCount64() - start < kManualMapTimeoutMs) {
        if (target.Read(resultAddress, &result, sizeof(result)) && result != kResultSentinel) {
            finished = true;
            break;
        }
        if (WaitForSingleObject(thread.get(), 0) == WAIT_OBJECT_0) {
            GetExitCodeThread(thread.get(), &exitCode);
            if (target.Read(resultAddress, &result, sizeof(result)) && result != kResultSentinel) {
                finished = true;
            } else {
                crashed = true;
            }
            break;
        }
        Sleep(kPollIntervalMs);
    }

    if (!finished) {
        if (crashed) {
            target.Free(stubBase);
            err = L"Loader thread exited with code " + HexValue(exitCode) + L" before the entry point returned (" +
                  HexValue(exitCode) + L"). The mapped image was left at " + HexValue(remoteBase) + L".";
            return false;
        }
        TerminateThread(thread.get(), 0);
        target.Free(stubBase);
        err = L"Timed out after 10 s waiting for the DLL entry point; the loader thread was terminated and the mapped "
              L"image at " + HexValue(remoteBase) + L" was left in the target.";
        return false;
    }

    TerminateThread(thread.get(), 0);
    target.Free(stubBase);

    if (result == 0) {
        target.Free(remoteBase);
        err = L"Manual map failed: the DLL entry point returned FALSE.";
        return false;
    }

    summary = L"Manually mapped " + BaseName(dllPath) + L" at " + HexValue(remoteBase) + L" (" +
              std::to_wstring(relocationCount) + L" relocations, " + std::to_wstring(importCount + delayImportCount) +
              L" imports, " + std::to_wstring(tlsCallbackRvas.size()) + L" TLS callbacks" +
              (eraseHeaders ? L", headers erased" : L"") + L").";
    err.clear();
    return true;
}
