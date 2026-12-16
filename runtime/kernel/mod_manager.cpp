// File mods as the player sees them (mod_manager.h).
#include "mod_manager.h"

#include "host/settings.h"
#include "kernel/anim_packs.h"
#include "kernel.h"
#include "host/update_check.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <thread>

namespace tz::mods {

namespace {

struct PartFiles {
    Part part;
    bool pack = false;                 // an animation pack's files (not game files)
    std::filesystem::path packRoot;
    size_t rootIndex = 0;
    std::string group;
    std::vector<std::pair<std::string, std::filesystem::path>> files;  // lower-case disc path, host file
};

struct Entry {
    Mod mod;
    std::vector<PartFiles> parts;
};

struct Choice {
    bool enabled = true;
    std::map<std::string, bool> parts;
};

std::recursive_mutex g_mutex;
bool g_scanned = false;
std::vector<Entry> g_catalog;
bool g_choicesLoaded = false;
std::map<std::string, Choice> g_choices;
bool g_applied = false;
std::string g_appliedSignature;
Status g_status;

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(tolower(c)); });
    return text;
}
std::string upper(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(toupper(c)); });
    return text;
}
std::string text(const std::filesystem::path& path) { return utf8(path); }
std::filesystem::path pathOf(const std::string& u8) { return std::filesystem::path(std::u8string(u8.begin(), u8.end())); }

std::filesystem::path filesDirectory() { return host::modsDirectory() / "files"; }
std::filesystem::path cacheDirectory() { return host::modsDirectory() / "cache"; }
std::filesystem::path choicesPath() { return host::modsDirectory() / "mods.ini"; }

// mods/mods.ini: [mod name], "enabled = false", "part <key> = false".
void loadChoices() {
    if (g_choicesLoaded) return;
    g_choicesLoaded = true;
    std::ifstream file(choicesPath());
    Choice* current = nullptr;
    for (std::string line; std::getline(file, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line.front() == '[' && line.back() == ']') {
            current = &g_choices[line.substr(1, line.size() - 2)];
            continue;
        }
        const size_t equals = line.rfind(" = ");
        if (!current || equals == std::string::npos) continue;
        const std::string key = line.substr(0, equals);
        const bool value = lower(line.substr(equals + 3)) == "true";
        if (key == "enabled") current->enabled = value;
        else if (key.rfind("part ", 0) == 0) current->parts[key.substr(5)] = value;
    }
}

void saveChoices() {
    std::error_code error;
    std::filesystem::create_directories(host::modsDirectory(), error);
    std::ostringstream out;
    out << "# Tenchu Z mods switched on or off in Esc > Mods. Applies at the next start.\n";
    for (const auto& [name, choice] : g_choices) {
        out << "\n[" << name << "]\nenabled = " << (choice.enabled ? "true" : "false") << '\n';
        for (const auto& [key, on] : choice.parts) out << "part " << key << " = " << (on ? "true" : "false") << '\n';
    }
    std::ofstream(choicesPath(), std::ios::binary | std::ios::trunc) << out.str();
}

void applyChoices(Entry& entry) {
    auto it = g_choices.find(entry.mod.name);
    if (it == g_choices.end()) return;
    entry.mod.enabled = it->second.enabled;
    for (auto& part : entry.parts)
        if (auto p = it->second.parts.find(part.part.key); p != it->second.parts.end()) part.part.enabled = p->second;
}

std::vector<std::pair<std::string, std::filesystem::path>> filesIn(const std::filesystem::path& folder);

// The folder holding tzanim.json: `folder` itself, else its only subfolder that has one.
std::optional<std::filesystem::path> packRootIn(const std::filesystem::path& folder) {
    std::error_code error;
    if (std::filesystem::is_regular_file(folder / "tzanim.json", error)) return folder;
    std::optional<std::filesystem::path> found;
    for (const auto& item : std::filesystem::directory_iterator(folder, error)) {
        if (!item.is_directory(error) || !std::filesystem::is_regular_file(item.path() / "tzanim.json", error)) continue;
        if (found) return std::nullopt;  // ambiguous: two packs in one mod
        found = item.path();
    }
    return found;
}

