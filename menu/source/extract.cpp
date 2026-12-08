// SPDX-License-Identifier: GPL-2.0-or-later

// A container's game unpacked into a game folder (extract.h). The console's own: it needs zstd (a NUP's files) and the
// console's AES (an NSP's). The layouts are the ones nx2-layered's tools read on a PC: tools/nup.py (a NUP and the RomFS image
// made of loose files) and tools/nsp.py (an NSP opened with the console's keys).

#include "extract.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#include <dirent.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <switch.h>

#include "zstd.h"

namespace Extract {
namespace {

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

u32 Rd32(const u8* p) {
    return static_cast<u32>(p[0]) | static_cast<u32>(p[1]) << 8 | static_cast<u32>(p[2]) << 16 | static_cast<u32>(p[3]) << 24;
}
u64 Rd64(const u8* p) {
    return static_cast<u64>(Rd32(p)) | static_cast<u64>(Rd32(p + 4)) << 32;
}
void Wr32(u8* p, u32 v) {
    for (int k = 0; k < 4; ++k) {
        p[k] = static_cast<u8>(v >> (8 * k));
    }
}
void Wr64(u8* p, u64 v) {
    Wr32(p, static_cast<u32>(v));
    Wr32(p + 4, static_cast<u32>(v >> 32));
}

// ---------------------------------------------------------------------------------------------
// What the thread is doing, for Look()

std::mutex g_mutex;
Progress g_progress;
std::atomic<u64> g_done{0};
std::atomic<bool> g_cancel{false};
std::thread g_thread;

void Stage(const std::string& text) {
    std::lock_guard lock{g_mutex};
    g_progress.stage = text;
}

constexpr std::size_t kBlock = 1 << 20;
const char* const kModules[] = {"rtld", "main", "subsdk0", "subsdk1", "subsdk2", "subsdk3", "subsdk4", "subsdk5", "subsdk6",
                                "subsdk7", "subsdk8", "subsdk9", "sdk"};

std::string Parent(const std::string& path) {
    return path.substr(0, path.rfind('/'));
}

void RemoveTree(const std::string& path) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) {
        return;
    }
    if (!S_ISDIR(st.st_mode)) {
        std::remove(path.c_str());
        return;
    }
    for (int guard = 0; guard < 1 << 20; ++guard) { // (one entry at a time: a folder isn't changed while it is read)
        DIR* d = opendir(path.c_str());
        if (!d) {
            break;
        }
        std::string next;
        while (const dirent* e = readdir(d)) {
            if (std::strcmp(e->d_name, ".") != 0 && std::strcmp(e->d_name, "..") != 0) {
                next = path + "/" + e->d_name;
                break;
            }
        }
        closedir(d);
        if (next.empty()) {
            break;
        }
        RemoveTree(next);
    }
    rmdir(path.c_str());
}

/// A file being written, a block at a time.
class Out {
public:
    bool Open(const std::string& path) {
        f = std::fopen(path.c_str(), "wb");
        if (f) {
            std::setvbuf(f, nullptr, _IOFBF, 1 << 20);
        }
        return f != nullptr;
    }
    bool Write(const void* data, std::size_t n) {
        if (!f || std::fwrite(data, 1, n, f) != n) {
            return false;
        }
        written += n;
        g_done += n;
        return true;
    }
    bool Zeros(u64 n) {
        static const u8 zero[0x1000] = {};
        while (n) {
            const std::size_t take = static_cast<std::size_t>(std::min<u64>(n, sizeof zero));
            if (!Write(zero, take)) {
                return false;
            }
            n -= take;
        }
        return true;
    }
    bool Close() {
        const bool ok = f && std::fclose(f) == 0;
        f = nullptr;
        return ok;
    }
    ~Out() {
        if (f) {
            std::fclose(f);
        }
    }
    u64 written{};

private:
    std::FILE* f{};
};

bool WriteSmall(const std::string& path, const void* data, std::size_t n) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) {
        return false;
    }
    const bool ok = std::fwrite(data, 1, n, f) == n;
    return std::fclose(f) == 0 && ok;
}

// ---------------------------------------------------------------------------------------------
// A RomFS image of loose files (tools/nup.py's RomFS): the header, the files' bytes each at a multiple of 16, then the four
// tables (folders and files by hash, and their entries).

struct RomFile {
    std::string name;
    u64 size;
    u32 source; // What gives its bytes (the caller's number).
};

struct RomDir {
    std::string name;
    int parent{};
    std::vector<int> subs;
    std::vector<RomFile> files;
};

struct RomLayout {
    std::vector<u8> head;           // 0x200 bytes
    std::vector<u8> tail;           // after the files' bytes: the padding, then the tables
    struct Piece {
        u32 source;
        u64 offset, size;           // in the data
    };
    std::vector<Piece> order;
    u64 size{};                     // the whole image
};

u32 NameHash(u32 parent, const std::string& name) {
    u32 h = parent ^ 123456789u;
    for (const char ch : name) {
        h = (h >> 5) | (h << 27);
        h ^= static_cast<u8>(ch);
    }
    return h;
}

u32 Buckets(u32 n) {
    if (n < 3) {
        return 3;
    }
    if (n < 19) {
        return n | 1;
    }
    const auto divisible = [](u32 v) {
        for (u32 p : {2u, 3u, 5u, 7u, 11u, 13u, 17u}) {
            if (v % p == 0) {
                return true;
            }
        }
        return false;
    };
    while (divisible(n)) {
        ++n;
    }
    return n;
}

/// files: path ("a/b/c.bin") -> (size, source). False when a file and a folder have one name.
bool LayOut(const std::map<std::string, std::pair<u64, u32>>& files, RomLayout& out, std::string& error) {
    struct Node {
        std::map<std::string, std::unique_ptr<Node>> dirs;
        std::map<std::string, std::pair<u64, u32>> files;
    };
    Node root;
    for (const auto& [path, entry] : files) {
        Node* d = &root;
        std::size_t at = 0;
        for (;;) {
            const std::size_t slash = path.find('/', at);
            if (slash == std::string::npos) {
                const std::string name = path.substr(at);
                if (d->dirs.count(name)) {
                    error = path + ": a file and a folder have the same name there";
                    return false;
                }
                d->files[name] = entry;
                break;
            }
            const std::string name = path.substr(at, slash - at);
            if (d->files.count(name)) {
                error = path + ": a file and a folder have the same name there";
                return false;
            }
            auto& next = d->dirs[name];
            if (!next) {
                next = std::make_unique<Node>();
            }
            d = next.get();
            at = slash + 1;
        }
    }
    // the folders in the order met, breadth first, each one's in the order of their names
    std::vector<RomDir> dirs(1);
    std::vector<const Node*> nodes{&root};
    for (std::size_t k = 0; k < nodes.size(); ++k) {
        const Node* n = nodes[k];
        for (const auto& [name, child] : n->dirs) {
            RomDir d;
            d.name = name;
            d.parent = static_cast<int>(k);
            dirs.push_back(std::move(d));
            dirs[k].subs.push_back(static_cast<int>(dirs.size()) - 1);
            nodes.push_back(child.get());
        }
        for (const auto& [name, entry] : n->files) {
            dirs[k].files.push_back({name, entry.first, entry.second});
        }
    }
    const auto pad4 = [](u64 n) { return (n + 3) & ~u64{3}; };
    std::vector<u32> dir_at(dirs.size());
    u32 at = 0;
    for (std::size_t k = 0; k < dirs.size(); ++k) {
        dir_at[k] = at;
        at += static_cast<u32>(0x18 + pad4(dirs[k].name.size()));
    }
    const u32 dirs_size = at;
    std::vector<std::vector<u32>> file_at(dirs.size());
    std::vector<std::vector<u64>> file_off(dirs.size());
    at = 0;
    u64 data = 0;
    std::size_t nfiles = 0;
    for (std::size_t k = 0; k < dirs.size(); ++k) {
        for (const RomFile& f : dirs[k].files) {
            data = (data + 15) & ~u64{15};
            file_at[k].push_back(at);
            file_off[k].push_back(data);
            out.order.push_back({f.source, data, f.size});
            at += static_cast<u32>(0x20 + pad4(f.name.size()));
            data += f.size;
            ++nfiles;
        }
    }
    const u32 files_size = at;
    constexpr u32 kNone = 0xFFFFFFFF;
    std::vector<u32> dir_hash(Buckets(static_cast<u32>(dirs.size())), kNone), file_hash(Buckets(static_cast<u32>(nfiles)), kNone);
    std::vector<u8> dir_table(dirs_size), file_table(files_size);
    for (std::size_t k = 0; k < dirs.size(); ++k) {
        const RomDir& d = dirs[k];
        u32 sibling = kNone;
        if (k) {
            const auto& sibs = dirs[static_cast<std::size_t>(d.parent)].subs;
            const auto it = std::find(sibs.begin(), sibs.end(), static_cast<int>(k));
            if (it + 1 != sibs.end()) {
                sibling = dir_at[static_cast<std::size_t>(*(it + 1))];
            }
        }
        const u32 parent_at = dir_at[static_cast<std::size_t>(d.parent)];
        const u32 h = NameHash(parent_at, d.name) % static_cast<u32>(dir_hash.size());
        u8* e = dir_table.data() + dir_at[k];
        Wr32(e, parent_at);
        Wr32(e + 4, sibling);
        Wr32(e + 8, d.subs.empty() ? kNone : dir_at[static_cast<std::size_t>(d.subs[0])]);
        Wr32(e + 12, d.files.empty() ? kNone : file_at[k][0]);
        Wr32(e + 16, dir_hash[h]);
        Wr32(e + 20, static_cast<u32>(d.name.size()));
        std::memcpy(e + 0x18, d.name.data(), d.name.size());
        dir_hash[h] = dir_at[k];
        for (std::size_t j = 0; j < d.files.size(); ++j) {
            const RomFile& f = d.files[j];
            const u32 fh = NameHash(dir_at[k], f.name) % static_cast<u32>(file_hash.size());
            u8* fe = file_table.data() + file_at[k][j];
            Wr32(fe, dir_at[k]);
            Wr32(fe + 4, j + 1 < d.files.size() ? file_at[k][j + 1] : kNone);
            Wr64(fe + 8, file_off[k][j]);
            Wr64(fe + 16, f.size);
            Wr32(fe + 24, file_hash[fh]);
            Wr32(fe + 28, static_cast<u32>(f.name.size()));
            std::memcpy(fe + 0x20, f.name.data(), f.name.size());
            file_hash[fh] = file_at[k][j];
        }
    }
    const u64 tables_at = (0x200 + data + 15) & ~u64{15};
    std::vector<u8> parts[4];
    parts[0].resize(dir_hash.size() * 4);
    for (std::size_t k = 0; k < dir_hash.size(); ++k) {
        Wr32(parts[0].data() + 4 * k, dir_hash[k]);
    }
    parts[1] = std::move(dir_table);
    parts[2].resize(file_hash.size() * 4);
    for (std::size_t k = 0; k < file_hash.size(); ++k) {
        Wr32(parts[2].data() + 4 * k, file_hash[k]);
    }
    parts[3] = std::move(file_table);
    out.head.assign(0x200, 0);
    Wr64(out.head.data(), 0x50);
    u64 where = tables_at;
    for (int k = 0; k < 4; ++k) {
        Wr64(out.head.data() + 8 + 16 * k, where);
        Wr64(out.head.data() + 16 + 16 * k, parts[k].size());
        where += parts[k].size();
    }
    Wr64(out.head.data() + 0x48, 0x200);
    out.tail.assign(tables_at - 0x200 - data, 0);
    for (auto& p : parts) {
        out.tail.insert(out.tail.end(), p.begin(), p.end());
    }
    out.size = where;
    return true;
}

