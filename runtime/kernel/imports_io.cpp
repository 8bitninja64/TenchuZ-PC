// File system imports. Guest device roots map onto host directories.
#include "kernel.h"
#include "filesystem.h"
#include "guest/host.h"
#include "xdvdfs.h"
#include "host/settings.h"
#include "zip_mods.h"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <optional>
#include <map>
#include <mutex>
#include <shared_mutex>

using namespace tz;

namespace {

struct Mount {
    std::filesystem::path directory;
    std::shared_ptr<DiscImage> disc;
};
std::shared_mutex mountMutex;
std::map<std::string, Mount> mounts;

// Where a guest path leads: a host file or directory, or an entry of a disc image.
struct Location {
    std::filesystem::path host;
    std::shared_ptr<DiscImage> disc;
    std::string discPath;  // '/' separated, relative to the disc root
};

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(tolower(c)); });
    return text;
}

// The game's own files for zip mods (gamePathFor, comparing contents): the "game" mount, a
// disc image or a folder (indexed by lower-case path, since a folder can be case-sensitive).
zipmods::GameAccess gameAccess() {
    Mount mount;
    {
        std::shared_lock lock(mountMutex);
        if (auto it = mounts.find("game"); it != mounts.end()) mount = it->second;
    }
    zipmods::GameAccess access;
    if (mount.disc) {
        access.isFile = [disc = mount.disc](const std::string& path) {
            const auto* entry = disc->find(path);
            return entry && !entry->directory;
        };
        access.read = [disc = mount.disc](const std::string& path, std::vector<uint8_t>& data) {
            return disc->readFile(path, data);
        };
        return access;
    }
    auto files = std::make_shared<std::map<std::string, std::filesystem::path>>();
    std::error_code error;
    if (!mount.directory.empty())
        for (auto it = std::filesystem::recursive_directory_iterator(
                 mount.directory, std::filesystem::directory_options::skip_permission_denied, error);
             !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error)) {
            if (!it->is_regular_file(error)) continue;
            const auto relative = std::filesystem::relative(it->path(), mount.directory, error).generic_u8string();
            (*files)[lower(std::string(relative.begin(), relative.end()))] = it->path();
        }
    access.isFile = [files](const std::string& path) { return files->count(lower(path)) != 0; };
    access.read = [files](const std::string& path, std::vector<uint8_t>& data) {
        auto it = files->find(lower(path));
        if (it == files->end()) return false;
        std::ifstream file(it->second, std::ios::binary);
        data.assign(std::istreambuf_iterator<char>(file), {});
        return bool(file) || file.eof();
    };
    return access;
}

