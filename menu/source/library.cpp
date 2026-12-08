// SPDX-License-Identifier: GPL-2.0-or-later

#include "library.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <set>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "images.h"
#include "nup.h"

namespace Flow {
namespace {

std::string g_root = "sdmc:";

std::string Lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return s;
}

std::string Trim(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }
    std::size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t')) {
        ++a;
    }
    return s.substr(a);
}

std::vector<std::string> Split(const std::string& line, char by) {
    std::vector<std::string> out;
    std::size_t at = 0;
    for (;;) {
        const std::size_t next = line.find(by, at);
        out.push_back(line.substr(at, next == std::string::npos ? next : next - at));
        if (next == std::string::npos) {
            break;
        }
        at = next + 1;
    }
    return out;
}

/// A line's text with nothing in it that would end the line or a field.
std::string Flat(std::string s) {
    for (char& c : s) {
        if (c == '\t' || c == '\n' || c == '\r') {
            c = ' ';
        }
    }
    return s;
}

std::string Hex16(std::uint64_t v) {
    char text[20];
    std::snprintf(text, sizeof text, "%016llx", static_cast<unsigned long long>(v));
    return text;
}

} // namespace

const std::string& CardRoot() {
    return g_root;
}

void SetCardRoot(std::string root) {
    g_root = std::move(root);
}

std::string OnCard(const std::string& card_path) {
    return g_root + card_path;
}

bool Exists(const std::string& card_path) {
    struct stat st;
    return stat(OnCard(card_path).c_str(), &st) == 0;
}