// ---------------------------------------------------------------------------------------------
// A NUP container's files (tools/nup.py's Nup)

struct NupFile {
    u32 name_off, name_len;
    u64 size, at, kept;
    u8 digest[32];
    u8 codec;
};

struct NupPackage {
    u64 title;
    u32 root, exefs, romfs, version;
    int kind;
};

struct NupToc {
    std::vector<NupPackage> packages;
    std::vector<u8> toc;
    u64 ndirs{}, nfiles{};
    std::size_t dirs_at{}, files_at{}, children_at{}, pool_at{}, pool_size{};

    std::string Name(u32 off, u32 len) const {
        if (off + static_cast<u64>(len) > pool_size) {
            return {};
        }
        return std::string{reinterpret_cast<const char*>(toc.data() + pool_at + off), len};
    }
    NupFile File(u64 k) const {
        const u8* p = toc.data() + files_at + 0x50 * k;
        NupFile f;
        f.name_off = Rd32(p);
        f.name_len = Rd32(p + 4);
        f.size = Rd64(p + 8);
        f.at = Rd64(p + 16);
        f.kept = Rd64(p + 24);
        std::memcpy(f.digest, p + 0x20, 32);
        f.codec = p[0x40];
        return f;
    }
    /// Every file under a folder: its path from there, its number.
    bool Walk(u32 dir, const std::string& prefix, std::vector<std::pair<std::string, u64>>& out, int depth = 0) const {
        if (dir >= ndirs || depth > 64) {
            return false;
        }
        const u8* d = toc.data() + dirs_at + 0x18 * dir;
        const u32 first = Rd32(d + 8), count = Rd32(d + 12);
        if (children_at + 4 * (static_cast<u64>(first) + count) > toc.size()) {
            return false;
        }
        for (u32 k = 0; k < count; ++k) {
            const u32 node = Rd32(toc.data() + children_at + 4 * (first + k));
            if (node < ndirs) {
                const u8* sub = toc.data() + dirs_at + 0x18 * node;
                if (!Walk(node, prefix + Name(Rd32(sub), Rd32(sub + 4)) + "/", out, depth + 1)) {
                    return false;
                }
            } else if (node - ndirs < nfiles) {
                const NupFile f = File(node - ndirs);
                out.emplace_back(prefix + Name(f.name_off, f.name_len), node - ndirs);
            } else {
                return false;
            }
        }
        return true;
    }
};

bool ReadToc(Nup::Reader& r, NupToc& t, std::string& error) {
    u8 head[0x80];
    if (!r.ReadAt(0, head, sizeof head) || std::memcmp(head, "NUP\x01", 4) != 0) {
        error = "it isn't a NUP container";
        return false;
    }
    const u64 toc_at = Rd64(head + 8), toc_size = Rd64(head + 16);
    if (toc_size < 0x30 || toc_size > (512u << 20)) {
        error = "its table of contents isn't one this reads";
        return false;
    }
    t.toc.resize(toc_size);
    if (!r.ReadAt(toc_at, t.toc.data(), t.toc.size()) || std::memcmp(t.toc.data(), "TOC\x01", 4) != 0) {
        error = "its table of contents can't be read";
        return false;
    }
    const u8* p = t.toc.data();
    const u32 n = Rd32(p + 4);
    t.ndirs = Rd64(p + 8);
    t.nfiles = Rd64(p + 16);
    t.pool_at = static_cast<std::size_t>(Rd64(p + 24));
    t.pool_size = static_cast<std::size_t>(Rd64(p + 32));
    t.dirs_at = 0x30 + 0x40 * static_cast<std::size_t>(n);
    t.files_at = t.dirs_at + 0x18 * t.ndirs;
    t.children_at = t.files_at + 0x50 * t.nfiles;
    if (n == 0 || n > 64 || t.children_at > t.toc.size() || t.pool_at + t.pool_size > t.toc.size()) {
        error = "its table of contents isn't one this reads";
        return false;
    }
    for (u32 k = 0; k < n; ++k) {
        const u8* q = p + 0x30 + 0x40 * k;
        t.packages.push_back({Rd64(q), Rd32(q + 8), Rd32(q + 12), Rd32(q + 16), Rd32(q + 20), q[0x18]});
    }
    return true;
}