// A zip's pack: the shallowest folder with tzanim.json, extracted into <cache>/pack (again when the zip
// changed: the installer clears <cache> then). Nothing when the zip has no pack.
std::optional<std::filesystem::path> extractPack(const std::filesystem::path& zip, const std::filesystem::path& cache,
                                                 std::string* problem) {
    const auto target = cache / "pack";
    std::error_code error;
    zipmods::Archive archive;
    if (!archive.open(zip, *problem)) return std::nullopt;
    std::string prefix;
    size_t depth = SIZE_MAX;
    for (const auto& entry : archive.entries()) {
        if (entry.directory()) continue;
        const size_t slash = entry.name.rfind('/');
        const std::string file = lower(slash == std::string::npos ? entry.name : entry.name.substr(slash + 1));
        if (file != "tzanim.json") continue;
        const size_t d = size_t(std::count(entry.name.begin(), entry.name.end(), '/'));
        if (d < depth) {
            depth = d;
            prefix = slash == std::string::npos ? "" : entry.name.substr(0, slash + 1);
        }
    }
    if (depth == SIZE_MAX) return std::nullopt;
    if (std::filesystem::is_regular_file(target / "tzanim.json", error)) return target;  // already extracted
    std::filesystem::remove_all(target, error);
    std::vector<uint8_t> data;
    for (const auto& entry : archive.entries()) {
        if (entry.directory() || entry.name.compare(0, prefix.size(), prefix) != 0) continue;
        const std::string relative = entry.name.substr(prefix.size());
        if (relative.empty() || relative.find("..") != std::string::npos || relative[0] == '/' || relative.find(':') != std::string::npos)
            continue;
        if (!archive.extract(entry, data, *problem)) return std::nullopt;
        const auto out = target / pathOf(relative);
        std::filesystem::create_directories(out.parent_path(), error);
        std::ofstream file(out, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
        if (!file) {
            *problem = "cannot write " + text(out);
            return std::nullopt;
        }
    }
    return target;
}

// This build's version without a leading 'v' ("dev" outside releases: minRuntime is then not checked).
std::string runtimeVersion() {
    std::string v = host::update::version();
    if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) v.erase(0, 1);
    return v;
}

// Lists a pack as the mod's animation part (after checking its manifest; clips are checked at load).
void addPack(Entry& entry, const std::filesystem::path& root) {
    std::ifstream file(root / "tzanim.json", std::ios::binary);
    const std::string json((std::istreambuf_iterator<char>(file)), {});
    animpacks::Manifest manifest;
    std::vector<animpacks::Issue> issues;
    if (!animpacks::parseManifest(json, &manifest, &issues, runtimeVersion())) {
        entry.mod.note += std::string(entry.mod.note.empty() ? "" : "; ") + "animation pack refused: " + animpacks::describe(issues);
        logf("[animpack] %s: refused: %s", entry.mod.name.c_str(), animpacks::describe(issues).c_str());
        return;
    }
    PartFiles part;
    part.pack = true;
    part.packRoot = root;
    part.group = "ANIMPACK";
    part.files = filesIn(root);
    part.part.key = kAnimationPart;
    part.part.files = part.files.size();
    std::set<std::string> contextNames;
    for (const auto& v : manifest.variants) contextNames.insert(v.context);
    part.part.label = "Stealth-kill animations: " + manifest.name + " " + manifest.version + " (" +
                      std::to_string(manifest.variants.size()) + (manifest.variants.size() == 1 ? " variant, " : " variants, ") +
                      std::to_string(contextNames.size()) + (contextNames.size() == 1 ? " kill)" : " kills)");
    entry.mod.animationPack = true;
    entry.parts.push_back(std::move(part));
}