bool IsFolder(const std::string& card_path) {
    struct stat st;
    return stat(OnCard(card_path.empty() ? "/" : card_path).c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

void MakeFolders(const std::string& card_path) {
    for (std::size_t at = 1; at <= card_path.size(); ++at) {
        if (at == card_path.size() || card_path[at] == '/') {
            mkdir(OnCard(card_path.substr(0, at)).c_str(), 0777);
        }
    }
}

std::vector<std::string> ListFolders(const std::string& card_path, std::vector<std::string>* files) {
    std::vector<std::string> folders;
    const std::string base = OnCard(card_path.empty() ? "/" : card_path);
    DIR* dir = opendir(base.c_str());
    if (!dir) {
        return folders;
    }
    while (const dirent* e = readdir(dir)) {
        const std::string name = e->d_name;
        if (name == "." || name == "..") {
            continue;
        }
        struct stat st;
        const std::string full = base + (base.back() == '/' ? "" : "/") + name;
        if (stat(full.c_str(), &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            folders.push_back(name);
        } else if (files) {
            files->push_back(name);
        }
    }
    closedir(dir);
    const auto by_name = [](const std::string& a, const std::string& b) { return Lower(a) < Lower(b); };
    std::sort(folders.begin(), folders.end(), by_name);
    if (files) {
        std::sort(files->begin(), files->end(), by_name);
    }
    return folders;
}

Settings ReadSettings(const std::string& card_path) {
    Settings out;
    std::FILE* f = std::fopen(OnCard(card_path).c_str(), "rb");
    if (!f) {
        return out;
    }
    char line[1024];
    while (std::fgets(line, sizeof line, f)) {
        const std::string text = Trim(line);
        const std::size_t eq = text.find('=');
        if (text.empty() || text[0] == '#' || eq == std::string::npos) {
            continue;
        }
        out[Trim(text.substr(0, eq))] = Trim(text.substr(eq + 1));
    }
    std::fclose(f);
    return out;
}

bool WriteSettings(const std::string& card_path, const Settings& values) {
    const std::size_t slash = card_path.rfind('/');
    if (slash != std::string::npos && slash > 0) {
        MakeFolders(card_path.substr(0, slash));
    }
    std::FILE* f = std::fopen(OnCard(card_path).c_str(), "wb");
    if (!f) {
        return false;
    }
    for (const auto& [key, value] : values) {
        if (!value.empty()) {
            std::fprintf(f, "%s=%s\n", key.c_str(), value.c_str());
        }
    }
    return std::fclose(f) == 0;
}

std::string HumanSize(std::uint64_t bytes) {
    char text[32];
    if (bytes >= (1ull << 30)) {
        std::snprintf(text, sizeof text, "%.1f GB", static_cast<double>(bytes) / (1ull << 30));
    } else if (bytes >= (1ull << 20)) {
        std::snprintf(text, sizeof text, "%u MB", static_cast<unsigned>(bytes >> 20));
    } else {
        std::snprintf(text, sizeof text, "%u KB", static_cast<unsigned>((bytes + 1023) >> 10));
    }
    return text;
}

namespace {

// How far below the games folder a game is looked for: a folder of games in it, a folder in
// that one. Not further: the folder chosen may be a large part of the card.
constexpr int kDeepest = 3;

/// A container as it was found, with nothing of it read yet.
struct Find {
    Nup::Found found;
    std::string own_folder; // The folder that was listed as this game, as a path of the card.
};

/// A game that isn't a NUP container: a game folder, or an NSP file (a path of the card).
struct Other {
    std::string path;
    bool folder{};
};

bool EndsWith(const std::string& name, const char* end) {
    const std::size_t n = std::strlen(end);
    return name.size() > n && Lower(name.substr(name.size() - n)) == end;
}

/// The containers in a folder and, `deeper` levels down, in the folders in it that aren't one
/// themselves. What a container is, whole or in parts, is for Nup::Entry to say.
/// taken: the files of the containers found until now (a part is listed once, with its first).
/// others: the game folders and NSP files met on the way.
void FindGames(const std::string& folder, int deeper, bool nameless_asked, std::vector<Find>& out, std::set<std::string>& taken,
               std::vector<Other>* others = nullptr) {
    std::vector<std::string> files;
    const std::vector<std::string> folders = ListFolders(folder, &files);
    const std::string dir = OnCard(folder);
    const std::string here = folder == "/" ? std::string{} : folder;
    if (others) {
        for (const std::string& file : files) {
            if (EndsWith(file, ".nsp") || EndsWith(file, ".xci") || EndsWith(file, ".nsz") || EndsWith(file, ".xcz")) {
                others->push_back({here + "/" + file, false});
            }
        }
    }
    const auto take = [&](Find& one) {
        if (taken.count(one.found.parts[0].path) != 0) {
            return;
        }
        for (const Nup::Part& part : one.found.parts) {
            taken.insert(part.path);
        }
        out.push_back(std::move(one));
    };
    for (const std::string& file : files) {
        // Every nameless file of a folder ("00", "01") is the same question, whether this folder
        // is a game's parts: asked once, and not at all in a folder that was found not to be
        // one on the way here. Such a folder may hold thousands of them.
        const bool nameless = Nup::NamelessPart(file);
        if ((nameless && nameless_asked) || taken.count(dir + "/" + file) != 0) {
            continue;
        }
        nameless_asked = nameless_asked || nameless;
        Find one;
        if (Nup::Entry(dir, file, false, one.found) > 0) {
            take(one);
        }
    }
    for (const std::string& name : folders) {
        const std::string inside = (folder == "/" ? std::string{} : folder) + "/" + name;
        if (name[0] == '.' || inside == kCovers || inside == kCache) {
            continue; // (hidden, or the menu's own pictures: no game is there)
        }
        if (IsGameFolder(inside)) {
            if (others) {
                others->push_back({inside, true});
            }
            continue;
        }
        Find one;
        const int n = Nup::Entry(dir, name, true, one.found);
        if (n > 0) {
            one.own_folder = inside;
            take(one);
        } else if (n < 0 && deeper > 0) {
            FindGames(inside, deeper - 1, true, out, taken, others);
        }
    }
}

/// A path as the C library takes it, as a path of the card.
std::string CardPath(const std::string& path) {
    return path.substr(g_root.size());
}

std::uint32_t Le32(const unsigned char* p) {
    return static_cast<std::uint32_t>(p[0]) | static_cast<std::uint32_t>(p[1]) << 8 | static_cast<std::uint32_t>(p[2]) << 16 |
           static_cast<std::uint32_t>(p[3]) << 24;
}

std::vector<unsigned char> ReadSmall(const std::string& path, std::size_t most) {
    std::vector<unsigned char> out;
    if (std::FILE* f = std::fopen(path.c_str(), "rb")) {
        out.resize(most);
        out.resize(std::fread(out.data(), 1, most, f));
        std::fclose(f);
    }
    return out;
}

/// The program's number in a main.npdm, or 0.
std::uint64_t NpdmId(const std::vector<unsigned char>& npdm) {
    if (npdm.size() < 0x80 || std::memcmp(npdm.data(), "META", 4) != 0) {
        return 0;
    }
    const std::uint32_t at = Le32(npdm.data() + 0x70);
    if (at + 0x18ull > npdm.size() || std::memcmp(npdm.data() + at, "ACI0", 4) != 0) {
        return 0;
    }
    return Le32(npdm.data() + at + 0x10) | static_cast<std::uint64_t>(Le32(npdm.data() + at + 0x14)) << 32;
}

/// A title id written in a file's name as "[0100ABCD12345000]", or 0.
std::uint64_t IdInName(const std::string& name) {
    for (std::size_t at = name.find('['); at != std::string::npos; at = name.find('[', at + 1)) {
        if (at + 17 < name.size() && name[at + 17] == ']') {
            const std::string hex = name.substr(at + 1, 16);
            if (hex.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos) {
                return std::strtoull(hex.c_str(), nullptr, 16);
            }
        }
    }
    return 0;
}

/// A file's name without its ending and the tags in brackets ("Game [0100...][v0].nsp" -> "Game").
std::string PlainName(std::string name) {
    if (const std::size_t dot = name.rfind('.'); dot != std::string::npos) {
        name.resize(dot);
    }
    for (std::size_t a = name.find_first_of("[("); a != std::string::npos; a = name.find_first_of("[(")) {
        const std::size_t b = name.find_first_of("])", a);
        if (b == std::string::npos) {
            break;
        }
        name.erase(a, b - a + 1);
    }
    return Trim(name);
}

/// A game folder, as the shelf shows it: info.txt (nx2-flow's), else direct.txt (nx2-layered's), else its program and name.
Game ReadFolderGame(const std::string& card_path) {
    Game game;
    game.form = Game::Form::Folder;
    game.path = card_path;
    game.file = card_path.substr(card_path.rfind('/') + 1);
    game.own_folder = card_path;
    const Settings info = ReadSettings(card_path + "/info.txt");
    const auto get = [&](const char* key) {
        const auto it = info.find(key);
        return it == info.end() ? std::string{} : it->second;
    };
    game.title_id = std::strtoull(get("title_id").c_str(), nullptr, 16);
    game.kind = std::atoi(get("kind").c_str());
    game.title = get("title");
    game.publisher = get("publisher");
    game.version = get("version");
    game.save_size = std::strtoull(get("save").c_str(), nullptr, 10);
    game.journal_size = std::strtoull(get("journal").c_str(), nullptr, 10);
    if (const std::string a = get("aspace"); !a.empty()) {
        game.aspace = std::atoi(a.c_str());
    }
    if (!game.title_id) {
        // (nx2-layered's own folder: "<title id> <kind> <name>", then "save <size> <journal>")
        if (std::FILE* f = std::fopen(OnCard(card_path + "/direct.txt").c_str(), "rb")) {
            char line[512] = {};
            unsigned long long id = 0, save = 0, journal = 0;
            int kind = 0;
            if (std::fgets(line, sizeof line, f)) {
                char name[400] = {};
                if (std::sscanf(line, "%llx %d %399[^\r\n]", &id, &kind, name) >= 2) {
                    game.title_id = id;
                    game.kind = kind;
                    if (game.title.empty()) {
                        game.title = name;
                    }
                }
            }
            if (std::fgets(line, sizeof line, f) && std::sscanf(line, "save %llu %llu", &save, &journal) == 2) {
                game.save_size = save;
                game.journal_size = journal;
            }
            int aspace = -1;
            if (std::fgets(line, sizeof line, f) && std::sscanf(line, "aspace %d", &aspace) == 1) {
                game.aspace = aspace;
            }
            std::fclose(f);
        }
    }
    const std::vector<unsigned char> npdm = ReadSmall(OnCard(card_path + "/exefs/main.npdm"), 1 << 16);
    if (!game.title_id) {
        game.title_id = NpdmId(npdm);
    }
    // (its program's own word: a 32-bit game, whatever else was said, runs only in place of a 32-bit title)
    if (npdm.size() > 0x0C && std::memcmp(npdm.data(), "META", 4) == 0 && !(npdm[0x0C] & 1)) {
        game.kind = 4;
        game.aspace = (npdm[0x0C] >> 1) & 7;
    }
    if (game.title_id) {
        game.id = Hex16(game.title_id);
    } else {
        game.error = "its title id isn't known: it has no info.txt and no exefs/main.npdm";
    }
    if (game.kind == 0 && game.title_id) {
        // (not said: a 04 id is a native game's; a 01 one is taken as a compatibility-mode game's, which a Switch 2 Edition's
        // folder made by hand would be wrong about: its info.txt is to say kind=3)
        game.kind = (game.title_id >> 56) == 0x04 ? 2 : 1;
    }
    if (game.title.empty()) {
        game.title = PlainName(game.file + ".x");
    }
    if (!game.id.empty() && Exists(card_path + "/icon.jpg") && !Exists(std::string{kCache} + "/" + game.id + ".jpg")) {
        const std::vector<unsigned char> icon = ReadSmall(OnCard(card_path + "/icon.jpg"), 1 << 20);
        MakeFolders(kCache);
        if (std::FILE* out = std::fopen(OnCard(std::string{kCache} + "/" + game.id + ".jpg").c_str(), "wb")) {
            std::fwrite(icon.data(), 1, icon.size(), out);
            std::fclose(out);
        }
    }
    struct stat st;
    if (stat(OnCard(card_path + "/romfs.bin").c_str(), &st) == 0) {
        game.size = static_cast<std::uint64_t>(st.st_size);
        game.mtime = st.st_mtime;
    }
    game.note = "Ready for LayeredFS";
    return game;
}

/// An NSP file, as the shelf shows it: its title id from its ticket's name (or from its own name), its name from its file's.
Game ReadNspGame(const std::string& card_path) {
    Game game;
    game.form = Game::Form::Nsp;
    game.path = card_path;
    game.file = card_path.substr(card_path.rfind('/') + 1);
    game.parts.push_back({card_path, 0});
    struct stat st;
    if (stat(OnCard(card_path).c_str(), &st) == 0) {
        game.size = static_cast<std::uint64_t>(st.st_size);
        game.parts[0].size = game.size;
        game.mtime = st.st_mtime;
    }
    // the PFS0's names: "<rights id>.tik", whose first 16 digits are the title's
    const std::vector<unsigned char> head = ReadSmall(OnCard(card_path), 0x10000);
    if (head.size() >= 0x104 && std::memcmp(head.data() + 0x100, "HEAD", 4) == 0) {
        // a game card's dump (XCI): which game (or games) it holds is read when it is unpacked, with the keys
        game.note = "Game card dump: unpacked for LayeredFS";
    } else if (head.size() >= 16 && std::memcmp(head.data(), "PFS0", 4) == 0) {
        const std::uint32_t n = Le32(head.data() + 4), strsize = Le32(head.data() + 8);
        const std::size_t names = 16 + 24 * static_cast<std::size_t>(n);
        if (n < 1024 && names + strsize <= head.size()) {
            for (std::size_t at = names; at < names + strsize;) {
                const std::string name{reinterpret_cast<const char*>(head.data() + at)};
                if (name.size() == 36 && EndsWith(name, ".tik")) {
                    game.title_id = std::strtoull(name.substr(0, 16).c_str(), nullptr, 16);
                }
                at += name.size() + 1;
            }
        } else {
            game.error = "it isn't an NSP file this reads";
        }
    } else {
        game.error = "it isn't an NSP file (no PFS0 header)";
    }
    if (!game.title_id) {
        game.title_id = IdInName(game.file);
    }
    if (game.title_id) {
        game.id = Hex16(game.title_id);
    }
    game.kind = 1; // (an NSP is a Switch game's: it runs in the compatibility mode)
    game.title = PlainName(game.file);
    if (game.note.empty()) {
        game.note = EndsWith(game.file, ".nsz") ? "NSZ: unpacked for LayeredFS" : "NSP: unpacked for LayeredFS";
    }
    return game;
}

} // namespace

bool IsGameFolder(const std::string& card_path) {
    return (Exists(card_path + "/exefs/main") || Exists(card_path + "/exefs.nsp")) &&
           (Exists(card_path + "/romfs.bin") || IsFolder(card_path + "/romfs"));
}

std::string FolderNameFor(const std::string& title, const std::string& fallback) {
    std::string name;
    for (const char ch : title) {
        const bool bad = static_cast<unsigned char>(ch) < 0x20 || std::strchr("\\/:*?\"<>|", ch) != nullptr;
        if (!bad && name.size() < 80) {
            name += ch;
        }
    }
    name = Trim(name);
    while (!name.empty() && (name.back() == '.' || name.back() == ' ')) {
        name.pop_back();
    }
    while (!name.empty() && (name[0] == '.' || name[0] == ' ')) {
        name.erase(0, 1);
    }
    return name.empty() ? fallback : name;
}

int CountGames(const std::string& card_path) {
    std::vector<Find> finds;
    std::set<std::string> taken;
    std::vector<Other> others;
    FindGames(card_path.empty() ? "/" : card_path, 0, false, finds, taken, &others);
    int count = static_cast<int>(others.size());
    for (const Find& find : finds) {
        // (as ScanGames has it: files that only look like parts count when they are a container)
        Nup::Info info;
        std::string error;
        count += find.found.called_nup || (Nup::Read(find.found.parts, info, error), info.container);
    }
    return count;
}

bool RemoveGame(const Game& game) {
    bool ok = true;
    for (const Game::Part& part : game.parts) {
        ok = std::remove(OnCard(part.path).c_str()) == 0 && ok;
    }
    if (ok && !game.own_folder.empty()) {
        rmdir(OnCard(game.own_folder).c_str()); // (refused when anything else is in it: then it stays)
    }
    return ok;
}

std::vector<Game> ScanGames(const std::string& games_folder) {
    std::vector<Game> games;
    std::vector<Find> finds;
    std::set<std::string> taken;
    std::vector<Other> others;
    FindGames(games_folder, kDeepest, false, finds, taken, &others);

    // What was read before: a line for each container (name, size, time, then what it said).
    const std::string cache_path = std::string{kCache} + "/library.txt";
    std::map<std::string, std::vector<std::string>> known;
    if (std::FILE* f = std::fopen(OnCard(cache_path).c_str(), "rb")) {
        char line[2048];
        while (std::fgets(line, sizeof line, f)) {
            // (the line's end only is taken off: its last fields are empty for a game that can
            // be started, and the tabs between them are what makes them nine)
            std::string text = line;
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
                text.pop_back();
            }
            std::vector<std::string> fields = Split(text, '\t');
            if (fields.size() >= 9) {
                known[fields[0]] = std::move(fields);
            }
        }
        std::fclose(f);
    }

    bool changed = false;
    std::vector<std::vector<std::string>> lines;
    for (Find& find : finds) {
        Game game;
        game.path = CardPath(find.found.given);
        game.file = game.path.substr(game.path.rfind('/') + 1);
        game.own_folder = std::move(find.own_folder);
        game.size = find.found.size;
        bool there = false;
        for (const Nup::Part& part : find.found.parts) {
            game.parts.push_back({CardPath(part.path), part.size});
            struct stat st;
            if (stat(part.path.c_str(), &st) == 0) {
                there = true;
                game.mtime = std::max(game.mtime, static_cast<std::int64_t>(st.st_mtime));
            }
        }
        if (!there) {
            continue;
        }
        const std::string size_text = std::to_string(game.size), time_text = std::to_string(game.mtime);
        const auto it = known.find(game.path);
        if (it != known.end() && it->second[1] == size_text && it->second[2] == time_text) {
            const std::vector<std::string>& k = it->second;
            game.id = k[3];
            game.title_id = std::strtoull(k[3].c_str(), nullptr, 16);
            game.title = k[4];
            game.publisher = k[5];
            game.version = k[6];
            game.note = k[7];
            game.error = k[8];
        } else {
            Nup::Info info;
            std::string error;
            const bool read = Nup::Read(find.found.parts, info, error);
            if (!info.container && !find.found.called_nup) {
                // Files that look like the parts of something ("x.001", "x.002"; "0", "1" in a
                // folder) and aren't called a container's: an archive in volumes, a program's
                // own data. Only a container among those is a game.
                continue;
            }
            changed = true;
            if (read) {
                game.title_id = info.title_id;
                game.id = Hex16(info.title_id);
                game.title = Flat(info.title);
                game.publisher = Flat(info.publisher);
                game.version = Flat(info.display_version);
                if (info.updates != 0) {
                    game.note = std::to_string(info.updates) + (info.updates == 1 ? " update" : " updates");
                }
                if (info.addons != 0) {
                    game.note += (game.note.empty() ? "" : ", ") + std::to_string(info.addons) +
                                 (info.addons == 1 ? " added content" : " added contents");
                }
                if (!info.icon.empty()) {
                    MakeFolders(kCache);
                    if (std::FILE* out = std::fopen(OnCard(std::string{kCache} + "/" + game.id + ".jpg").c_str(), "wb")) {
                        std::fwrite(info.icon.data(), 1, info.icon.size(), out);
                        std::fclose(out);
                    }
                }
            } else {
                game.error = error;
            }
        }
        if (game.title.empty()) {
            // (the file's own name without ".nup"; of parts, what their names have in common, or their folder's name)
            game.title = find.found.name.empty() ? game.file : find.found.name;
        }
        lines.push_back({game.path, size_text, time_text, game.id, game.title, game.publisher, game.version, game.note, game.error});
        // (a NUP holds a native game or an enhanced edition: which, is told by its id; told for sure once it is unpacked)
        game.kind = game.title_id == 0 ? 0 : (game.title_id >> 56) == 0x04 ? 2 : 3;
        games.push_back(std::move(game));
    }
    // the game folders and the NSP files; an NSP that is an update (its id ends 800) goes with its game's, when that is here
    std::vector<Game> nsps;
    for (const Other& other : others) {
        if (other.folder) {
            games.push_back(ReadFolderGame(other.path));
        } else {
            nsps.push_back(ReadNspGame(other.path));
        }
    }
    for (Game& nsp : nsps) {
        if ((nsp.title_id & 0xFFF) != 0x800) {
            continue;
        }
        for (Game& base : nsps) {
            if (base.title_id && base.title_id == (nsp.title_id & ~0xFFFull) && (base.update.empty() || base.update < nsp.path)) {
                base.update = nsp.path; // (the last by name, of several: the newest, as such files are named)
                nsp.title_id = 0;       // (taken: not listed by itself)
            }
        }
    }
    // nx2-layered's game folders (/nx2/<name>/: exefs/ and romfs.bin, direct.txt), read where they are
    if (games_folder != "/nx2") {
        for (const std::string& name : ListFolders("/nx2")) {
            const std::string at = "/nx2/" + name;
            if (name[0] != '.' && IsGameFolder(at)) {
                games.push_back(ReadFolderGame(at));
            }
        }
    }
    for (Game& nsp : nsps) {
        if (!nsp.update.empty()) {
            nsp.note = "NSP and its update: unpacked for LayeredFS";
        }
        if ((nsp.title_id & 0xFFF) == 0x800) {
            nsp.error = "it is an update: put its game's NSP beside it";
        }
        if (nsp.title_id != 0 || !nsp.error.empty() || nsp.id.empty()) {
            if (nsp.id.empty() && nsp.error.empty() && nsp.note.rfind("NSP", 0) == 0) {
                nsp.note = "NSP: unpacked for LayeredFS (its title id is told then)";
            }
            games.push_back(std::move(nsp));
        }
    }
    if (changed || lines.size() != known.size()) {
        MakeFolders(kCache);
        if (std::FILE* f = std::fopen(OnCard(cache_path).c_str(), "wb")) {
            for (const auto& fields : lines) {
                for (std::size_t k = 0; k < fields.size(); ++k) {
                    std::fprintf(f, "%s%s", k ? "\t" : "", Flat(fields[k]).c_str());
                }
                std::fputc('\n', f);
            }
            std::fclose(f);
        }
    }
    // One entry for one game: a NUP, NSP or game card's dump of a game whose folder is here already goes with the folder
    // (the first of them, when there are several), to be deleted when the user says so.
    for (Game& folder : games) {
        if (folder.form != Game::Form::Folder || !folder.title_id) {
            continue;
        }
        for (Game& other : games) {
            if (other.form != Game::Form::Folder && other.title_id && other.error.empty() &&
                (other.title_id & ~0xFFFull) == (folder.title_id & ~0xFFFull)) {
                folder.dups.push_back(other);
                other.title_id = ~0ull; // (taken: dropped below)
            }
        }
        if (!folder.dups.empty()) {
            std::uint64_t size = 0;
            for (const Game& d : folder.dups) {
                size += d.size;
            }
            folder.note += "; also as " + std::string{folder.dups[0].form == Game::Form::Nup ? "a NUP file" : "an NSP file"} + " (" +
                           HumanSize(size) + ")";
        }
    }
    games.erase(std::remove_if(games.begin(), games.end(), [](const Game& g) { return g.title_id == ~0ull; }), games.end());
    std::sort(games.begin(), games.end(), [](const Game& a, const Game& b) {
        const std::string x = Lower(a.title), y = Lower(b.title);
        return x != y ? x < y : a.file < b.file;
    });
    return games;
}

void LoadIcon(Game& game, int& budget) {
    if (game.icon_tried || game.id.empty() || budget <= 0) {
        return;
    }
    game.icon_tried = true;
    --budget;
    SwitchFrontend::Ui::Image image;
    if (Images::LoadFile(OnCard(std::string{kCache} + "/" + game.id + ".jpg"), image, 256) && image.w == image.h) {
        game.icon_size = image.w;
        game.icon = std::move(image.px);
    }
}

std::vector<std::string> ModSets(const Game& game) {
    return ListFolders(game.Folder() + "/modsets");
}

std::vector<std::string> SaveSlots(const Game& game) {
    return ListFolders(game.Folder() + "/saves");
}

std::string SlotFolder(const Game& game, const std::string& slot) {
    return slot.empty() || slot == "default" ? game.Folder() + "/save" : game.Folder() + "/saves/" + slot;
}

std::string CleanSlotName(const std::string& typed) {
    std::string name;
    for (const char ch : typed) {
        const bool fine = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == ' ' || ch == '-' ||
                          ch == '_' || ch == '.';
        if (!fine || name.size() >= 32 || (ch == ' ' && !name.empty() && name.back() == ' ')) {
            continue; // (what is left out may leave two spaces together: one is kept)
        }
        name += ch;
    }
    // (a folder's name neither begins nor ends with a space or a dot on this kind of card)
    while (!name.empty() && (name.back() == ' ' || name.back() == '.')) {
        name.pop_back();
    }
    std::size_t first = 0;
    while (first < name.size() && (name[first] == ' ' || name[first] == '.')) {
        ++first;
    }
    name = name.substr(first);
    return Lower(name) == "default" ? std::string{} : name;
}

namespace {

bool CopyFileAtomic(const std::string& src_path, const std::string& dst_path,
                    const std::string& name, std::vector<char>& block, std::string& error) {
    std::FILE* in = std::fopen(src_path.c_str(), "rb");
    if (!in) {
        error = name + " couldn't be read";
        return false;
    }
    const std::string tmp_path = dst_path + ".tmp";
    std::FILE* out = std::fopen(tmp_path.c_str(), "wb");
    if (!out) {
        std::fclose(in);
        error = name + " couldn't be written";
        return false;
    }
    bool ok = true;
    for (;;) {
        const std::size_t got = std::fread(block.data(), 1, block.size(), in);
        if (got == 0) {
            ok = std::ferror(in) == 0;
            break;
        }
        if (std::fwrite(block.data(), 1, got, out) != got) {
            ok = false;
            break;
        }
    }
    std::fclose(in);
    if (ok && (std::fflush(out) != 0 || std::ferror(out) != 0)) {
        ok = false;
    }
    if (std::fclose(out) != 0) {
        ok = false;
    }
    if (!ok) {
        std::remove(tmp_path.c_str());
        error = name + " couldn't be copied (is the card full?)";
        return false;
    }
    if (std::rename(tmp_path.c_str(), dst_path.c_str()) != 0) {
        const int err = errno;
        bool renamed = false, removed = false;
        // Horizon OS (fsFsRenameFile) and Windows refuse rename() onto an existing file.
        if (err == EEXIST
#ifdef _WIN32
            || err == EACCES
#endif
        ) {
            if (std::remove(dst_path.c_str()) == 0) {
                removed = true;
                renamed = std::rename(tmp_path.c_str(), dst_path.c_str()) == 0;
            }
        }
        if (!renamed) {
            // (With the old file already gone, the whole new copy is all there is of it: kept, under its ".tmp" name.)
            if (!removed) {
                std::remove(tmp_path.c_str());
            }
            error = removed ? name + " was copied but couldn't be given its name: it is kept as " + name + ".tmp"
                            : name + " couldn't be copied (is the card full?)";
            return false;
        }
    }
    return true;
}

} // namespace

bool CopyFolder(const std::string& from_card_path, const std::string& to_card_path, std::string& error) {
    MakeFolders(to_card_path);
    std::vector<std::string> files;
    const std::vector<std::string> folders = ListFolders(from_card_path, &files);
    std::vector<char> block(1 << 20);
    for (const std::string& name : files) {
        if (!CopyFileAtomic(OnCard(from_card_path + "/" + name), OnCard(to_card_path + "/" + name),
                            name, block, error)) {
            return false;
        }
    }
    for (const std::string& name : folders) {
        if (!CopyFolder(from_card_path + "/" + name, to_card_path + "/" + name, error)) {
            return false;
        }
    }
    return true;
}

bool RemoveFolder(const std::string& card_path) {
    std::vector<std::string> files;
    const std::vector<std::string> folders = ListFolders(card_path, &files);
    bool ok = true;
    for (const std::string& name : files) {
        ok = std::remove(OnCard(card_path + "/" + name).c_str()) == 0 && ok;
    }
    for (const std::string& name : folders) {
        ok = RemoveFolder(card_path + "/" + name) && ok;
    }
    return rmdir(OnCard(card_path).c_str()) == 0 && ok;
}

} // namespace Flow