/// A NUP file's bytes written out, unpacked, and checked against its sum.
bool CopyNupFile(Nup::Reader& r, const NupFile& f, Out& out, std::string& error, const std::string& name) {
    Sha256Context sha;
    sha256ContextCreate(&sha);
    static std::vector<u8> in(kBlock), plain(kBlock);
    u64 got = 0;
    if (f.codec == 0) {
        for (u64 at = 0; at < f.kept; at += kBlock) {
            if (g_cancel) {
                error = "stopped";
                return false;
            }
            const std::size_t take = static_cast<std::size_t>(std::min<u64>(kBlock, f.kept - at));
            if (!r.ReadAt(f.at + at, in.data(), take)) {
                error = name + " can't be read from the container";
                return false;
            }
            sha256ContextUpdate(&sha, in.data(), take);
            if (!out.Write(in.data(), take)) {
                error = name + " couldn't be written (is the card full?)";
                return false;
            }
            got += take;
        }
    } else if (f.codec == 1) {
        ZSTD_DStream* z = ZSTD_createDStream();
        ZSTD_initDStream(z);
        bool ok = true;
        for (u64 at = 0; at < f.kept && ok;) {
            if (g_cancel) {
                error = "stopped";
                ok = false;
                break;
            }
            const std::size_t take = static_cast<std::size_t>(std::min<u64>(kBlock, f.kept - at));
            if (!r.ReadAt(f.at + at, in.data(), take)) {
                error = name + " can't be read from the container";
                ok = false;
                break;
            }
            at += take;
            ZSTD_inBuffer zin{in.data(), take, 0};
            while (zin.pos < zin.size) {
                ZSTD_outBuffer zout{plain.data(), plain.size(), 0};
                const std::size_t rc = ZSTD_decompressStream(z, &zout, &zin);
                if (ZSTD_isError(rc)) {
                    error = name + " can't be unpacked: the container is damaged";
                    ok = false;
                    break;
                }
                sha256ContextUpdate(&sha, plain.data(), zout.pos);
                if (zout.pos && !out.Write(plain.data(), zout.pos)) {
                    error = name + " couldn't be written (is the card full?)";
                    ok = false;
                    break;
                }
                got += zout.pos;
            }
        }
        // (what is left in the stream's window: a frame's last bytes)
        for (int guard = 0; ok && guard < 1 << 16; ++guard) {
            ZSTD_inBuffer zin{nullptr, 0, 0};
            ZSTD_outBuffer zout{plain.data(), plain.size(), 0};
            const std::size_t rc = ZSTD_decompressStream(z, &zout, &zin);
            if (ZSTD_isError(rc)) {
                break;
            }
            sha256ContextUpdate(&sha, plain.data(), zout.pos);
            if (zout.pos && !out.Write(plain.data(), zout.pos)) {
                error = name + " couldn't be written (is the card full?)";
                ok = false;
            }
            got += zout.pos;
            if (zout.pos == 0) {
                break;
            }
        }
        ZSTD_freeDStream(z);
        if (!ok) {
            return false;
        }
    } else {
        error = name + " is kept in a way this doesn't read";
        return false;
    }
    if (got != f.size) {
        error = name + ": " + std::to_string(got) + " bytes came out where the container says " + std::to_string(f.size);
        return false;
    }
    u8 sum[32];
    sha256ContextGetHash(&sha, sum);
    if (std::memcmp(sum, f.digest, 32) != 0) {
        error = name + " doesn't match the sum the container gives for it: the container is damaged";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// What a game is: its title id and kind, from its program (tools/game2.py's is_switch2 and tools/layered.py's kind)

/// The first word of an NSO module's code: 1 in a Switch 2 game's main (its image begins with a header's words), an
/// instruction in a Switch game's. -1 when it can't be told.
long long FirstWord(const std::vector<u8>& nso) {
    if (nso.size() < 0x100 || std::memcmp(nso.data(), "NSO0", 4) != 0) {
        return -1;
    }
    const u32 flags = Rd32(nso.data() + 0x0C);
    const u32 off = Rd32(nso.data() + 0x10), packed = Rd32(nso.data() + 0x60);
    if (off + static_cast<u64>(packed) > nso.size() || packed < 4) {
        return -1;
    }
    const u8* p = nso.data() + off;
    if (!(flags & 1)) {
        return Rd32(p);
    }
    if ((flags & 0x80) && std::memcmp(p, "ZBIC", 4) == 0) {
        return 1; // (ZBIC, met only in Switch 2 games' modules)
    }
    // LZ4: the first sequence begins with its literals, the image's first bytes
    const u8 token = p[0];
    u64 lit = token >> 4, at = 1;
    if (lit == 15) {
        u8 b;
        do {
            if (at >= packed) {
                return -1;
            }
            b = p[at++];
            lit += b;
        } while (b == 255);
    }
    if (lit < 4 || at + 4 > packed) {
        return -1;
    }
    return Rd32(p + at);
}

u64 NpdmProgramId(const std::vector<u8>& npdm) {
    if (npdm.size() < 0x80 || std::memcmp(npdm.data(), "META", 4) != 0) {
        return 0;
    }
    const u32 at = Rd32(npdm.data() + 0x70);
    if (at + 0x18ull > npdm.size() || std::memcmp(npdm.data() + at, "ACI0", 4) != 0) {
        return 0;
    }
    return Rd64(npdm.data() + at + 0x10);
}

std::vector<u8> ReadAll(const std::string& path) {
    std::vector<u8> out;
    if (std::FILE* f = std::fopen(path.c_str(), "rb")) {
        std::fseek(f, 0, SEEK_END);
        const long n = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        if (n > 0 && n < (256l << 20)) {
            out.resize(static_cast<std::size_t>(n));
            if (std::fread(out.data(), 1, out.size(), f) != out.size()) {
                out.clear();
            }
        }
        std::fclose(f);
    }
    return out;
}

struct Facts {
    u64 title_id{};
    std::string title, publisher, version;
    std::vector<u8> icon, nacp;
};

/// info.txt, and the game's icon and control data, beside its exefs/ and romfs.bin.
bool WriteInfo(const std::string& folder, const Facts& facts, std::string& error) {
    const std::vector<u8> main = ReadAll(folder + "/exefs/main");
    const std::vector<u8> npdm = ReadAll(folder + "/exefs/main.npdm");
    if (main.empty()) {
        error = "the game's program has no main module";
        return false;
    }
    // (a 32-bit game, kind 4, runs only in place of a 32-bit title with the same address space: its main.npdm's flags)
    const bool npdm_ok = npdm.size() > 0x0C && std::memcmp(npdm.data(), "META", 4) == 0;
    const bool bits32 = npdm_ok && !(npdm[0x0C] & 1);
    const int aspace = npdm_ok ? (npdm[0x0C] >> 1) & 7 : -1;
    u64 title = facts.title_id ? facts.title_id : NpdmProgramId(npdm);
    const bool switch2 = !bits32 && FirstWord(main) == 1;
    const int kind = bits32 ? 4 : !switch2 ? 1 : (title >> 56) == 0x04 ? 2 : 3;
    u64 save = 0, journal = 0;
    if (facts.nacp.size() >= 0x3090) {
        save = Rd64(facts.nacp.data() + 0x3080);
        journal = Rd64(facts.nacp.data() + 0x3088);
    }
    std::FILE* f = std::fopen((folder + "/info.txt").c_str(), "wb");
    if (!f) {
        error = "info.txt couldn't be written";
        return false;
    }
    const auto flat = [](std::string s) {
        for (char& c : s) {
            if (c == '\n' || c == '\r') {
                c = ' ';
            }
        }
        return s;
    };
    std::fprintf(f, "# a game unpacked by nx2-flow for kaiHEN's LayeredFS\ntitle_id=%016llx\nkind=%d\ntitle=%s\npublisher=%s\nversion=%s\n"
                    "save=%llu\njournal=%llu\n",
                 static_cast<unsigned long long>(title), kind, flat(facts.title).c_str(), flat(facts.publisher).c_str(),
                 flat(facts.version).c_str(), static_cast<unsigned long long>(save), static_cast<unsigned long long>(journal));
    if (bits32) {
        std::fprintf(f, "aspace=%d\n", aspace);
    }
    const bool ok = std::fclose(f) == 0;
    if (!facts.icon.empty()) {
        WriteSmall(folder + "/icon.jpg", facts.icon.data(), facts.icon.size());
    }
    if (!facts.nacp.empty()) {
        WriteSmall(folder + "/control.nacp", facts.nacp.data(), facts.nacp.size());
    }
    if (!ok) {
        error = "info.txt couldn't be written";
    }
    return ok;
}

/// An empty <name>.stub for each module name the game hasn't: the title it runs in place of keeps none of its own.
bool WriteStubs(const std::string& exefs) {
    for (const char* m : kModules) {
        struct stat st;
        if (stat((exefs + "/" + m).c_str(), &st) != 0 && !WriteSmall(exefs + "/" + m + ".stub", "", 0)) {
            return false;
        }
    }
    return true;
}

/// Whether a file of `size` can be made on the card (a card of the FAT32 kind takes none of 4 GB or more): a file of that size
/// made and deleted at once, only when it is that large.
bool TakesSize(const std::string& folder, u64 size) {
    if (size < (4ull << 30)) {
        return true;
    }
    const std::string probe = folder + "/.size-probe";
    std::FILE* f = std::fopen(probe.c_str(), "wb");
    if (!f) {
        return false;
    }
    const bool ok = ftruncate(fileno(f), static_cast<off_t>(4ull << 30)) == 0;
    std::fclose(f);
    std::remove(probe.c_str());
    return ok;
}

// ---------------------------------------------------------------------------------------------
// A NUP container's game

struct NupPlan {
    std::map<std::string, u64> modules;                    // exefs: name -> file number (the newest that has a program)
    std::map<std::string, std::pair<u64, u32>> files;       // romfs path -> (size, file number), later layers over earlier
    std::vector<u64> numbers;                              // the RomFS's sources: a file number each
    RomLayout layout;
    u64 total{};                                           // bytes to write
};

bool PlanNup(Nup::Reader& r, NupToc& t, NupPlan& plan, std::string& error) {
    if (!ReadToc(r, t, error)) {
        return false;
    }
    // the game first, then its updates by version (tools/game2.py's Dump)
    std::vector<const NupPackage*> layers;
    for (const NupPackage& p : t.packages) {
        if (p.kind == 0 || p.kind == 1) {
            layers.push_back(&p);
        }
    }
    std::stable_sort(layers.begin(), layers.end(), [](const NupPackage* a, const NupPackage* b) {
        return (a->kind != 0) != (b->kind != 0) ? a->kind == 0 : a->version < b->version;
    });
    if (layers.empty()) {
        error = "it has no game in it (only added content)";
        return false;
    }
    std::map<std::string, u64> files_of_path;
    for (const NupPackage* p : layers) {
        if (p->exefs != 0xFFFFFFFF) {
            std::vector<std::pair<std::string, u64>> list;
            if (!t.Walk(p->exefs, "", list)) {
                error = "its table of contents is damaged";
                return false;
            }
            std::map<std::string, u64> mods;
            for (auto& [name, k] : list) {
                mods[name] = k;
            }
            if (mods.count("main")) {
                plan.modules = std::move(mods);
            }
        }
        if (p->romfs != 0xFFFFFFFF) {
            std::vector<std::pair<std::string, u64>> list;
            if (!t.Walk(p->romfs, "", list)) {
                error = "its table of contents is damaged";
                return false;
            }
            for (auto& [path, k] : list) {
                files_of_path[path] = k;
            }
        }
    }
    if (!plan.modules.count("main")) {
        error = "it has no program (an exefs folder with \"main\" in it)";
        return false;
    }
    for (const auto& [path, k] : files_of_path) {
        plan.files[path] = {t.File(k).size, static_cast<u32>(plan.numbers.size())};
        plan.numbers.push_back(k);
    }
    if (!plan.files.empty() && !LayOut(plan.files, plan.layout, error)) {
        return false;
    }
    for (const auto& [name, k] : plan.modules) {
        plan.total += t.File(k).size;
    }
    plan.total += plan.layout.size;
    return true;
}

// Why the unpacking folder couldn't be made: the system's own reason, and how much is free (a full card is the usual one).
std::string FolderNotMade(const std::string& work) {
    const int why = errno;
    std::string said = "the game's folder couldn't be made on the card (" + work + ": " + std::strerror(why) + ")";
    if (const u64 free = FreeSpace(Parent(work) + "/")) {
        said += "; " + std::to_string(free >> 20) + " MB is free";
    }
    return said;
}

void RunNup(std::vector<Nup::Part> parts, std::string into) {
    std::string error;
    const std::string work = Parent(into) + "/." + into.substr(into.rfind('/') + 1) + ".unpacking";
    Nup::Reader r{parts};
    NupToc toc;
    NupPlan plan;
    Facts facts;
    Nup::Info info;
    std::string ignored;
    bool ok = PlanNup(r, toc, plan, error);
    if (ok) {
        {
            std::lock_guard lock{g_mutex};
            g_progress.total = plan.total;
        }
        if (Nup::Read(parts, info, ignored)) {
            facts.title_id = info.title_id;
            facts.title = info.title;
            facts.publisher = info.publisher;
            facts.version = info.display_version;
            facts.icon = info.icon;
            facts.nacp = info.nacp;
        }
        const u64 free = FreeSpace(Parent(into) + "/");
        if (free && free < plan.total + (64ull << 20)) {
            error = "it needs " + std::to_string(plan.total >> 20) + " MB on the card once unpacked, and " + std::to_string(free >> 20) +
                    " MB is free";
            ok = false;
        }
    }
    if (ok) {
        RemoveTree(work);
        ok = mkdir(work.c_str(), 0777) == 0 && mkdir((work + "/exefs").c_str(), 0777) == 0;
        if (!ok) {
            error = FolderNotMade(work);
        }
    }
    if (ok && !TakesSize(work, plan.layout.size)) {
        error = "the game's files are one file of " + std::to_string(plan.layout.size >> 20) + " MB, and this card takes no file of 4 GB "
                "or more: it is FAT32. LayeredFS needs an exFAT card.";
        ok = false;
    }
    for (const auto& [name, k] : plan.modules) {
        if (!ok) {
            break;
        }
        Stage("The game's program: " + name);
        Out out;
        ok = out.Open(work + "/exefs/" + name) && CopyNupFile(r, toc.File(k), out, error, "exefs/" + name) && out.Close();
        if (!ok && error.empty()) {
            error = "exefs/" + name + " couldn't be written (is the card full?)";
        }
    }
    if (ok) {
        ok = WriteStubs(work + "/exefs");
        if (!ok) {
            error = "the game's program couldn't be written";
        }
    }
    if (ok && !plan.files.empty()) {
        Stage("The game's files (" + std::to_string(plan.files.size()) + ")");
        Out out;
        ok = out.Open(work + "/romfs.bin") && out.Write(plan.layout.head.data(), plan.layout.head.size());
        u64 at = 0;
        for (const RomLayout::Piece& piece : plan.layout.order) {
            if (!ok) {
                break;
            }
            ok = out.Zeros(piece.offset - at);
            const u64 k = plan.numbers[piece.source];
            const NupFile f = toc.File(k);
            ok = ok && CopyNupFile(r, f, out, error, toc.Name(f.name_off, f.name_len));
            at = piece.offset + piece.size;
        }
        ok = ok && out.Write(plan.layout.tail.data(), plan.layout.tail.size()) && out.Close();
        if (ok && out.written != plan.layout.size) {
            error = "romfs.bin came out " + std::to_string(out.written) + " bytes for " + std::to_string(plan.layout.size);
            ok = false;
        }
        if (!ok && error.empty()) {
            error = "romfs.bin couldn't be written (is the card full?)";
        }
    }
    if (ok) {
        Stage("What the game is");
        ok = WriteInfo(work, facts, error);
    }
    if (ok) {
        RemoveTree(into);
        ok = rename(work.c_str(), into.c_str()) == 0;
        if (!ok) {
            error = "the game's folder couldn't be given its name";
        }
    }
    if (!ok) {
        RemoveTree(work);
    }
    std::lock_guard lock{g_mutex};
    g_progress.running = false;
    g_progress.finished = true;
    g_progress.done = g_done;
    g_progress.error = ok ? std::string{} : (g_cancel ? std::string{"stopped: nothing was kept, and the container is as it was"} : error);
    g_progress.folder = ok ? into : std::string{};
    g_progress.stage = ok ? "Done" : "Stopped";
}

// ---------------------------------------------------------------------------------------------
// An NSP file's game (tools/nsp.py)

using Keys = std::map<std::string, std::vector<u8>>;

bool LoadKeys(const std::string& path, Keys& keys) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        return false;
    }
    char line[512];
    while (std::fgets(line, sizeof line, f)) {
        char* eq = std::strchr(line, '=');
        if (!eq) {
            continue;
        }
        std::string k{line, static_cast<std::size_t>(eq - line)}, v{eq + 1};
        const auto trim = [](std::string& s) {
            while (!s.empty() && (s.back() == ' ' || s.back() == '\r' || s.back() == '\n' || s.back() == '\t')) {
                s.pop_back();
            }
            std::size_t a = 0;
            while (a < s.size() && (s[a] == ' ' || s[a] == '\t')) {
                ++a;
            }
            s = s.substr(a);
        };
        trim(k);
        trim(v);
        for (char& c : k) {
            c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
        }
        std::vector<u8> bytes;
        bool hex = v.size() % 2 == 0 && !v.empty();
        for (std::size_t i = 0; hex && i < v.size(); i += 2) {
            const auto nib = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
            const int a = nib(v[i]), b = nib(v[i + 1]);
            if (a < 0 || b < 0) {
                hex = false;
                break;
            }
            bytes.push_back(static_cast<u8>(a << 4 | b));
        }
        if (hex) {
            keys[k] = std::move(bytes);
        }
    }
    std::fclose(f);
    return true;
}