std::string signature() {
    std::string text = host::settings().fileMods ? "on;" : "off;";
    for (const auto& entry : g_catalog) {
        if (!entry.mod.error.empty()) continue;
        text += entry.mod.name + (entry.mod.enabled ? "=1:" : "=0:");
        for (const auto& part : entry.parts) text += part.part.key + (part.part.enabled ? "1," : "0,");
        text += ';';
    }
    return text;
}

// Files a folder holds, by path relative to it ('/' separated).
std::vector<std::pair<std::string, std::filesystem::path>> filesIn(const std::filesystem::path& folder) {
    std::vector<std::pair<std::string, std::filesystem::path>> files;
    std::error_code error;
    for (auto it = std::filesystem::recursive_directory_iterator(
             folder, std::filesystem::directory_options::skip_permission_denied, error);
         !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error)) {
        if (!it->is_regular_file(error)) continue;
        const auto relative = std::filesystem::relative(it->path(), folder, error).generic_u8string();
        files.emplace_back(std::string(relative.begin(), relative.end()), it->path());
    }
    std::sort(files.begin(), files.end());
    return files;
}

void addFiles(Entry& entry, size_t rootIndex, const std::string& root, size_t rootCount,
              const std::vector<std::pair<std::string, std::filesystem::path>>& files) {
    std::map<std::string, PartFiles> parts;
    for (const auto& [relative, host] : files) {
        const std::string group = groupOf(relative);
        auto& part = parts[group];
        part.rootIndex = rootIndex;
        part.group = group;
        part.files.emplace_back(lower(relative), host);
    }
    std::string prefix;
    if (rootCount > 1) {
        const size_t slash = root.rfind('/');
        prefix = (root.empty() ? std::string("(top folder)") : root.substr(slash == std::string::npos ? 0 : slash + 1)) + ": ";
    }
    for (auto& [group, part] : parts) {
        part.part.key = root + "|" + group;
        part.part.files = part.files.size();
        std::string detail;
        if (part.files.size() <= 3) {
            for (const auto& [relative, host] : part.files) {
                (void)relative;
                detail += (detail.empty() ? "" : ", ") + text(host.filename());
            }
        } else {
            detail = std::to_string(part.files.size()) + " files";
        }
        // Files whose purpose is known name the part better than their folder.
        static const std::map<std::string, std::string> known = {
            {"weapon.bin", "Weapons"}, {"char.bin", "Characters"}, {"player.m", "Animations"}};
        std::string label = groupLabel(group);
        std::set<std::string> kinds;
        for (const auto& [relative, host] : part.files) {
            (void)relative;
            auto it = known.find(lower(text(host.filename())));
            kinds.insert(it == known.end() ? std::string() : it->second);
        }
        if (kinds.size() == 1 && !kinds.begin()->empty()) label = *kinds.begin();
        part.part.label = prefix + label + " (" + detail + ")";
        entry.parts.push_back(std::move(part));
    }
}