// File mods: mods/files/<mod name>/<path on the disc> replaces that file of the game (DATA/...).
// A mod can also be the zip as downloaded (mods/files/<mod name>.zip, ISO layout with or
// without DATA/ and a top folder): its files that differ from the game are extracted once into
// mods/cache/<mod name>/ (zip_mods.cpp). Mods apply in alphabetical order of their names, so a
// later one wins a file both replace. Matching ignores case (the disc does). Indexed once, at
// the first file opened.
const std::map<std::string, std::filesystem::path>& fileMods() {
    static const auto index = [] {
        std::map<std::string, std::filesystem::path> files;
        if (!host::settings().fileMods) return files;
        std::error_code error;
        const auto root = host::modsDirectory() / "files";
        if (!std::filesystem::is_directory(root, error)) return files;
        struct Mod {
            std::filesystem::path name, path;
            bool zip = false;
            bool operator<(const Mod& other) const { return name < other.name; }
        };
        std::vector<Mod> mods;
        for (const auto& entry : std::filesystem::directory_iterator(root, error)) {
            if (entry.is_directory(error)) {
                mods.push_back({entry.path().filename(), entry.path()});
            } else if (entry.is_regular_file(error) && lower(utf8(entry.path().extension())) == ".zip") {
                mods.push_back({entry.path().stem(), entry.path(), true});
            }
        }
        std::sort(mods.begin(), mods.end());
        std::optional<zipmods::GameAccess> game;
        for (const auto& mod : mods) {
            std::filesystem::path folder = mod.path;
            if (mod.zip) {
                if (!game) game = gameAccess();
                folder = host::modsDirectory() / "cache" / mod.name;
                const auto start = std::chrono::steady_clock::now();
                const auto result = zipmods::install(mod.path, folder, *game);
                if (!result.ok) {
                    logf("[mods] %s: not installed: %s", utf8(mod.path.filename()).c_str(), result.error.c_str());
                    continue;
                }
                if (!result.cached)
                    logf("[mods] %s: %zu game files, %zu differ from this game (installed in %.1f s%s)",
                         utf8(mod.path.filename()).c_str(), result.gameFiles, result.changed,
                         std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(),
                         result.duplicates ? ", repeated paths: first one used" : "");
            }
            size_t count = 0;
            for (auto it = std::filesystem::recursive_directory_iterator(
                     folder, std::filesystem::directory_options::skip_permission_denied, error);
                 !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error)) {
                if (!it->is_regular_file(error)) continue;
                const auto relative = std::filesystem::relative(it->path(), folder, error).generic_u8string();
                files[lower(std::string(relative.begin(), relative.end()))] = it->path();
                ++count;
            }
            logf("[mods] %s: %zu files", utf8(mod.path.filename()).c_str(), count);
        }
        // Caches of zips that were removed (only our own folders and stamps in mods/cache).
        const auto cache = host::modsDirectory() / "cache";
        std::vector<std::filesystem::path> stale;
        for (const auto& entry : std::filesystem::directory_iterator(cache, error)) {
            auto name = entry.path().filename();
            if (name.extension() == ".source") name = name.stem();
            if (std::none_of(mods.begin(), mods.end(), [&](const Mod& m) { return m.zip && m.name == name; }))
                stale.push_back(entry.path());
        }
        for (const auto& path : stale) std::filesystem::remove_all(path, error);
        return files;
    }();
    return index;
}