const std::vector<u8>* Key(const Keys& keys, const std::string& name, std::size_t size) {
    const auto it = keys.find(name);
    return it == keys.end() || it->second.size() != size ? nullptr : &it->second;
}

std::string Hex2(int v) {
    char t[4];
    std::snprintf(t, sizeof t, "%02x", v & 0xFF);
    return t;
}

struct Pfs0Entry {
    u64 offset, size; // From the PFS0's start.
};

using ReadFn = std::function<bool(u64 at, void* to, std::size_t n)>;

bool Pfs0(const ReadFn& read, std::map<std::string, Pfs0Entry>& out) {
    u8 head[16];
    if (!read(0, head, 16) || std::memcmp(head, "PFS0", 4) != 0) {
        return false;
    }
    const u32 n = Rd32(head + 4), strsize = Rd32(head + 8);
    if (n > 4096 || strsize > (1u << 20)) {
        return false;
    }
    std::vector<u8> table(n * 24 + strsize + 1, 0);
    if (!read(16, table.data(), table.size() - 1)) {
        return false;
    }
    const u64 data = 16 + n * 24ull + strsize;
    for (u32 k = 0; k < n; ++k) {
        const u8* e = table.data() + k * 24;
        const u32 name = Rd32(e + 16);
        if (name >= strsize) {
            return false;
        }
        out[reinterpret_cast<const char*>(table.data() + n * 24 + name)] = {data + Rd64(e), Rd64(e + 8)};
    }
    return true;
}

/// A file read a stretch at a time (the NSP).
struct File {
    std::FILE* f{};
    ~File() {
        if (f) {
            std::fclose(f);
        }
    }
    bool ReadAt(u64 at, void* to, std::size_t n) {
        return f && fseeko(f, static_cast<off_t>(at), SEEK_SET) == 0 && std::fread(to, 1, n, f) == n;
    }
};


/// An NCZ: an NCA compressed by nsz (an NSZ's or an XCZ's). Its first 0x4000 bytes are the NCA's as they are (the header);
/// then "NCZSECTN" and its sections' table, then, when it is compressed in blocks, "NCZBLOCK" and the blocks' sizes; then the
/// NCA's bytes from 0x4000 on with their encryption taken off, as one zstd stream or as zstd blocks. Read here as the NCA's
/// own bytes, decrypted: a read anywhere of a block, or of a stream read forward (a read before what is kept begins it again).
class Ncz {
public:
    Ncz(File& f, u64 base, u64 size) : f{f}, base{base}, size{size} {}
    ~Ncz() {
        if (z) {
            ZSTD_freeDStream(z);
        }
        if (dctx) {
            ZSTD_freeDCtx(dctx);
        }
    }

    bool Open() {
        u8 head[16];
        if (!f.ReadAt(base + 0x4000, head, 16) || std::memcmp(head, "NCZSECTN", 8) != 0) {
            return false;
        }
        const u64 count = Rd64(head + 8);
        if (count > 64) {
            return false;
        }
        u64 at = 0x4000 + 16 + count * 0x40;
        u8 bh[24];
        if (f.ReadAt(base + at, bh, 24) && std::memcmp(bh, "NCZBLOCK", 8) == 0) {
            blocks = true;
            shift = bh[11];
            const u32 n = Rd32(bh + 12);
            plain_size = Rd64(bh + 16);
            if (shift < 12 || shift > 30 || n == 0 || n > (1u << 24)) {
                return false;
            }
            std::vector<u8> sizes(n * 4ull);
            if (!f.ReadAt(base + at + 24, sizes.data(), sizes.size())) {
                return false;
            }
            u64 off = at + 24 + sizes.size();
            for (u32 k = 0; k < n; ++k) {
                block_at.push_back(off);
                block_size.push_back(Rd32(sizes.data() + k * 4));
                off += block_size.back();
            }
            dctx = ZSTD_createDCtx();
        } else {
            data_at = at;
            z = ZSTD_createDStream();
            ZSTD_initDStream(z);
        }
        return true;
    }