void scanLocked() {
    loadChoices();
    g_catalog.clear();
    g_scanned = true;
    std::error_code error;
    struct Found {
        std::string name;
        std::filesystem::path path;
        bool zip;
        bool operator<(const Found& other) const { return name < other.name; }
    };
    std::vector<Found> found;
    for (const auto& item : std::filesystem::directory_iterator(filesDirectory(), error)) {
        if (item.is_directory(error)) found.push_back({text(item.path().filename()), item.path(), false});
        else if (item.is_regular_file(error) && lower(text(item.path().extension())) == ".zip")
            found.push_back({text(item.path().stem()), item.path(), true});
    }
    std::sort(found.begin(), found.end());
    std::optional<zipmods::GameAccess> game;
    for (const auto& item : found) {
        Entry entry;
        entry.mod.name = item.name;
        entry.mod.source = item.zip ? "zip" : "folder";
        if (item.zip) {
            if (!game) game = gameAccess();
            const auto folder = cacheDirectory() / item.path.stem();
            const auto start = std::chrono::steady_clock::now();
            const auto result = zipmods::install(item.path, folder, *game);
            if (!result.ok) {
                entry.mod.error = result.error;
                logf("[mods] %s: not installed: %s", text(item.path.filename()).c_str(), result.error.c_str());
            } else {
                if (!result.cached)
                    logf("[mods] %s: %zu game files, %zu differ from this game (installed in %.1f s)",
                         text(item.path.filename()).c_str(), result.gameFiles, result.changed,
                         std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
                for (size_t i = 0; i < result.roots.size(); ++i)
                    addFiles(entry, i, result.roots[i], result.roots.size(), filesIn(folder / std::to_string(i)));
                std::string problem;
                if (const auto root = extractPack(item.path, folder, &problem)) addPack(entry, *root);
                else if (!problem.empty()) entry.mod.note += "animation pack not extracted: " + problem;
            }
        } else {
            const auto root = packRootIn(item.path);
            auto files = filesIn(item.path);
            if (root) {
                // The pack's own files are not game files.
                // "" when the pack is the mod folder itself, else its subfolder's name.
                const std::string prefix = *root == item.path ? std::string() : text(root->filename());
                files.erase(std::remove_if(files.begin(), files.end(), [&](const auto& f) {
                                return prefix.empty() || f.first.compare(0, prefix.size() + 1, prefix + "/") == 0;
                            }),
                            files.end());
            }
            addFiles(entry, 0, "", 1, files);
            if (root) addPack(entry, *root);
        }
        applyChoices(entry);
        g_catalog.push_back(std::move(entry));
    }
    // Files a later mod also replaces (the later one wins).
    std::map<std::string, size_t> owner;  // disc path -> catalog index
    std::vector<std::map<std::string, size_t>> replacedBy(g_catalog.size());
    for (size_t m = 0; m < g_catalog.size(); ++m) {
        const auto& entry = g_catalog[m];
        if (!entry.mod.enabled || !entry.mod.error.empty()) continue;
        std::set<std::string> own;
        for (const auto& part : entry.parts)
            if (part.part.enabled && !part.pack)
                for (const auto& [path, host] : part.files) {
                    (void)host;
                    auto [it, added] = owner.emplace(path, m);
                    if (!added && it->second != m) {
                        ++replacedBy[it->second][entry.mod.name];
                        it->second = m;
                    }
                }
    }
    for (size_t m = 0; m < g_catalog.size(); ++m)
        for (const auto& [name, count] : replacedBy[m])
            g_catalog[m].mod.note += (g_catalog[m].mod.note.empty() ? "" : "; ") + std::to_string(count) +
                                     " of its files are replaced by \"" + name + "\" (later in the list)";
    // Caches of zips that are gone (only our own folders and stamps in mods/cache).
    std::vector<std::filesystem::path> stale;
    for (const auto& item : std::filesystem::directory_iterator(cacheDirectory(), error)) {
        auto name = item.path().filename();
        if (name.extension() == ".source") name = name.stem();
        if (std::none_of(found.begin(), found.end(), [&](const Found& f) { return f.zip && f.path.stem() == name; }))
            stale.push_back(item.path());
    }
    for (const auto& path : stale) std::filesystem::remove_all(path, error);
}

void ensureScanned() {
    if (!g_scanned) scanLocked();
}

std::string fileNameOf(std::string source) {
    // Content URIs (Android) carry the name percent-encoded after the last '/' or ':'.
    std::string decoded;
    for (size_t i = 0; i < source.size(); ++i) {
        if (source[i] == '%' && i + 2 < source.size() && isxdigit((unsigned char)source[i + 1]) &&
            isxdigit((unsigned char)source[i + 2])) {
            decoded += char(std::stoi(source.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            decoded += source[i];
        }
    }
    const size_t cut = decoded.find_last_of("/\\:");
    std::string name = cut == std::string::npos ? decoded : decoded.substr(cut + 1);
    if (name.empty()) name = "mod.zip";
    if (lower(name).size() < 4 || lower(name).substr(name.size() - 4) != ".zip") name += ".zip";
    return name;
}

void setStatus(bool busy, const std::string& message, bool failed) {
    std::lock_guard lock(g_mutex);
    g_status = {busy, message, failed};
    if (!message.empty()) logf("[mods] %s", message.c_str());
}

void addZipWorker(std::string source) {
    nameHostThread("mod install");
    const std::string name = fileNameOf(source);
    const auto destination = filesDirectory() / pathOf(name);
    std::error_code error;
    std::filesystem::create_directories(filesDirectory(), error);
    const bool inPlace = std::filesystem::equivalent(pathOf(source), destination, error);
    auto temporary = destination;
    temporary += ".adding";
    if (!inPlace) {
        // SDL's IO also reads Android content URIs.
        SDL_IOStream* in = SDL_IOFromFile(source.c_str(), "rb");
        if (!in) return setStatus(false, "Could not open " + name + ": " + SDL_GetError(), true);
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        std::vector<char> buffer(1 << 20);
        size_t read;
        while ((read = SDL_ReadIO(in, buffer.data(), buffer.size())) > 0) out.write(buffer.data(), std::streamsize(read));
        SDL_CloseIO(in);
        if (!out) {
            out.close();
            std::filesystem::remove(temporary, error);
            return setStatus(false, "Could not copy " + name + " into the mods folder.", true);
        }
    }
    const auto& zip = inPlace ? destination : temporary;
    zipmods::Archive archive;
    std::string problem;
    if (!archive.open(zip, problem)) {
        if (!inPlace) std::filesystem::remove(temporary, error);
        return setStatus(false, "Could not add " + name + ": " + problem, true);
    }
    if (!inPlace) {
        std::filesystem::rename(temporary, destination, error);
        if (error) {
            std::filesystem::remove(temporary, error);
            return setStatus(false, "Could not add " + name + ": " + error.message(), true);
        }
    }
    // Install outside the lock (seconds for large zips), then list it.
    const auto result = zipmods::install(destination, cacheDirectory() / destination.stem(), gameAccess());
    size_t files = 0;  // from the catalog: an already installed zip reports no new files
    {
        std::lock_guard lock(g_mutex);
        scanLocked();
        for (const auto& entry : g_catalog)
            if (entry.mod.name == text(destination.stem()))
                for (const auto& part : entry.parts) files += part.files.size();
    }
    if (!result.ok) return setStatus(false, "Could not install " + name + ": " + result.error, true);
    if (files == 0) return setStatus(false, "Added " + name + ", but it changes no file of this game.", true);
    setStatus(false, "Added " + text(destination.stem()) + ": " + std::to_string(files) +
                         " files. Restart the game to load it.", false);
}

}  // namespace

std::string groupOf(const std::string& discPath) {
    std::vector<std::string> parts;
    std::stringstream stream(discPath);
    for (std::string part; std::getline(stream, part, '/');)
        if (!part.empty()) parts.push_back(upper(part));
    if (parts.empty()) return "";
    parts.pop_back();  // the file name
    if (parts.empty()) return "(disc root)";
    if (parts.front() != "DATA") return parts.front();
    parts.erase(parts.begin());
    if (parts.empty()) return "DATA";
    return parts.size() >= 2 ? parts[0] + "/" + parts[1] : parts[0];
}

std::string groupLabel(const std::string& group) {
    static const std::map<std::string, std::string> names = {
        {"MOTION", "Animations"},           {"MODEL/FRONT", "Player models"},
        {"MODEL/BIN", "Model banks"},       {"MODEL/STAGE", "Stage models"},
        {"SOUND", "Sound"},                 {"MOVIE", "Movies"},
        {"CUTSCENE", "Cutscenes"},          {"SET", "Stage objects"},
        {"DATA", "Shaders and settings"},   {"TEXTURE", "2D art and menus"},
    };
    if (auto it = names.find(group); it != names.end()) return it->second;
    const size_t slash = group.find('/');
    const std::string top = group.substr(0, slash);
    const std::string sub = slash == std::string::npos ? "" : group.substr(slash + 1);
    if (top == "TEXTURE") return "2D art and menus (" + sub + ")";
    if (top == "MODEL") return "Models (" + sub + ")";
    if (top == "SOUND") return "Sound (" + sub + ")";
    if (top == "CUTSCENE") return "Cutscenes (" + sub + ")";
    return group;
}

const std::map<std::string, std::filesystem::path>& activeFiles() {
    static const auto index = [] {
        std::map<std::string, std::filesystem::path> files;
        std::lock_guard lock(g_mutex);
        ensureScanned();
        g_applied = true;
        g_appliedSignature = signature();
        if (!host::settings().fileMods) return files;
        for (const auto& entry : g_catalog) {
            if (!entry.mod.enabled || !entry.mod.error.empty()) continue;
            size_t count = 0;
            for (const auto& part : entry.parts) {
                if (!part.part.enabled || part.pack) continue;
                for (const auto& [path, host] : part.files) files[path] = host;
                count += part.files.size();
            }
            logf("[mods] %s: %zu files", entry.mod.name.c_str(), count);
        }
        return files;
    }();
    return index;
}

const std::vector<AnimationPack>& activeAnimationPacks() {
    static const auto packs = [] {
        std::vector<AnimationPack> list;
        activeFiles();  // the same moment fixes both (choices at start)
        std::lock_guard lock(g_mutex);
        if (!host::settings().fileMods) return list;
        for (const auto& entry : g_catalog) {
            if (!entry.mod.enabled || !entry.mod.error.empty()) continue;
            for (const auto& part : entry.parts)
                if (part.pack && part.part.enabled) list.push_back({entry.mod.name, part.packRoot});
        }
        return list;
    }();
    return packs;
}

std::vector<Mod> list() {
    std::lock_guard lock(g_mutex);
    ensureScanned();
    std::vector<Mod> mods;
    for (const auto& entry : g_catalog) {
        Mod mod = entry.mod;
        for (const auto& part : entry.parts) mod.parts.push_back(part.part);
        mods.push_back(std::move(mod));
    }
    return mods;
}

void rescan() {
    std::lock_guard lock(g_mutex);
    scanLocked();
}

void setEnabled(const std::string& mod, bool enabled) {
    std::lock_guard lock(g_mutex);
    loadChoices();
    g_choices[mod].enabled = enabled;
    for (auto& entry : g_catalog)
        if (entry.mod.name == mod) entry.mod.enabled = enabled;
    saveChoices();
    scanLocked();  // notes about replaced files follow the choices
}

void setPartEnabled(const std::string& mod, const std::string& part, bool enabled) {
    std::lock_guard lock(g_mutex);
    loadChoices();
    g_choices[mod].parts[part] = enabled;
    saveChoices();
    scanLocked();
}

bool restartNeeded() {
    std::lock_guard lock(g_mutex);
    return g_applied && signature() != g_appliedSignature;
}

void addZip(const std::string& source) {
    {
        std::lock_guard lock(g_mutex);
        if (g_status.busy) return;
        g_status = {true, "Adding " + fileNameOf(source) + "...", false};
    }
    std::thread(addZipWorker, source).detach();
}

void report(const std::string& message, bool failed) { setStatus(false, message, failed); }

Status status() {
    std::lock_guard lock(g_mutex);
    return g_status;
}

}  // namespace tz::mods