struct FileObject : KernelObject {
    FileObject() : KernelObject(Kind::File) {}
    ~FileObject() override { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
    HANDLE handle = INVALID_HANDLE_VALUE;
    std::filesystem::path path;
    std::shared_ptr<DiscImage> disc;  // files on a disc image: no handle
    std::string discPath;
    DiscImage::Entry entry;
    std::string guestPath;
    bool directory = false;
    std::mutex mutex;
    uint64_t position = 0;
};

uint64_t fileTime(const FILETIME& time) { return uint64_t(time.dwHighDateTime) << 32 | time.dwLowDateTime; }

// FILE_NETWORK_OPEN_INFORMATION (56 bytes).
void writeNetworkOpenInfo(uint32_t info, const WIN32_FILE_ATTRIBUTE_DATA& data) {
    const uint64_t size = uint64_t(data.nFileSizeHigh) << 32 | data.nFileSizeLow;
    store64(info + 0, fileTime(data.ftCreationTime));
    store64(info + 8, fileTime(data.ftLastAccessTime));
    store64(info + 16, fileTime(data.ftLastWriteTime));
    store64(info + 24, fileTime(data.ftLastWriteTime));
    store64(info + 32, (size + 0xFFF) & ~0xFFFull);
    store64(info + 40, size);
    const bool directory = data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
    store32(info + 48, directory ? 0x10 : 0x80);
    store32(info + 52, 0);
}

void completeIo(uint32_t ioStatus, uint32_t status, uint32_t information) {
    if (!ioStatus) return;
    store32(ioStatus, status);
    store32(ioStatus + 4, information);
}

// Attributes of a host path or disc entry, in the host's form.
bool attributeData(const Location& location, WIN32_FILE_ATTRIBUTE_DATA& data) {
    data = {};
    if (!location.disc) return GetFileAttributesExW(location.host.c_str(), GetFileExInfoStandard, &data);
    const DiscImage::Entry* entry = location.disc->find(location.discPath);
    if (!entry) return false;
    data.dwFileAttributes = entry->directory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    data.ftCreationTime = data.ftLastAccessTime = data.ftLastWriteTime = location.disc->fileTime();
    data.nFileSizeHigh = DWORD(entry->size >> 32);
    data.nFileSizeLow = DWORD(entry->size);
    return true;
}

bool resolveLocation(const std::string& guestPath, Location& location);

// OBJECT_ATTRIBUTES { root directory handle; ANSI_STRING* name; attributes }
bool resolveAttributes(uint32_t attributes, Location& location, std::string& guestName) {
    const uint32_t root = load32(attributes);
    guestName = loadAnsiString(load32(attributes + 4));
    if (root) {
        auto object = lookupHandleAs<FileObject>(root);
        if (object) {
            std::string relative = guestName;
            std::replace(relative.begin(), relative.end(), '\\', '/');
            while (!relative.empty() && relative.front() == '/') relative.erase(relative.begin());
            location = {};
            if (object->disc) {
                location.disc = object->disc;
                location.discPath = object->discPath.empty() ? relative : object->discPath + "/" + relative;
            } else {
                location.host = object->path / std::filesystem::u8path(relative);
            }
            return true;
        }
    }
    return resolveLocation(guestName, location);
}

// Disc images are read-only: files and directories open as they are, nothing is created.
uint32_t openDiscFile(PPCContext& ctx, uint32_t handleOut, uint32_t access, const Location& location,
                      const std::string& guestName, uint32_t ioStatus, uint32_t disposition, uint32_t options) {
    const DiscImage::Entry* entry = location.disc->find(location.discPath);
    const bool wantDirectory = options & 0x1, wantFile = options & 0x40;
    const bool write = access & (0x40000000 | 0x2 | 0x4 | 0x10000);
    uint32_t status = kStatusSuccess;
    if (!entry) {
        const size_t slash = location.discPath.find_last_of('/');
        const DiscImage::Entry* parent =
            location.disc->find(slash == std::string::npos ? std::string() : location.discPath.substr(0, slash));
        status = disposition == 1 || disposition == 4 ? (parent ? kStatusObjectNameNotFound : kStatusObjectPathNotFound)
                                                      : kStatusAccessDenied;
    } else if (wantFile && entry->directory) {
        status = kStatusFileIsADirectory;
    } else if (wantDirectory && !entry->directory) {
        status = kStatusNotADirectory;
    } else if (disposition == 2) {
        status = kStatusObjectNameCollision;
    } else if (write || disposition == 0 || disposition == 4 || disposition == 5) {
        status = kStatusAccessDenied;
    }
    if (status != kStatusSuccess) {
        TZ_TRACE("file", "[file] open %s -> %08X", guestName.c_str(), status);
        completeIo(ioStatus, status, 0);
        return status;
    }
    auto object = std::make_shared<FileObject>();
    object->disc = location.disc;
    object->discPath = location.discPath;
    object->entry = *entry;
    object->guestPath = guestName;
    object->directory = entry->directory;
    store32(handleOut, createHandle(object));
    completeIo(ioStatus, kStatusSuccess, 1);  // FILE_OPENED
    TZ_TRACE("file", "[file] open %s ok (disc)", guestName.c_str());
    if (traceEnabled("bt")) logf("[bt] open %s from%s", guestName.c_str(), guestBacktrace(ctx).c_str());
    return kStatusSuccess;
}

uint32_t openFile(PPCContext& ctx, uint32_t handleOut, uint32_t access, uint32_t attributes, uint32_t ioStatus,
                  uint32_t disposition, uint32_t options) {
    Location location;
    std::string guestName;
    if (!resolveAttributes(attributes, location, guestName)) {
        TZ_TRACE("file", "[file] unmapped path %s", guestName.c_str());
        completeIo(ioStatus, kStatusObjectPathNotFound, 0);
        return kStatusObjectPathNotFound;
    }
    if (location.disc) return openDiscFile(ctx, handleOut, access, location, guestName, ioStatus, disposition, options);
    const std::filesystem::path& path = location.host;
    const DWORD attributesOnDisk = GetFileAttributesW(path.c_str());
    const bool exists = attributesOnDisk != INVALID_FILE_ATTRIBUTES;
    const bool isDirectory = exists && (attributesOnDisk & FILE_ATTRIBUTE_DIRECTORY);
    const bool wantDirectory = options & 0x1;     // FILE_DIRECTORY_FILE
    const bool wantFile = options & 0x40;         // FILE_NON_DIRECTORY_FILE
    uint32_t status = kStatusSuccess, information = 1;  // FILE_OPENED

    if (exists && wantFile && isDirectory) status = kStatusFileIsADirectory;
    else if (exists && wantDirectory && !isDirectory) status = kStatusNotADirectory;
    else if (!exists && (disposition == 1 || disposition == 4)) {
        status = std::filesystem::exists(path.parent_path()) ? kStatusObjectNameNotFound : kStatusObjectPathNotFound;
    } else if (exists && disposition == 2) {
        status = kStatusObjectNameCollision;
    }
    if (status != kStatusSuccess) {
        TZ_TRACE("file", "[file] open %s -> %08X", guestName.c_str(), status);
        completeIo(ioStatus, status, 0);
        return status;
    }

    auto object = std::make_shared<FileObject>();
    object->path = path;
    object->guestPath = guestName;
    if (isDirectory || (!exists && wantDirectory)) {
        if (!exists) {
            std::error_code error;
            std::filesystem::create_directories(path, error);
            information = 2;  // FILE_CREATED
        }
        object->directory = true;
    } else {
        const bool write = access & (0x40000000 | 0x2 | 0x4 | 0x10000);  // GENERIC_WRITE, FILE_WRITE_DATA, APPEND, DELETE
        DWORD creation = OPEN_EXISTING;
        switch (disposition) {
        case 0: creation = CREATE_ALWAYS; information = 3; break;           // supersede
        case 2: creation = CREATE_NEW; information = 2; break;              // create
        case 3: creation = OPEN_ALWAYS; information = exists ? 1 : 2; break;
        case 4: creation = TRUNCATE_EXISTING; information = 3; break;       // overwrite
        case 5: creation = CREATE_ALWAYS; information = exists ? 3 : 2; break;
        default: break;
        }
        object->handle = CreateFileW(path.c_str(), GENERIC_READ | (write ? GENERIC_WRITE : 0),
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, creation,
                                     FILE_ATTRIBUTE_NORMAL, nullptr);
        if (object->handle == INVALID_HANDLE_VALUE) {
            status = GetLastError() == ERROR_ACCESS_DENIED ? kStatusAccessDenied : kStatusObjectNameNotFound;
            completeIo(ioStatus, status, 0);
            return status;
        }
    }
    store32(handleOut, createHandle(object));
    completeIo(ioStatus, kStatusSuccess, information);
    TZ_TRACE("file", "[file] open %s ok", guestName.c_str());
    if (traceEnabled("bt")) logf("[bt] open %s from%s", guestName.c_str(), guestBacktrace(ctx).c_str());
    (void)ctx;
    return kStatusSuccess;
}

void signalCompletion(uint32_t event, uint32_t apcRoutine, uint32_t apcContext, uint32_t ioStatus) {
    if (event) {
        auto object = lookupHandle(event);
        if (object && object->dispatcher) setEvent(object->dispatcher);
    }
    if (apcRoutine) queueApc(currentThread(), Apc{apcRoutine, {apcContext, ioStatus, 0}});
}

}  // namespace