    /// n bytes at pos in the NCA (pos at 0x4000 or after), decrypted.
    bool Read(u64 pos, u8* to, std::size_t n) {
        if (pos < 0x4000) {
            return false;
        }
        pos -= 0x4000;
        while (n) {
            std::size_t got = blocks ? FromBlock(pos, to, n) : FromStream(pos, to, n);
            if (!got) {
                return false;
            }
            pos += got;
            to += got;
            n -= got;
        }
        return true;
    }

private:
    std::size_t FromBlock(u64 pos, u8* to, std::size_t n) {
        const u64 bs = u64{1} << shift;
        const u64 k = pos >> shift;
        if (k >= block_at.size()) {
            return 0;
        }
        if (k != have_block) {
            const u64 want = std::min<u64>(bs, plain_size - k * bs);
            plain.resize(static_cast<std::size_t>(want));
            if (block_size[k] >= want) {  // (kept as it is: compressed it was no smaller)
                if (!f.ReadAt(base + block_at[k], plain.data(), plain.size())) {
                    return 0;
                }
            } else {
                packed.resize(block_size[k]);
                if (!f.ReadAt(base + block_at[k], packed.data(), packed.size())) {
                    return 0;
                }
                const std::size_t rc = ZSTD_decompressDCtx(dctx, plain.data(), plain.size(), packed.data(), packed.size());
                if (ZSTD_isError(rc) || rc != plain.size()) {
                    return 0;
                }
            }
            have_block = k;
        }
        const u64 in = pos - k * bs;
        const std::size_t take = static_cast<std::size_t>(std::min<u64>(n, plain.size() - in));
        std::memcpy(to, plain.data() + in, take);
        return take;
    }

    // (the stream: the last two pieces it gave are kept, so a read a little behind needn't begin it again)
    std::size_t FromStream(u64 pos, u8* to, std::size_t n) {
        for (;;) {
            for (int k = 0; k < 2; ++k) {
                const Piece& p = pieces[k];
                if (pos >= p.at && pos < p.at + p.data.size()) {
                    const std::size_t take = static_cast<std::size_t>(std::min<u64>(n, p.at + p.data.size() - pos));
                    std::memcpy(to, p.data.data() + (pos - p.at), take);
                    return take;
                }
            }
            if (pos < out_pos) {  // (behind what is kept: from the start again)
                ZSTD_initDStream(z);
                in_pos = out_pos = 0;
                in_have = in_used = 0;
                pieces[0].data.clear();
                pieces[1].data.clear();
            }
            // the next piece
            cur ^= 1;
            Piece& p = pieces[cur];
            p.at = out_pos;
            p.data.resize(kPiece);
            ZSTD_outBuffer zout{p.data.data(), p.data.size(), 0};
            while (zout.pos < zout.size) {
                if (in_used == in_have) {
                    const u64 left = size > data_at + in_pos ? size - data_at - in_pos : 0;
                    in_have = static_cast<std::size_t>(std::min<u64>(input.size(), left));
                    in_used = 0;
                    if (!in_have || !f.ReadAt(base + data_at + in_pos, input.data(), in_have)) {
                        in_have = 0;
                        break;
                    }
                    in_pos += in_have;
                }
                ZSTD_inBuffer zin{input.data(), in_have, in_used};
                const std::size_t rc = ZSTD_decompressStream(z, &zout, &zin);
                in_used = zin.pos;
                if (ZSTD_isError(rc)) {
                    break;
                }
            }
            p.data.resize(zout.pos);
            out_pos += zout.pos;
            if (!zout.pos) {
                return 0;  // (the stream ended before pos, or is damaged)
            }
        }
    }

    static constexpr std::size_t kPiece = 8 << 20;
    struct Piece {
        u64 at{};
        std::vector<u8> data;
    };

    File& f;
    u64 base, size;
    bool blocks{};
    // blocks
    u32 shift{};
    u64 plain_size{};
    std::vector<u64> block_at;
    std::vector<u32> block_size;
    ZSTD_DCtx* dctx{};
    u64 have_block{~u64{0}};
    std::vector<u8> plain, packed;
    // the stream
    ZSTD_DStream* z{};
    u64 data_at{}, in_pos{}, out_pos{};
    std::vector<u8> input = std::vector<u8>(1 << 20);
    std::size_t in_have{}, in_used{};
    Piece pieces[2];
    int cur{};
};

struct Section {
    int index{}, fs{}, hash{}, crypto{};
    u64 start{}, end{};
    u8 ctr[8]{};          // The counter's upper half, as the counter has it (big endian).
    u64 data_off{}, data_size{};
    bool has_data{};
    bool packed{};        // Compressed (LZ4 in blocks): its table, by offset and size
    u64 packed_off{}, packed_size{};
    bool sparse{};
    bool patch{};         // An update's patch (BKTR)
    u64 rel_off{}, rel_size{}, sub_off{}, sub_size{};
};

class Nca {
public:
    Nca(File& f, u64 base, u64 size) : f{f}, base{base}, size{size} {}

    /// An NCZ (nsz's): its bytes are read through it, already decrypted.
    std::unique_ptr<Ncz> ncz;

    /// The header read with the keys. False, with `why`, when it can't be.
    bool Open(const Keys& keys, const std::map<std::string, std::vector<u8>>& title_keys) {
        const auto* hk = Key(keys, "header_key", 32);
        if (!hk) {
            why = "prod.keys has no header_key";
            return false;
        }
        std::vector<u8> enc(0xC00);
        h.resize(0xC00);
        if (!f.ReadAt(base, enc.data(), enc.size())) {
            why = "it can't be read";
            return false;
        }
        Aes128XtsContext xts;
        aes128XtsContextCreate(&xts, hk->data(), hk->data() + 16, false);
        for (u64 s = 0; s < 6; ++s) {
            aes128XtsContextResetSector(&xts, s, true);
            aes128XtsDecrypt(&xts, h.data() + s * 0x200, enc.data() + s * 0x200, 0x200);
        }
        if (std::memcmp(h.data() + 0x200, "NCA3", 4) != 0) {
            why = "its header isn't one this reads (wrong keys, or an NCA of another kind)";
            return false;
        }
        content_type = h[0x205];
        program_id = Rd64(h.data() + 0x210);
        const int generation = std::max(h[0x206], h[0x220]);
        const int key_index = std::max(generation - 1, 0);
        const u8* rights = h.data() + 0x230;
        bool any = false;
        for (int k = 0; k < 16; ++k) {
            any = any || rights[k];
        }
        if (any) {
            const auto it = title_keys.find(std::string{reinterpret_cast<const char*>(rights), 16});
            const auto* kek = Key(keys, "titlekek_" + Hex2(key_index), 16);
            if (it == title_keys.end()) {
                why = "its title key is in a ticket this NSP doesn't have";
            } else if (!kek) {
                why = "prod.keys has no titlekek_" + Hex2(key_index) + " (keys from a firmware older than the game?)";
            } else {
                Aes128Context ecb;
                aes128ContextCreate(&ecb, kek->data(), false);
                aes128DecryptBlock(&ecb, key, it->second.data());
                has_key = true;
            }
        } else {
            const auto* kaek = Key(keys, "key_area_key_application_" + Hex2(key_index), 16);
            if (!kaek) {
                why = "prod.keys has no key_area_key_application_" + Hex2(key_index);
            } else {
                Aes128Context ecb;
                aes128ContextCreate(&ecb, kaek->data(), false);
                aes128DecryptBlock(&ecb, key, h.data() + 0x300 + 0x20);
                has_key = true;
            }
        }
        if (ncz && !has_key) {  // (its bytes are decrypted already: the key is wanted only for an update's patch)
            has_key = true;
            key_known = false;
            why.clear();
        }
        for (int i = 0; i < 4; ++i) {
            const u32 start = Rd32(h.data() + 0x240 + i * 0x10), end = Rd32(h.data() + 0x244 + i * 0x10);
            if (!end) {
                continue;
            }
            const u8* fh = h.data() + 0x400 + i * 0x200;
            Section s;
            s.index = i;
            s.start = start * 0x200ull;
            s.end = end * 0x200ull;
            s.fs = fh[2];
            s.hash = fh[3];
            s.crypto = fh[4];
            for (int k = 0; k < 8; ++k) {
                s.ctr[k] = fh[0x147 - k];
            }
            if (fh[3] == 2) {
                s.data_off = Rd64(fh + 0x40);
                s.data_size = Rd64(fh + 0x48);
                s.has_data = true;
            } else if (fh[3] == 3 && std::memcmp(fh + 8, "IVFC", 4) == 0) {
                s.data_off = Rd64(fh + 8 + 0x10 + 5 * 0x18);
                s.data_size = Rd64(fh + 8 + 0x10 + 5 * 0x18 + 8);
                s.has_data = true;
            }
            if (std::memcmp(fh + 0x188, "BKTR", 4) == 0 && Rd64(fh + 0x180)) {
                s.packed = true;
                s.packed_off = Rd64(fh + 0x178);
                s.packed_size = Rd64(fh + 0x180);
            }
            for (int k = 0x148; k < 0x178; ++k) {
                s.sparse = s.sparse || fh[k];
            }
            if (std::memcmp(fh + 0x110, "BKTR", 4) == 0 && std::memcmp(fh + 0x130, "BKTR", 4) == 0) {
                s.patch = true;
                s.rel_off = Rd64(fh + 0x100);
                s.rel_size = Rd64(fh + 0x108);
                s.sub_off = Rd64(fh + 0x120);
                s.sub_size = Rd64(fh + 0x128);
            }
            sections.push_back(s);
        }
        return true;
    }

    /// n bytes at pos in the section, decrypted with AES-CTR (upper: the counter's upper half; the section's own if null).
    bool Raw(const Section& s, u64 pos, u8* to, std::size_t n, const u8* upper = nullptr) {
        if (!has_key) {
            return false;
        }
        if (ncz) {
            // (decrypted by nsz with the section's own counter: a stretch of an update's patch encrypted with another one is
            // that counter's again, and then this one's off)
            if (!ncz->Read(s.start + pos, to, n)) {
                why = "the NCZ can't be unpacked: the file is damaged";
                return false;
            }
            if (upper && std::memcmp(upper, s.ctr, 8) != 0) {
                if (!key_known) {
                    why = "its update's patch needs its title key, and the NSZ has no ticket for it";
                    return false;
                }
                Recrypt(s.start + pos, to, n, s.ctr);
                Recrypt(s.start + pos, to, n, upper);
            }
            return true;
        }
        pos += s.start;
        const u64 from = pos & ~u64{15}, to_end = (pos + n + 15) & ~u64{15};
        buf.resize(static_cast<std::size_t>(to_end - from));
        if (!f.ReadAt(base + from, buf.data(), buf.size())) {
            return false;
        }
        u8 ctr[16];
        std::memcpy(ctr, upper ? upper : s.ctr, 8);
        const u64 block = from >> 4;
        for (int k = 0; k < 8; ++k) {
            ctr[8 + k] = static_cast<u8>(block >> (56 - 8 * k));
        }
        Aes128CtrContext c;
        aes128CtrContextCreate(&c, key, ctr);
        aes128CtrCrypt(&c, buf.data(), buf.data(), buf.size());
        std::memcpy(to, buf.data() + (pos & 15), n);
        return true;
    }

    /// n bytes at off in the section's data, decrypted.
    bool Read(const Section& s, u64 off, u8* to, std::size_t n) {
        const u64 pos = s.data_off + off;
        if (s.patch) {
            return Patched(s, pos, to, n);
        }
        if (ncz) {
            return Raw(s, pos, to, n);
        }
        if (s.crypto == 1) {
            return f.ReadAt(base + s.start + pos, to, n);
        }
        if (s.crypto == 3) {
            return Raw(s, pos, to, n);
        }
        why = "a section is encrypted in a way this doesn't read (type " + std::to_string(s.crypto) + ")";
        return false;
    }

    // An update's patch: where each stretch of the patched RomFS is (in the patch, or in the game's own), and the counter each
    // stretch of the patch was encrypted with.
    Nca* under{};
    const Section* under_section{};

    bool Tables(const Section& s) {
        if (tables_read) {
            return true;
        }
        tables_read = true;
        std::vector<u8> t(static_cast<std::size_t>(s.rel_size));
        if (!Raw(s, s.rel_off, t.data(), t.size())) {
            return false;
        }
        const u32 buckets = Rd32(t.data() + 4);
        patched_size = Rd64(t.data() + 8);
        for (u32 b = 0; b < buckets; ++b) {
            const std::size_t at = 0x4000 * (b + 1);
            if (at + 0x10 > t.size()) {
                return false;
            }
            const u32 count = Rd32(t.data() + at + 4);
            for (u32 e = 0; e < count; ++e) {
                const u8* p = t.data() + at + 0x10 + e * 0x14;
                if (p + 0x14 > t.data() + t.size()) {
                    return false;
                }
                where.push_back({Rd64(p), Rd64(p + 8), Rd32(p + 16)});
            }
        }
        std::vector<u8> c(static_cast<std::size_t>(s.sub_size));
        if (!Raw(s, s.sub_off, c.data(), c.size())) {
            return false;
        }
        const u32 cb = Rd32(c.data() + 4);
        for (u32 b = 0; b < cb; ++b) {
            const std::size_t at = 0x4000 * (b + 1);
            if (at + 0x10 > c.size()) {
                return false;
            }
            const u32 count = Rd32(c.data() + at + 4);
            for (u32 e = 0; e < count; ++e) {
                const u8* p = c.data() + at + 0x10 + e * 0x10;
                if (p + 0x10 > c.data() + c.size()) {
                    return false;
                }
                counters.push_back({Rd64(p), Rd32(p + 12)});
            }
        }
        counters.push_back({s.rel_off, static_cast<u32>(s.ctr[4]) << 24 | static_cast<u32>(s.ctr[5]) << 16 |
                                           static_cast<u32>(s.ctr[6]) << 8 | s.ctr[7]});
        return !where.empty();
    }

    bool Patched(const Section& s, u64 pos, u8* to, std::size_t n) {
        if (!Tables(s)) {
            why = "the update's patch tables can't be read";
            return false;
        }
        while (n) {
            auto it = std::upper_bound(where.begin(), where.end(), pos, [](u64 p, const Where& w) { return p < w.virt; });
            if (it == where.begin()) {
                return false;
            }
            --it;
            const u64 end = it + 1 != where.end() ? (it + 1)->virt : patched_size;
            if (end <= pos) {
                return false;
            }
            const std::size_t take = static_cast<std::size_t>(std::min<u64>(n, end - pos));
            u64 src = it->phys + (pos - it->virt);
            if (!it->in_patch) {
                if (!under || !under_section) {
                    why = "this is an update: it needs the game it is over";
                    return false;
                }
                if (!under->Raw(*under_section, src, to, take)) {
                    return false;
                }
            } else {
                std::size_t left = take;
                u8* p = to;
                while (left) {
                    auto c = std::upper_bound(counters.begin(), counters.end(), src, [](u64 v, const Counter& k) { return v < k.at; });
                    if (c == counters.begin()) {
                        return false;
                    }
                    --c;
                    const u64 stop = c + 1 != counters.end() ? (c + 1)->at : src + left;
                    const std::size_t part = static_cast<std::size_t>(std::min<u64>(left, stop - src));
                    u8 upper[8];
                    std::memcpy(upper, s.ctr, 4);
                    upper[4] = static_cast<u8>(c->value >> 24);
                    upper[5] = static_cast<u8>(c->value >> 16);
                    upper[6] = static_cast<u8>(c->value >> 8);
                    upper[7] = static_cast<u8>(c->value);
                    if (!Raw(s, src, p, part, upper)) {
                        return false;
                    }
                    src += part;
                    p += part;
                    left -= part;
                }
            }
            pos += take;
            to += take;
            n -= take;
        }
        return true;
    }

    File& f;
    u64 base, size;
    std::vector<u8> h;
    int content_type{-1};
    u64 program_id{};
    u8 key[16]{};
    bool has_key{};
    bool key_known{true};  // (false: an NCZ read without its title key)
    std::string why;
    std::vector<Section> sections;

private:
    /// AES-CTR over n bytes at pos in the NCA (with the counter's upper half): the same both ways.
    void Recrypt(u64 pos, u8* data, std::size_t n, const u8* upper) {
        const u64 from = pos & ~u64{15};
        std::vector<u8> ks(static_cast<std::size_t>(((pos + n + 15) & ~u64{15}) - from), 0);
        u8 ctr[16];
        std::memcpy(ctr, upper, 8);
        const u64 block = from >> 4;
        for (int k = 0; k < 8; ++k) {
            ctr[8 + k] = static_cast<u8>(block >> (56 - 8 * k));
        }
        Aes128CtrContext c;
        aes128CtrContextCreate(&c, key, ctr);
        aes128CtrCrypt(&c, ks.data(), ks.data(), ks.size());
        for (std::size_t k = 0; k < n; ++k) {
            data[k] ^= ks[(pos & 15) + k];
        }
    }

    struct Where {
        u64 virt, phys;
        u32 in_patch;
    };
    struct Counter {
        u64 at;
        u32 value;
    };
    std::vector<u8> buf;
    bool tables_read{};
    u64 patched_size{};
    std::vector<Where> where;
    std::vector<Counter> counters;
};

struct Nsp {
    File file;
    std::vector<std::unique_ptr<Nca>> ncas;
    Nca* program{};
    Nca* control{};
    std::string why; // Why no program could be opened.
    // Every game in it (a game card of a collection has several): its title, and the size of its largest program NCA.
    std::map<u64, u64> programs;
};

/// The files of an HFS0 (a game card's partitions), offsets from the dump's start (tools/nsp.py's hfs0).
bool Hfs0(File& f, u64 base, std::map<std::string, Pfs0Entry>& out) {
    u8 head[16];
    if (!f.ReadAt(base, head, 16) || std::memcmp(head, "HFS0", 4) != 0) {
        return false;
    }
    const u32 n = Rd32(head + 4), strsize = Rd32(head + 8);
    if (n > 4096 || strsize > (1u << 20)) {
        return false;
    }
    std::vector<u8> table(n * 0x40ull + strsize + 1, 0);
    if (!f.ReadAt(base + 16, table.data(), table.size() - 1)) {
        return false;
    }
    const u64 data = base + 16 + n * 0x40ull + strsize;
    for (u32 k = 0; k < n; ++k) {
        const u8* e = table.data() + k * 0x40;
        const u32 name = Rd32(e + 16);
        if (name >= strsize) {
            return false;
        }
        out[reinterpret_cast<const char*>(table.data() + n * 0x40 + name)] = {data + Rd64(e), Rd64(e + 8)};
    }
    return true;
}

bool IsPatch(const Nca& n) {
    for (const Section& s : n.sections) {
        if (s.patch) {
            return true;
        }
    }
    return false;
}