namespace tz {

void mountDevice(const std::string& root, const std::filesystem::path& directory) {
    std::unique_lock lock(mountMutex);
    mounts[lower(root)] = Mount{directory, nullptr};
}

void mountDevice(const std::string& root, std::shared_ptr<DiscImage> disc) {
    std::unique_lock lock(mountMutex);
    mounts[lower(root)] = Mount{{}, std::move(disc)};
}

void unmountDevice(const std::string& root) {
    std::unique_lock lock(mountMutex);
    mounts.erase(lower(root));
}

bool resolveGuestPath(const std::string& guestPath, std::filesystem::path& hostPath) {
    Location location;
    if (!resolveLocation(guestPath, location) || location.disc) return false;
    hostPath = location.host;
    return true;
}

}  // namespace tz

namespace {

bool resolveLocation(const std::string& guestPath, Location& location) {
    std::string path = guestPath;
    std::replace(path.begin(), path.end(), '/', '\\');
    std::string rootName, rest;
    const std::string lowered = lower(path);
    if (lowered.rfind("\\device\\cdrom0", 0) == 0) {
        rootName = "game";
        rest = path.substr(14);
    } else if (const size_t colon = path.find(':'); colon != std::string::npos) {
        rootName = lower(path.substr(0, colon));
        while (!rootName.empty() && rootName.front() == '\\') rootName.erase(rootName.begin());
        rest = path.substr(colon + 1);
    } else {
        return false;
    }
    Mount mount;
    {
        std::shared_lock lock(mountMutex);
        auto it = mounts.find(rootName);
        if (it == mounts.end()) return false;
        mount = it->second;
    }
    location = {};
    location.disc = mount.disc;
    std::filesystem::path result = mount.directory;
    size_t start = 0;
    while (start <= rest.size()) {
        const size_t end = rest.find('\\', start);
        const std::string part = rest.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (part == "..") return false;
        if (!part.empty() && part != ".") {
            if (mount.disc) location.discPath += (location.discPath.empty() ? "" : "/") + part;
            else result /= std::filesystem::u8path(part);
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    location.host = result;
    if (rootName == "game" && !fileMods().empty()) {
        std::string relative = lower(rest);
        std::replace(relative.begin(), relative.end(), '\\', '/');
        while (!relative.empty() && relative.front() == '/') relative.erase(relative.begin());
        if (auto it = fileMods().find(relative); it != fileMods().end()) {
            TZ_TRACE("mods", "[mods] %s -> %s", guestPath.c_str(), utf8(it->second).c_str());
            location = {};
            location.host = it->second;
        }
    }
    return true;
}

}  // namespace

TZ_IMPORT(NtCreateFile) {
    // (handle*, access, attributes*, ioStatus*, allocationSize*, fileAttributes,
    //  shareAccess, disposition, options [stack])
    const uint32_t options = load32(ctx.r1.u32 + 0x54);
    ctx.r3.u64 = openFile(ctx, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r10.u32, options);
}

TZ_IMPORT(NtOpenFile) {
    // (handle*, access, attributes*, ioStatus*, shareAccess, options)
    ctx.r3.u64 = openFile(ctx, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, 1, ctx.r8.u32);
}

TZ_IMPORT(NtReadFile) {
    // (handle, event, apcRoutine, apcContext, ioStatus*, buffer, length, offset*)
    auto file = lookupHandleAs<FileObject>(ctx.r3.u32);
    if (!file || file->directory) { ctx.r3.u64 = kStatusInvalidHandle; return; }
    const uint32_t ioStatus = ctx.r7.u32, buffer = ctx.r8.u32, length = ctx.r9.u32;
    std::lock_guard lock(file->mutex);
    if (ctx.r10.u32) {
        const uint64_t offset = load64(ctx.r10.u32);
        if (offset != 0xFFFFFFFFFFFFFFFEull) file->position = offset;  // -2: use the file pointer
    }
    DWORD read = 0;
    BOOL ok = TRUE;
    memory->prepareHostWrite(buffer, length);  // ReadFile cannot write write-watched pages
    if (file->disc) {
        const int64_t count = file->disc->read(file->entry, file->position, memory->host(buffer), length);
        ok = count >= 0;
        read = ok ? DWORD(count) : 0;
        if (!ok) SetLastError(ERROR_READ_FAULT);
    } else {
        OVERLAPPED overlapped{};
        overlapped.Offset = uint32_t(file->position);
        overlapped.OffsetHigh = uint32_t(file->position >> 32);
        ok = ReadFile(file->handle, memory->host(buffer), length, &read, &overlapped);
    }
    file->position += read;
    const uint32_t status = !ok && GetLastError() != ERROR_HANDLE_EOF ? kStatusUnsuccessful
                          : (read == 0 && length) ? kStatusEndOfFile : kStatusSuccess;
    TZ_TRACE("io", "[io] read %s @%llX len %X -> %X into %08X (lr %08X)", file->guestPath.c_str(),
             (unsigned long long)(file->position - read), length, read, buffer, uint32_t(ctx.lr));
    completeIo(ioStatus, status, read);
    signalCompletion(ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ioStatus);
    ctx.r3.u64 = status;
}

TZ_IMPORT(NtWriteFile) {
    // (handle, event, apcRoutine, apcContext, ioStatus*, buffer, length, offset*)
    auto file = lookupHandleAs<FileObject>(ctx.r3.u32);
    if (!file || file->directory) { ctx.r3.u64 = kStatusInvalidHandle; return; }
    const uint32_t ioStatus = ctx.r7.u32, buffer = ctx.r8.u32, length = ctx.r9.u32;
    if (file->disc) {
        completeIo(ioStatus, kStatusAccessDenied, 0);
        ctx.r3.u64 = kStatusAccessDenied;
        return;
    }
    std::lock_guard lock(file->mutex);
    if (ctx.r10.u32) {
        const uint64_t offset = load64(ctx.r10.u32);
        if (offset != 0xFFFFFFFFFFFFFFFEull) file->position = offset;
    }
    OVERLAPPED overlapped{};
    overlapped.Offset = uint32_t(file->position);
    overlapped.OffsetHigh = uint32_t(file->position >> 32);
    DWORD written = 0;
    const BOOL ok = WriteFile(file->handle, memory->host(buffer), length, &written, &overlapped);
    file->position += written;
    const uint32_t status = ok ? kStatusSuccess : kStatusUnsuccessful;
    completeIo(ioStatus, status, written);
    signalCompletion(ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ioStatus);
    ctx.r3.u64 = status;
}

TZ_IMPORT(NtFlushBuffersFile) {
    auto file = lookupHandleAs<FileObject>(ctx.r3.u32);
    if (file && !file->directory && !file->disc) FlushFileBuffers(file->handle);
    completeIo(ctx.r4.u32, kStatusSuccess, 0);
    ctx.r3.u64 = file ? kStatusSuccess : kStatusInvalidHandle;
}

TZ_IMPORT(NtQueryInformationFile) {
    // (handle, ioStatus*, info, length, class)
    auto file = lookupHandleAs<FileObject>(ctx.r3.u32);
    if (!file) { ctx.r3.u64 = kStatusInvalidHandle; return; }
    const uint32_t ioStatus = ctx.r4.u32, info = ctx.r5.u32, length = ctx.r6.u32, infoClass = ctx.r7.u32;
    WIN32_FILE_ATTRIBUTE_DATA data{};
    attributeData(Location{file->path, file->disc, file->discPath}, data);
    const uint64_t size = uint64_t(data.nFileSizeHigh) << 32 | data.nFileSizeLow;
    uint32_t written = 0;
    switch (infoClass) {
    case 5:  // FileStandardInformation
        store64(info + 0, (size + 0xFFF) & ~0xFFFull);
        store64(info + 8, size);
        store32(info + 16, 1);
        *memory->host(info + 20) = 0;
        *memory->host(info + 21) = file->directory;
        written = 24;
        break;
    case 14:  // FilePositionInformation
        store64(info, file->position);
        written = 8;
        break;
    case 34:  // FileNetworkOpenInformation
        writeNetworkOpenInfo(info, data);
        written = 56;
        break;
    case 4:  // FileBasicInformation
        store64(info + 0, fileTime(data.ftCreationTime));
        store64(info + 8, fileTime(data.ftLastAccessTime));
        store64(info + 16, fileTime(data.ftLastWriteTime));
        store64(info + 24, fileTime(data.ftLastWriteTime));
        store32(info + 32, file->directory ? 0x10 : 0x80);
        written = 40;
        break;
    default:
        fatal("NtQueryInformationFile class %u", infoClass);
    }
    (void)length;
    completeIo(ioStatus, kStatusSuccess, written);
    ctx.r3.u64 = kStatusSuccess;
}

TZ_IMPORT(NtSetInformationFile) {
    // (handle, ioStatus*, info, length, class)
    auto file = lookupHandleAs<FileObject>(ctx.r3.u32);
    if (!file) { ctx.r3.u64 = kStatusInvalidHandle; return; }
    const uint32_t ioStatus = ctx.r4.u32, info = ctx.r5.u32, infoClass = ctx.r7.u32;
    if (file->disc && infoClass != 14 && infoClass != 4) {  // a disc changes only the file pointer
        completeIo(ioStatus, kStatusAccessDenied, 0);
        ctx.r3.u64 = kStatusAccessDenied;
        return;
    }
    switch (infoClass) {
    case 14:  // FilePositionInformation
        file->position = load64(info);
        break;
    case 19:  // FileAllocationInformation
    case 20: {  // FileEndOfFileInformation
        FILE_END_OF_FILE_INFO end{};
        end.EndOfFile.QuadPart = int64_t(load64(info));
        if (infoClass == 20) SetFileInformationByHandle(file->handle, FileEndOfFileInfo, &end, sizeof(end));
        break;
    }
    case 13:  // FileDispositionInformation
        if (*memory->host(info)) {
            CloseHandle(file->handle);
            file->handle = INVALID_HANDLE_VALUE;
            std::error_code error;
            std::filesystem::remove(file->path, error);
        }
        break;
    case 4:  // FileBasicInformation
        break;
    default:
        fatal("NtSetInformationFile class %u", infoClass);
    }
    completeIo(ioStatus, kStatusSuccess, 0);
    ctx.r3.u64 = kStatusSuccess;
}

TZ_IMPORT(NtQueryFullAttributesFile) {
    // (attributes*, FILE_NETWORK_OPEN_INFORMATION*)
    Location location;
    std::string guestName;
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!resolveAttributes(ctx.r3.u32, location, guestName) || !attributeData(location, data)) {
        TZ_TRACE("file", "[file] attributes %s -> not found", guestName.c_str());
        ctx.r3.u64 = kStatusObjectNameNotFound;
        return;
    }
    writeNetworkOpenInfo(ctx.r4.u32, data);
    ctx.r3.u64 = kStatusSuccess;
}

TZ_IMPORT(NtQueryVolumeInformationFile) {
    // (handle, ioStatus*, info, length, class)
    const uint32_t ioStatus = ctx.r4.u32, info = ctx.r5.u32, infoClass = ctx.r7.u32;
    uint32_t written = 0;
    switch (infoClass) {
    case 1:  // FileFsVolumeInformation
        store64(info + 0, 0);
        store32(info + 8, 0x54454E43);  // serial
        store32(info + 12, 0);
        *memory->host(info + 16) = 0;
        written = 18;
        break;
    case 3:  // FileFsSizeInformation: plenty of free space
        store64(info + 0, 0x100000);
        store64(info + 8, 0x80000);
        store32(info + 16, 32);
        store32(info + 20, 512);
        written = 24;
        break;
    case 5: {  // FileFsAttributeInformation
        store32(info + 0, 0x6);
        store32(info + 4, 255);
        const char16_t name[] = u"FATX";
        store32(info + 8, 8);
        for (int i = 0; i < 4; ++i) store16(info + 12 + i * 2, uint16_t(name[i]));
        written = 20;
        break;
    }
    default:
        fatal("NtQueryVolumeInformationFile class %u", infoClass);
    }
    completeIo(ioStatus, kStatusSuccess, written);
    ctx.r3.u64 = kStatusSuccess;
}