/// An NSP, or a game card's dump (XCI: its "secure" partition's NCAs, their keys in their own key area). `want`: which game,
/// when it holds more than one (0: the largest). A game card may carry the game's update too: its program then is the update's,
/// over the game's.
bool OpenNsp(const std::string& path, const Keys& keys, Nsp& nsp, std::string& error, u64 want = 0) {
    nsp.file.f = std::fopen(path.c_str(), "rb");
    if (!nsp.file.f) {
        error = "the file can't be opened";
        return false;
    }
    std::map<std::string, Pfs0Entry> files;
    u8 magic[4] = {};
    if (nsp.file.ReadAt(0x100, magic, 4) && std::memcmp(magic, "HEAD", 4) == 0) {
        u8 at[8];
        std::map<std::string, Pfs0Entry> parts;
        if (!nsp.file.ReadAt(0x130, at, 8) || !Hfs0(nsp.file, Rd64(at), parts) || !parts.count("secure") ||
            !Hfs0(nsp.file, parts["secure"].offset, files)) {
            error = "it isn't a game card's dump this reads (no \"secure\" partition)";
            return false;
        }
    } else if (!Pfs0([&](u64 at, void* to, std::size_t n) { return nsp.file.ReadAt(at, to, n); }, files)) {
        error = "it isn't an NSP file (no PFS0 header)";
        return false;
    }
    std::map<std::string, std::vector<u8>> title_keys;
    for (const auto& [name, e] : files) {
        if (name.size() > 4 && name.compare(name.size() - 4, 4, ".tik") == 0 && e.size >= 0x2C0 && e.size < 0x10000) {
            std::vector<u8> t(static_cast<std::size_t>(e.size));
            // (a ticket with an RSA-2048 signature, common: its title key block at 0x180, its rights id at 0x2A0)
            if (nsp.file.ReadAt(e.offset, t.data(), t.size()) && Rd32(t.data()) == 0x10004 && t[0x281] == 0) {
                title_keys[std::string{reinterpret_cast<const char*>(t.data() + 0x2A0), 16}].assign(t.begin() + 0x180, t.begin() + 0x190);
            }
        }
    }
    for (const auto& [name, e] : files) {
        const bool is_ncz = name.size() > 4 && name.compare(name.size() - 4, 4, ".ncz") == 0;
        if (name.size() <= 4 || (name.compare(name.size() - 4, 4, ".nca") != 0 && !is_ncz)) {
            continue;
        }
        auto nca = std::make_unique<Nca>(nsp.file, e.offset, e.size);
        if (is_ncz) {
            nca->ncz = std::make_unique<Ncz>(nsp.file, e.offset, e.size);
            if (!nca->ncz->Open()) {
                nsp.why = name + " isn't an NCZ this reads";
                continue;
            }
        }
        if (!nca->Open(keys, title_keys)) {
            nsp.why = nca->why;
            continue;
        }
        if (nca->content_type == 0) {
            u64& largest = nsp.programs[nca->program_id & ~0xFFFull];
            largest = std::max(largest, e.size);
        }
        nsp.ncas.push_back(std::move(nca));
    }
    // the game: the one asked for, else the largest
    u64 game = 0, most = 0;
    for (const auto& [t, size] : nsp.programs) {
        if (want ? t == (want & ~0xFFFull) : size > most) {
            game = t;
            most = size;
        }
    }
    Nca* base = nullptr;
    Nca* patch = nullptr;
    for (const auto& nca : nsp.ncas) {
        if ((nca->program_id & ~0xFFFull) != game) {
            continue;
        }
        if (nca->content_type == 0) {
            Nca*& which = IsPatch(*nca) ? patch : base;
            if (!which || nca->size > which->size) {
                which = nca.get();
            }
        } else if (nca->content_type == 2 && (!nsp.control || (nca->program_id & 0x800))) {
            nsp.control = nca.get(); // (an update's control data, when the card has it: its name and version are the newer)
        }
    }
    if (patch && base) {
        for (const Section& s : base->sections) {
            if (s.fs == 0 && s.has_data && !patch->under_section) {
                patch->under = base;
                patch->under_section = &s;
            }
        }
        nsp.program = patch;
    } else {
        nsp.program = base ? base : patch;
    }
    if (nsp.program && !nsp.program->has_key) {
        nsp.why = nsp.program->why;
    }
    if (!nsp.program) {
        error = "no program could be opened in it" + (nsp.why.empty() ? std::string{} : ": " + nsp.why);
        return false;
    }
    if (!nsp.program->has_key) {
        error = nsp.program->why;
        return false;
    }
    return true;
}

/// LZ4 (a block of it): out must be exactly as large as the block unpacks to.
bool Lz4(const u8* in, std::size_t n, u8* out, std::size_t size) {
    std::size_t i = 0, o = 0;
    while (i < n) {
        const u8 token = in[i++];
        std::size_t lit = token >> 4;
        if (lit == 15) {
            u8 b;
            do {
                if (i >= n) {
                    return false;
                }
                b = in[i++];
                lit += b;
            } while (b == 255);
        }
        if (i + lit > n || o + lit > size) {
            return false;
        }
        std::memcpy(out + o, in + i, lit);
        i += lit;
        o += lit;
        if (i >= n) {
            break; // (the last sequence has literals only)
        }
        if (i + 2 > n) {
            return false;
        }
        const std::size_t offset = in[i] | in[i + 1] << 8;
        i += 2;
        std::size_t len = token & 15;
        if (len == 15) {
            u8 b;
            do {
                if (i >= n) {
                    return false;
                }
                b = in[i++];
                len += b;
            } while (b == 255);
        }
        len += 4;
        if (offset == 0 || offset > o || o + len > size) {
            return false;
        }
        for (std::size_t k = 0; k < len; ++k, ++o) {
            out[o] = out[o - offset];
        }
    }
    return o == size;
}

/// The size of a RomFS section once written out: a compressed one's unpacked size, from its table of blocks.
u64 RomfsSize(Nca& nca, const Section& s) {
    if (!s.packed) {
        return s.data_size;
    }
    u8 head[16];
    return nca.Read(s, s.packed_off, head, sizeof head) ? Rd64(head + 8) : s.data_size;
}

/// The program NCA's RomFS section written out as a game reads it: as it is, or a compressed one unpacked.
bool WriteNspRomfs(Nca& nca, const Section& s, Out& out, std::string& error) {
    if (s.sparse || (nca.under_section && nca.under_section->sparse)) {
        error = "its RomFS is a sparse one, which this doesn't read";
        return false;
    }
    static std::vector<u8> block(16 << 20);
    if (!s.packed) {
        for (u64 at = 0; at < s.data_size; at += block.size()) {
            if (g_cancel) {
                error = "stopped";
                return false;
            }
            const std::size_t take = static_cast<std::size_t>(std::min<u64>(block.size(), s.data_size - at));
            if (!nca.Read(s, at, block.data(), take)) {
                error = "its RomFS can't be read" + (nca.why.empty() ? std::string{} : ": " + nca.why);
                return false;
            }
            if (!out.Write(block.data(), take)) {
                error = "romfs.bin couldn't be written (is the card full?)";
                return false;
            }
        }
        return true;
    }
    // compressed: a run of blocks, each kept as it was, as zeros or as LZ4; a table at the end says which, and where each goes
    std::vector<u8> t(static_cast<std::size_t>(s.packed_size));
    if (!nca.Read(s, s.packed_off, t.data(), t.size())) {
        error = "its RomFS's table of blocks can't be read";
        return false;
    }
    struct Entry {
        u64 virt, phys;
        u8 kind;
        u32 kept;
    };
    std::vector<Entry> entries;
    const u64 total = Rd64(t.data() + 8);
    const u32 buckets = Rd32(t.data() + 4);
    for (u32 k = 0; k < buckets; ++k) {
        const std::size_t at = 0x4000 * (k + 1);
        if (at + 0x10 > t.size()) {
            break;
        }
        const u32 count = Rd32(t.data() + at + 4);
        for (u32 e = 0; e < count; ++e) {
            const u8* p = t.data() + at + 0x10 + e * 0x18;
            if (p + 0x18 > t.data() + t.size()) {
                break;
            }
            entries.push_back({Rd64(p), Rd64(p + 8), p[16], Rd32(p + 20)});
        }
    }
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.virt < b.virt; });
    std::vector<u8> plain, packed;
    u64 written = 0;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (g_cancel) {
            error = "stopped";
            return false;
        }
        const Entry& e = entries[i];
        const u64 n = (i + 1 < entries.size() ? entries[i + 1].virt : total) - e.virt;
        if (e.virt != written || n > (1ull << 31)) {
            error = "its RomFS's table of blocks has a gap";
            return false;
        }
        plain.resize(static_cast<std::size_t>(n));
        bool ok = true;
        if (e.kind == 1) {
            std::fill(plain.begin(), plain.end(), 0);
        } else if (e.kind == 0) {
            ok = nca.Read(s, e.phys, plain.data(), plain.size());
        } else if (e.kind == 3) {
            packed.resize(e.kept);
            ok = nca.Read(s, e.phys, packed.data(), packed.size()) && Lz4(packed.data(), packed.size(), plain.data(), plain.size());
        } else {
            error = "a block of its RomFS is compressed in a way this doesn't know";
            return false;
        }
        if (!ok) {
            error = "a block of its RomFS can't be read";
            return false;
        }
        if (!out.Write(plain.data(), plain.size())) {
            error = "romfs.bin couldn't be written (is the card full?)";
            return false;
        }
        written += n;
    }
    return true;
}

/// A small RomFS image's root files: {name: bytes} (the control NCA's: control.nacp, icon_*.dat).
std::map<std::string, std::vector<u8>> RomfsRoot(const std::vector<u8>& image) {
    std::map<std::string, std::vector<u8>> out;
    if (image.size() < 0x50 || Rd64(image.data()) != 0x50) {
        return out;
    }
    const u64 table = Rd64(image.data() + 7 * 8), table_size = Rd64(image.data() + 8 * 8), data = Rd64(image.data() + 9 * 8);
    if (table + table_size > image.size()) {
        return out;
    }
    for (u64 at = 0; at + 0x20 <= table_size;) {
        const u8* e = image.data() + table + at;
        const u64 off = Rd64(e + 8), n = Rd64(e + 16);
        const u32 name = Rd32(e + 28);
        if (name > 0x300 || at + 0x20 + name > table_size) {
            break;
        }
        if (data + off + n <= image.size()) {
            out[std::string{reinterpret_cast<const char*>(e + 0x20), name}].assign(image.begin() + static_cast<long>(data + off),
                                                                                    image.begin() + static_cast<long>(data + off + n));
        }
        at += 0x20 + ((name + 3) & ~3u);
    }
    return out;
}

Facts ControlFacts(Nca* control, u64 title_id) {
    Facts facts;
    facts.title_id = title_id;
    if (!control || !control->has_key) {
        return facts;
    }
    for (const Section& s : control->sections) {
        if (s.fs != 0 || !s.has_data || s.data_size > (64u << 20)) {
            continue;
        }
        std::vector<u8> image(static_cast<std::size_t>(s.data_size));
        if (!control->Read(s, 0, image.data(), image.size())) {
            continue;
        }
        auto files = RomfsRoot(image);
        facts.nacp = files["control.nacp"];
        Nup::FromNacp(facts.nacp, facts.title, facts.publisher, facts.version);
        const auto en = files.find("icon_AmericanEnglish.dat");
        for (const auto& [name, bytes] : files) {
            if (name.rfind("icon_", 0) == 0 && bytes.size() > 2 && bytes[0] == 0xFF && bytes[1] == 0xD8 && facts.icon.empty()) {
                facts.icon = bytes;
            }
        }
        if (en != files.end() && en->second.size() > 2 && en->second[0] == 0xFF) {
            facts.icon = en->second;
        }
        break;
    }
    return facts;
}

void RunNsp(std::string path, std::string update_path, std::string keys_path, std::string into, u64 want) {
    std::string error;
    const std::string work = Parent(into) + "/." + into.substr(into.rfind('/') + 1) + ".unpacking";
    Keys keys;
    Nsp nsp, update;
    bool ok = LoadKeys(keys_path, keys);
    if (!ok) {
        error = "the console's keys can't be read: " + keys_path;
    }
    ok = ok && OpenNsp(path, keys, nsp, error, want);
    Nca* program = nsp.program;
    if (ok && !update_path.empty()) {
        // the game as its update leaves it: the update's program (an update brings all of it), and the game's RomFS with the
        // update's patch over it
        Stage("Reading the update");
        ok = OpenNsp(update_path, keys, update, error, program->program_id);
        if (!ok) {
            error = "its update: " + error;
        } else {
            // (over the game's own files: the game's program, not an update the dump already had)
            Nca* base = program->under ? program->under : program;
            for (const Section& s : base->sections) {
                if (s.fs == 0 && s.has_data && !update.program->under_section) {
                    update.program->under = base;
                    update.program->under_section = &s;
                }
            }
            program = update.program;
            if (update.control) {
                nsp.control = update.control;
            }
        }
    }
    const Section* exefs = nullptr;
    const Section* romfs = nullptr;
    std::map<std::string, Pfs0Entry> modules;
    if (ok) {
        for (const Section& s : program->sections) {
            if (s.fs == 1 && s.has_data && !exefs) {
                std::map<std::string, Pfs0Entry> inner;
                if (Pfs0([&](u64 at, void* to, std::size_t n) { return program->Read(s, at, static_cast<u8*>(to), n); }, inner) &&
                    inner.count("main")) {
                    exefs = &s;
                    modules = std::move(inner);
                }
            } else if (s.fs == 0 && s.has_data && !romfs) {
                romfs = &s;
            }
        }
        if (!exefs) {
            error = "its program has no code this can read";
            ok = false;
        } else if (romfs && romfs->patch && !program->under) {
            error = "this NSP is an update: put the game's own NSP on the card, and this one beside it";
            ok = false;
        }
    }
    if (ok) {
        u64 total = 0;
        for (const auto& [name, e] : modules) {
            total += e.size;
        }
        const u64 romfs_size = romfs ? RomfsSize(*program, *romfs) : 0; // (a compressed one: its size unpacked)
        total += romfs_size;
        {
            std::lock_guard lock{g_mutex};
            g_progress.total = total;
        }
        const u64 free = FreeSpace(Parent(into) + "/");
        if (free && free < total + (64ull << 20)) {
            error = "it needs " + std::to_string(total >> 20) + " MB on the card once unpacked (its files are compressed in the NSP), and " +
                    std::to_string(free >> 20) + " MB is free";
            ok = false;
        }
    }
    if (ok) {
        RemoveTree(work);
        ok = mkdir(work.c_str(), 0777) == 0 && mkdir((work + "/exefs").c_str(), 0777) == 0;
        if (!ok) {
            error = FolderNotMade(work);
        }
    }
    if (ok && romfs && !TakesSize(work, RomfsSize(*program, *romfs))) {
        error = "the game's files are one file of " + std::to_string(RomfsSize(*program, *romfs) >> 20) + " MB, and this card takes no file of 4 GB or "
                "more: it is FAT32. LayeredFS needs an exFAT card.";
        ok = false;
    }
    for (const auto& [name, e] : modules) {
        if (!ok) {
            break;
        }
        Stage("The game's program: " + name);
        std::vector<u8> bytes(static_cast<std::size_t>(e.size));
        Out out;
        ok = program->Read(*exefs, e.offset, bytes.data(), bytes.size()) && out.Open(work + "/exefs/" + name) &&
             out.Write(bytes.data(), bytes.size()) && out.Close();
        if (!ok) {
            error = "exefs/" + name + " couldn't be read or written";
        }
    }
    if (ok) {
        ok = WriteStubs(work + "/exefs");
        if (!ok) {
            error = "the game's program couldn't be written";
        }
    }
    if (ok && romfs) {
        Stage("The game's files");
        Out out;
        ok = out.Open(work + "/romfs.bin") && WriteNspRomfs(*program, *romfs, out, error) && out.Close();
        if (!ok && error.empty()) {
            error = "romfs.bin couldn't be written (is the card full?)";
        }
    }
    if (ok) {
        Stage("What the game is");
        ok = WriteInfo(work, ControlFacts(nsp.control, program->program_id), error);
    }
    if (ok) {
        RemoveTree(into);
        ok = rename(work.c_str(), into.c_str()) == 0;
        if (!ok) {
            error = "the game's folder couldn't be given its name";
        }
    }
    if (!ok) {
        RemoveTree(work);
    }
    std::lock_guard lock{g_mutex};
    g_progress.running = false;
    g_progress.finished = true;
    g_progress.done = g_done;
    g_progress.error = ok ? std::string{} : (g_cancel ? std::string{"stopped: nothing was kept, and the file is as it was"} : error);
    g_progress.folder = ok ? into : std::string{};
    g_progress.stage = ok ? "Done" : "Stopped";
}

bool Begin(std::string& error) {
    std::lock_guard lock{g_mutex};
    if (g_progress.running) {
        error = "a game is being unpacked already";
        return false;
    }
    if (g_thread.joinable()) {
        g_thread.join();
    }
    g_progress = Progress{};
    g_progress.running = true;
    g_progress.stage = "Reading the container";
    g_done = 0;
    g_cancel = false;
    return true;
}

} // namespace

bool StartNup(const std::vector<Nup::Part>& parts, const std::string& into, std::string& error) {
    if (!Begin(error)) {
        return false;
    }
    g_thread = std::thread{RunNup, parts, into};
    return true;
}

bool StartNsp(const std::string& nsp, const std::string& update, const std::string& keys, const std::string& into, std::uint64_t want,
              std::string& error) {
    if (!Begin(error)) {
        return false;
    }
    g_thread = std::thread{RunNsp, nsp, update, keys, into, want};
    return true;
}

bool Games(const std::string& path, const std::string& keys_path, std::vector<Title>& out, std::string& error) {
    Keys keys;
    if (!LoadKeys(keys_path, keys)) {
        error = "the console's keys can't be read: " + keys_path;
        return false;
    }
    Nsp nsp;
    if (!OpenNsp(path, keys, nsp, error)) {
        return false;
    }
    for (const auto& [title, size] : nsp.programs) {
        Nca* control = nullptr;
        for (const auto& nca : nsp.ncas) {
            if (nca->content_type == 2 && (nca->program_id & ~0xFFFull) == title && (!control || (nca->program_id & 0x800))) {
                control = nca.get();
            }
        }
        const Facts facts = ControlFacts(control, title);
        out.push_back({title, facts.title, size});
    }
    return true;
}

Progress Look() {
    std::lock_guard lock{g_mutex};
    Progress p = g_progress;
    p.done = g_done;
    return p;
}

void Cancel() {
    g_cancel = true;
}

void Clear() {
    std::lock_guard lock{g_mutex};
    if (!g_progress.running) {
        if (g_thread.joinable()) {
            g_thread.join();
        }
        g_progress = Progress{};
    }
}

std::uint64_t FreeSpace(const std::string& path) {
    struct statvfs st;
    if (statvfs(path.c_str(), &st) != 0) {
        return 0;
    }
    return static_cast<u64>(st.f_bavail) * st.f_frsize;
}

bool NupSize(const std::vector<Nup::Part>& parts, std::uint64_t& size, std::string& error) {
    Nup::Reader r{parts};
    NupToc toc;
    NupPlan plan;
    if (!PlanNup(r, toc, plan, error)) {
        return false;
    }
    size = plan.total;
    return true;
}

} // namespace Extract
