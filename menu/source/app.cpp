// SPDX-License-Identifier: GPL-2.0-or-later

#include "app.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include <sys/stat.h>

#include "covers.h"
#include "platform.h"
#include "transfer.h"

namespace Flow {

using namespace SwitchFrontend::Ui;

namespace {

constexpr int kRowH = 52;
constexpr int kRowGap = 8;
constexpr int kPickerRows = 8;
constexpr int kSettingsVisible = 7;
constexpr int kSavesVisible = 6;
constexpr int kLogVisible = 21;

// The rows of a game's options, of the settings.
enum SheetRow { kSheetLog, kSheetModsOn, kSheetMods, kSheetHooks, kSheetSaves, kSheetStart, kSheetDonor, kSheetSelf, kSheetWhole, kSheetAdvanced, kSheetViewLog };

// What the whole-RomFS option does, for the settings and a game's options.
constexpr const char* kWholeHelp =
    "Needs a fork of kaiHEN that has this; stock kaiHEN ignores it, and the game starts as with Off. On (the default): the game's "
    "romfs.bin is served as its whole RomFS, in place of the title's, instead of having its files laid over the title's one by "
    "one. A large game (one of many thousands of files) can then start with all of its files. A game whose files are a romfs/ "
    "folder can't use it.";

// The rows of the screen before a start through LayeredFS (the game's options for it alone) that the full options have not.
constexpr int kSheetAsk = 100, kSheetGo = 101;

// The red question before a title's save is enlarged.
constexpr const char* kEnlargeText =
    "IMPORTANT, READ THIS FIRST. The save of each user of the title the game runs in place of is made as large as the game asks "
    "(or, when its size isn't known, as large as most games fit in). This writes to the console's own save system and can't be "
    "undone: a save can't be made smaller again. If it goes wrong (the console turned off, the card taken out, an error), that "
    "title's save can be damaged or lost, and in the worst case the console's storage of saves. Each save is copied to the card "
    "first (/nx2/.donor-saves/<title>/before-enlarge/), and nothing more protects them. It was tried on a few saves only. Do you "
    "agree, at your own risk?";

// The red question before a 32-bit game starts in place of a title whose kind can't be read.
constexpr const char* kBitsSure =
    "This game is 32-bit, and whether the title it would run in place of is 32-bit too can't be read on this console. Most games "
    "are 64-bit: in place of one, the console closes the game with an error as it starts. Nothing is damaged by that, but the "
    "title's saves stay swapped and its place stays taken until ns2LOAD is opened again. If the screen stays black, open the "
    "title the homebrew menu runs over plainly first (A only), close it, then open it again holding R.";

/// All the files of a folder of the card, and of the folders in it, in bytes.
std::uint64_t TreeSize(const std::string& card_path, int depth = 0) {
    std::vector<std::string> files;
    const std::vector<std::string> folders = ListFolders(card_path, &files);
    std::uint64_t total = 0;
    for (const std::string& f : files) {
        struct stat st {};
        if (stat(OnCard(card_path + "/" + f).c_str(), &st) == 0) {
            total += static_cast<std::uint64_t>(st.st_size);
        }
    }
    if (depth < 8) {
        for (const std::string& d : folders) {
            total += TreeSize(card_path + "/" + d, depth + 1);
        }
    }
    return total;
}

// Where the console's keys are looked for, to unpack an NSP file (Lockpick_RCM writes them there).
constexpr const char* kKeys = "/switch/prod.keys";

/// The folder of a game's saves while it runs through LayeredFS (one folder per user in it): apart from the game loader's,
/// which keeps one save for all.
std::string LayeredSlotFolder(const Game& game, const std::string& slot) {
    if (game.Nx2Layered()) {
        // (nx2-layered's own folder: its slots, save-lfs and save-lfs-<N>, so that both tools go on from the same saves)
        return slot.empty() || slot == "default" ? game.path + "/save-lfs" : game.path + "/save-lfs-" + slot;
    }
    return slot.empty() || slot == "default" ? game.Folder() + "/lfs-save" : game.Folder() + "/lfs-saves/" + slot;
}

/// The same game's NUP file, listed with its folder, or null.
const Game* NupDup(const Game& game) {
    for (const Game& d : game.dups) {
        if (d.form == Game::Form::Nup) {
            return &d;
        }
    }
    return nullptr;
}

std::string OneLine(std::string s) {
    for (char& ch : s) {
        if (ch == '\n') {
            ch = ' ';
        }
    }
    return s;
}

// The folder of a mod set, as the loader picks it: mods/ for none, modsets/<name>/ for one.
static std::string folder_of_set(const Game& game, const std::string& set) {
    return game.Folder() + (set.empty() ? "/mods" : "/modsets/" + set);
}

enum AdvancedRow { kAdvancedMemory, kAdvancedRoom };
enum SettingRow { kSetFolder, kSetStart, kSetWhole, kSetShelf, kSetCovers, kSetCases, kSetTheme, kSetDownload, kSetTransfer, kSetCap, kSetRescan, kSetDups };

// What the two advanced numbers may be (docs/layout.md), and the steps the pad takes.
constexpr int kMemoryLow = 2048, kMemoryHigh = 12288, kMemoryStep = 128, kMemoryConsole = 8992;
constexpr int kRoomLow = 128, kRoomHigh = 2048, kRoomStep = 64, kRoomDefault = 1024;

// The paces the receiver can be held to, KB a second (0: none). Any other number can be
// written in menu.cfg by hand.
constexpr int kCapChoices[] = {0, 512, 1024, 2048, 3072, 4096, 6144, 8192, 12288, 16384, 24576, 32768, 49152};

std::string LowerCase(std::string s) {
    for (char& ch : s) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return s;
}

std::string Value(const Settings& cfg, const char* key) {
    const auto it = cfg.find(key);
    return it == cfg.end() ? std::string{} : it->second;
}

int Number(const std::string& text, int fallback) {
    if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos || text.size() > 7) {
        return fallback;
    }
    return std::atoi(text.c_str());
}

/// A number one step on, between two ends, with "automatic" (empty) beyond both of them.
std::string Step(const std::string& now, int dir, int lowest, int highest, int step) {
    if (now.empty()) {
        return std::to_string(dir > 0 ? lowest : highest);
    }
    const int v = std::clamp(Number(now, lowest), lowest, highest);
    if (dir > 0) {
        return v >= highest ? std::string{} : std::to_string(std::min(highest, lowest + ((v - lowest) / step + 1) * step));
    }
    return v <= lowest ? std::string{} : std::to_string(std::max(lowest, lowest + ((v - lowest + step - 1) / step - 1) * step));
}

std::string CapText(int kbps) {
    if (kbps <= 0) {
        return "No limit";
    }
    if (kbps % 1024 == 0) {
        return std::to_string(kbps / 1024) + " MB/s";
    }
    if (kbps == 512) {
        return "0.5 MB/s";
    }
    return std::to_string(kbps) + " KB/s";
}

std::string Megabytes(double bytes) {
    char text[32];
    std::snprintf(text, sizeof text, "%.1f MB", bytes / 1048576.0);
    return text;
}

std::string Count(std::size_t n, const char* one, const char* many) {
    return std::to_string(n) + " " + (n == 1 ? one : many);
}

void Dim(Canvas& c) {
    c.FillRect(0, 0, c.Width(), c.Height(), g_theme_light ? MakeColor(0xF2, 0xF2, 0xF2, 0xC8) : MakeColor(0x10, 0x11, 0x13, 0xC8));
}

/// Wraps pre-sanitized log lines to `max_w`, preserving blank lines and hard-breaking
/// space-free tokens (paths, hex dumps, separator rules) on UTF-8 codepoint boundaries.
std::vector<std::string> WrapLogLines(Font& font, const std::vector<std::string>& raw_lines, int size, int max_w) {
    std::vector<std::string> out;
    out.reserve(raw_lines.size());
    for (const std::string& raw : raw_lines) {
        if (raw.empty()) {
            out.emplace_back();
            continue;
        }
        if (font.Measure(raw, size) <= max_w) {
            out.push_back(raw);
            continue;
        }
        std::size_t pos = 0;
        while (pos < raw.size()) {
            std::size_t end = pos;
            std::size_t last_space = std::string::npos;
            while (end < raw.size()) {
                std::size_t next = end + 1;
                while (next < raw.size() && (static_cast<unsigned char>(raw[next]) & 0xC0) == 0x80) {
                    ++next;
                }
                if (font.Measure(std::string_view(raw).substr(pos, next - pos), size) > max_w) {
                    break;
                }
                if (raw[end] == ' ') {
                    last_space = end;
                }
                end = next;
            }
            if (end == pos) {
                // Ensure forward progress even if a single glyph exceeds max_w.
                end = pos + 1;
                while (end < raw.size() && (static_cast<unsigned char>(raw[end]) & 0xC0) == 0x80) {
                    ++end;
                }
            } else if (end < raw.size() && last_space != std::string::npos && last_space > pos) {
                end = last_space;
            }
            out.push_back(raw.substr(pos, end - pos));
            pos = end;
            if (pos < raw.size() && raw[pos] == ' ') {
                ++pos;
            }
        }
    }
    return out;
}

std::vector<Nup::Part> NupPartsOf(const Game& game) {
    std::vector<Nup::Part> out;
    out.reserve(game.parts.size());
    for (const Game::Part& part : game.parts) {
        out.push_back({OnCard(part.path), part.size});
    }
    return out;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Settings and the library

void App::Start() {
    font.InitLibrary();
    host = Platform::QueryHost();
    lfs = Platform::LayeredFs();
    // (a game an earlier start put in a title's place, and its saves, put back before anything else: whatever kaiHEN is now)
    if (std::string said; !Platform::PutBackLayered(said)) {
        PutQuestion(Ask::Told, "Not everything could be put back", said, "OK", "Back", true);
    }
    LoadSettings();
    ApplyTheme(light);
    g_shelf_cases = cases;
    Covers::EnsureFolders();
    if (games_folder == kDefaultGames) {
        MakeFolders(kDefaultGames); // (so that there is somewhere to put the first game)
    }
    Rescan();
}

void App::LoadSettings() {
    const Settings cfg = ReadSettings(kMenuCfg);
    if (const std::string v = Value(cfg, "games"); !v.empty()) {
        games_folder = v;
        while (games_folder.size() > 1 && games_folder.back() == '/') {
            games_folder.pop_back();
        }
    }
    const std::string name = Value(cfg, "style");
    style = static_cast<int>(ShelfStyle::Showroom); // (how the games stand when menu.cfg doesn't say)
    for (int k = 0; k < static_cast<int>(ShelfStyle::Count); ++k) {
        if (name == ShelfStyleName(static_cast<ShelfStyle>(k))) {
            style = k;
        }
    }
    start_layered = Value(cfg, "start") == "layered";  // (ns2LOAD: the game loader unless set so; a NUP is never unpacked unasked)
    whole_romfs = Value(cfg, "whole") != "off";
    covers_shown = Value(cfg, "covers") != "hidden";
    cases = Value(cfg, "cases") != "off";
    light = Value(cfg, "theme") == "light";
    transfer_kbps = Number(Value(cfg, "transfer_kbps"), 0);
    transfer_block_kb = Number(Value(cfg, "transfer_block_kb"), 1024);
    transfer_queue = Number(Value(cfg, "transfer_queue"), 8);
    transfer_rcvbuf_kb = Number(Value(cfg, "transfer_rcvbuf_kb"), 256);
    // (written by hand, to try a file in parts on a card that takes it whole: the menu never sets it)
    transfer_split_mb = Number(Value(cfg, "split"), 0);
}

void App::SaveSettings() {
    Settings cfg = ReadSettings(kMenuCfg); // (a key this version doesn't know is kept)
    cfg["games"] = games_folder;
    cfg["start"] = start_layered ? "layered" : "loader";
    cfg["whole"] = whole_romfs ? "on" : "off";
    cfg["style"] = ShelfStyleName(static_cast<ShelfStyle>(style));
    cfg["covers"] = covers_shown ? "shown" : "hidden";
    cfg["cases"] = cases ? "on" : "off";
    cfg["theme"] = light ? "light" : "dark";
    // The receiver's four numbers are always written, so that whoever opens the file finds them.
    cfg["transfer_kbps"] = std::to_string(transfer_kbps);
    cfg["transfer_block_kb"] = std::to_string(transfer_block_kb);
    cfg["transfer_queue"] = std::to_string(transfer_queue);
    cfg["transfer_rcvbuf_kb"] = std::to_string(transfer_rcvbuf_kb);
    if (!WriteSettings(kMenuCfg, cfg)) {
        Notice("The settings couldn't be written to the card", true);
    }
    settings_changed = false;
}

void App::Finish() {
    if (settings_changed) {
        SaveSettings();
    }
}

void App::Rescan() {
    const std::string keep = Selected() ? Selected()->path : std::string{};
    games = ScanGames(games_folder);
    for (Game& game : games) {
        if (!game.id.empty()) {
            game.slot = Value(ReadSettings(game.Folder() + "/game.cfg"), "save");
        }
    }
    Covers::Reset();
    made.clear();
    selected = 0;
    for (std::size_t k = 0; k < games.size(); ++k) {
        if (games[k].path == keep) {
            selected = static_cast<int>(k);
        }
    }
    position = static_cast<float>(selected);
    flipped = false;
    flip = 0.0f;
}

void App::Notice(std::string text, bool error) {
    notice = std::move(text);
    notice_error = error;
    notice_left = 5.0f;
}

Game* App::Selected() {
    return selected >= 0 && selected < static_cast<int>(games.size()) ? &games[selected] : nullptr;
}

float App::FramePause() const {
    if (mode == Mode::Transfer) {
        return Transfer::Look().busy ? 0.08f : 0.02f;
    }
    if (mode == Mode::Unpack) {
        return 0.1f; // (the thread that unpacks has the processor)
    }
    return 0.0f;
}

// ---------------------------------------------------------------------------------------------
// What was pressed

Request App::Update(const Input& in, float dt) {
    time += dt;
    const float ease = std::min(1.0f, dt * 11.0f);
    position += (static_cast<float>(selected) - position) * ease;
    flip += ((flipped ? 1.0f : 0.0f) - flip) * std::min(1.0f, dt * 9.0f);
    if (notice_left > 0.0f) {
        notice_left -= dt;
    }
    if (Covers::TakeChanged()) {
        Covers::Reset();
        Notice(Covers::Status());
    }
    if (!copy_to.empty()) {
        FinishCopy(); // (the frame that says "copying" has been shown)
        return {};
    }
    if (health_pending) {
        FinishHealthCheck(); // (the frame that says "checking" has been shown)
        return {};
    }
    if (layered_pending) {
        DoLayeredStart(); // (the frame that says "putting it in place" has been shown)
        return {};
    }
    if (mode == Mode::Unpack && ask == Ask::None) {
        UpdateUnpack(in);
        return {};
    }
    if (ask != Ask::None) {
        if (mode == Mode::Unpack) {
            const Extract::Progress p = Extract::Look();
            if (p.finished) { // (it ended while the question was up)
                ask = Ask::None;
                FinishUnpack(p);
                return {};
            }
        }
        return UpdateAsk(in);
    }
    switch (mode) {
    case Mode::Shelf:
        return UpdateShelf(in);
    case Mode::Sheet:
        UpdateSheet(in);
        break;
    case Mode::Advanced:
        UpdateAdvanced(in);
        break;
    case Mode::Saves:
        UpdateSaves(in);
        break;
    case Mode::Settings:
        UpdateSettings(in);
        break;
    case Mode::Picker:
        UpdatePicker(in);
        break;
    case Mode::Transfer:
        UpdateTransfer(in, dt);
        break;
    case Mode::LogViewer:
        UpdateLogViewer(in);
        break;
    case Mode::Health:
        UpdateHealth(in);
        break;
    case Mode::Unpack:
        break;
    case Mode::PickGame:
        UpdatePickGame(in);
        break;
    case Mode::Dups:
        UpdateDups(in);
        break;
    }
    return {};
}

Request App::BuildLaunchRequest(const Game& game) const {
    // The room the loader keeps is the one setting it must be told as an argument: it
    // needs it before it can read a file.
    std::string room;
    if (!game.id.empty()) {
        const int mb = Number(Value(ReadSettings(game.Folder() + "/game.cfg"), "room"), 0);
        if (mb >= kRoomLow && mb <= kRoomHigh) {
            room = std::to_string(mb);
        }
    }
    return {Request::Kind::Launch, game.path, room};
}

Request App::UpdateShelf(const Input& in) {
    if (in.plus) {
        Finish();
        return {Request::Kind::Exit, {}, {}};
    }
    if (in.minus) {
        mode = Mode::Settings;
        settings_cursor = 0;
        return {};
    }
    if (in.zl) {
        OpenTransfer();
        return {};
    }
    const int count = static_cast<int>(games.size());
    if (count == 0) {
        return {};
    }
    if (in.left && selected > 0) {
        --selected;
        flipped = false;
    }
    if (in.right && selected < count - 1) {
        ++selected;
        flipped = false;
    }
    if (in.l || in.r) {
        const int n = static_cast<int>(ShelfStyle::Count);
        style = (style + (in.r ? 1 : n - 1)) % n;
        settings_changed = true;
        Notice(std::string{"Shelf: "} + ShelfStyleName(static_cast<ShelfStyle>(style)));
    }
    if (in.x) {
        flipped = !flipped;
    }
    if (in.y) {
        OpenSheet();
    }
    if (in.zr) {
        // the screen before a start through LayeredFS, also when it was set not to be shown again
        const Game& game = games[selected];
        if (!lfs.usable || !StartsLayered(game)) {
            Notice(lfs.usable ? "This game starts with the game loader: its start settings are in its options (Y)"
                              : "This kaiHEN has no LayeredFS: " + lfs.why,
                   !lfs.usable);
        } else {
            OpenPrestart();
        }
        return {};
    }
    if (in.a) {
        return StartGame(games[selected]);
    }
    return {};
}

// ---------------------------------------------------------------------------------------------
// Starting a game

bool App::StartsLayered(const Game& game) const {
    if (game.form != Game::Form::Nup && !NupDup(game)) {
        return true;
    }
    const std::string said = game.id.empty() ? std::string{} : Value(ReadSettings(game.Folder() + "/game.cfg"), "start");
    return said.empty() ? start_layered : said == "layered";
}

// A game ns2LOAD has no folder for yet, that nx2-flow has (sdmc:/nx2-flow/<id>: its game.cfg, saved data, mods, logs): the
// folder is copied, never moved, so the same settings and saves are where ns2LOAD looks. Not done once ns2LOAD's folder is there.
static std::string Capital(std::string text) {
    if (!text.empty() && text[0] >= 'a' && text[0] <= 'z') {
        text[0] = static_cast<char>(text[0] - 'a' + 'A');
    }
    return text;
}

static bool TakeFromNx2Flow(const Game& game, std::string& said) {
    if (game.id.empty() || Exists(game.Folder())) {
        return false;
    }
    const std::string theirs = "/nx2-flow/" + game.id;
    if (!Exists(theirs)) {
        return false;
    }
    std::string error;
    if (!CopyFolder(theirs, game.Folder(), error)) {
        said = "nx2-flow's folder of this game couldn't be copied: " + error;
        return true;
    }
    said = "This game's settings and saved data were copied from nx2-flow's folder";
    return true;
}

Request App::StartGame(Game& game) {
    if (std::string said; TakeFromNx2Flow(game, said)) {
        Notice(said, said.find("couldn't") != std::string::npos);
    }
    if (!game.error.empty()) {
        Notice("This can't be started: " + game.error, true);
        return {};
    }
    if (game.form == Game::Form::Folder) {
        // a game folder with its NUP file still here: the game loader runs the NUP where LayeredFS isn't to be used
        if (const Game* nup = NupDup(game); nup && (!StartsLayered(game) || !lfs.usable)) {
            Game copy = *nup;
            return StartGame(copy);
        }
        // the same game's file besides the folder: deleted to keep room, if the user says so (asked until it is kept)
        if (lfs.usable && !game.dups.empty() && Value(ReadSettings(game.Folder() + "/game.cfg"), "keep_file") != "on") {
            std::uint64_t size = 0;
            std::string names;
            for (const Game& d : game.dups) {
                size += d.size;
                names += (names.empty() ? "" : ", ") + d.path + (d.update.empty() ? "" : " (and " + d.update + ")");
            }
            PutQuestion(Ask::DeleteDups, "This game is on the card twice",
                        "Its files for LayeredFS are in " + game.path + "/, and the same game is also here as " + names + " (" + HumanSize(size) +
                            "), which LayeredFS doesn't need. Delete that file to keep room? Its saves and settings stay.",
                        "Delete it and start", "Back");
            ask_x = "Keep it and start";
            return {};
        }
    }
    if (StartsLayered(game)) {
        if (!lfs.usable) {
            if (game.form != Game::Form::Nup) {
                PutQuestion(Ask::Told, "This kaiHEN can't start it",
                            "This game starts through kaiHEN's LayeredFS only, which needs kaiHEN 20261128.1 or later. " + lfs.why, "OK", "Back",
                            true);
                return {};
            }
            Notice("This kaiHEN has no LayeredFS: started with the game loader");
        } else if (game.form == Game::Form::Folder) {
            Launch(game);
            return {};
        } else {
            AskUnpack(game);
            return {};
        }
    }
    // the game loader, as before
    if (!Exists(kGameNro)) {
        Notice(std::string{"The game loader isn't on the card: "} + kGameNro, true);
        return {};
    }
    const Nup::HealthReport report = Nup::CheckHealth(NupPartsOf(game));
    Request req = BuildLaunchRequest(game);
    // (Asked only for a file that looks broken. What the check merely warns of, a large packed file or parts of
    // unequal sizes, the loader reads as any other: those are said on the "Check file" screen, not at every start.)
    if (report.status != Nup::HealthStatus::Error) {
        Finish();
        return req;
    }
    pending_launch = std::move(req);
    const std::string title = report.status == Nup::HealthStatus::Error ? "This NUP file looks incomplete" : report.summary;
    std::string body = !report.issues.empty() ? report.issues.front() : report.summary;
    if (!report.advice.empty()) {
        body += " " + report.advice;
    }
    PutQuestion(Ask::LaunchWarning, title, body, "Launch anyway", "Back", true);
    return {};
}

Platform::LayeredStart App::LayeredFor(const Game& game) const {
    const Settings cfg = ReadSettings(game.Folder() + "/game.cfg");
    Platform::LayeredStart s;
    s.home = OnCard(game.path);
    s.data = OnCard(game.Folder());
    s.saves = OnCard(LayeredSlotFolder(game, Value(cfg, "save")));
    if (Value(cfg, "mods") != "off") {
        const std::string set = Value(cfg, "modset");
        s.mods = OnCard(game.Folder() + (set.empty() ? "/mods" : "/modsets/" + set));
    }
    s.name = game.title;
    s.title = game.title_id;
    s.kind = game.kind ? game.kind : 1;
    s.aspace = game.aspace;
    s.save = game.save_size;
    s.journal = game.journal_size;
    const std::string donor = Value(cfg, "donor");
    s.mode = donor == "current" ? 1 : donor == "random" ? 2 : donor.size() == 16 ? 3 : 0;
    s.chosen = s.mode == 3 ? std::strtoull(donor.c_str(), nullptr, 16) : 0;
    s.self = Value(cfg, "self") != "off";
    const std::string whole = Value(cfg, "whole");
    s.whole = whole.empty() ? whole_romfs : whole == "on";
    // (in place of itself: the console's saves, unless a slot was chosen for that; game.cfg's selfsave, the slot's name)
    if (const std::string self_save = Value(cfg, "selfsave"); !self_save.empty()) {
        s.self_saves = OnCard(LayeredSlotFolder(game, self_save));
    }
    s.card_save = CardSave(game);
    s.ngc = Value(cfg, "ngc") != "off";
    return s;
}

std::uint64_t App::CardSave(const Game& game) const {
    std::uint64_t most = 0;
    std::vector<std::string> slots{"default"};
    const std::vector<std::string> more = SlotNames(game);
    slots.insert(slots.end(), more.begin(), more.end());
    for (const std::string& slot : slots) {
        const std::string folder = LayeredSlotFolder(game, slot);
        for (const std::string& user : ListFolders(folder)) {
            if (user.size() == 32) { // (a user's folder)
                most = std::max(most, TreeSize(folder + "/" + user));
            }
        }
    }
    if (!game.Nx2Layered()) {
        // (the game loader's saves of it, one for all users: the same game's files)
        std::vector<std::string> loader{"default"};
        const std::vector<std::string> named = SaveSlots(game);
        loader.insert(loader.end(), named.begin(), named.end());
        for (const std::string& slot : loader) {
            most = std::max(most, TreeSize(SlotFolder(game, slot)));
        }
    }
    return most;
}

void App::Launch(Game& game) {
    const bool shown = Value(ReadSettings(game.Folder() + "/game.cfg"), "prestart") != "off";
    if (shown && !prestart_passed) {
        OpenPrestart();
        return;
    }
    layered_start = LayeredFor(game);
    // (passed the screen: what it said of the title's save was seen, and Start pressed all the same)
    layered_start.warned = prestart_passed && preview.small != 0;
    layered_start.svc_ok = prestart_passed && !preview.services.empty();
    prestart_passed = false;
    layered_pending = true;
    busy = "Putting the game in place...";
}

void App::OpenPrestart() {
    OpenSheet();
    sheet_layered = true;
    sheet_cursor = 0;
    RefreshPreview();
    // (the focus on Start, as nx2-layered's screen has it)
    const int n = static_cast<int>(SheetRows().size());
    sheet_cursor = n > 0 ? n - 1 : 0;
}

void App::RefreshPreview() {
    preview = {};
    if (const Game* game = Selected(); game && lfs.usable) {
        preview = Platform::PreviewLayered(LayeredFor(*game));
    }
}

void App::PrestartStart() {
    Game* game = Selected();
    if (!game) {
        return;
    }
    mode = Mode::Shelf;
    sheet_layered = false;
    if (preview.ok && preview.bits_unknown && game->form == Game::Form::Folder) {
        // (a 32-bit game over a title whose kind can't be read: said on the screen in yellow, now the red question, as
        // nx2-layered asks it)
        layered_start = LayeredFor(*game);
        layered_start.warned = preview.small != 0;
        layered_start.svc_ok = !preview.services.empty();
        PutQuestion(Ask::BitsSure, "Start it anyway? It will most likely fail", kBitsSure, "", "No, choose another title", true);
        ask_x = "Yes, start it all the same";
        return;
    }
    prestart_passed = true;
    StartGame(*game);
    prestart_passed = false; // (used, or not needed: a file to unpack first, a question)
}

void App::DoLayeredStart() {
    layered_pending = false;
    std::string said;
    if (enlarge_pending) {
        enlarge_pending = false;
        const bool ok = Platform::EnlargeSave(said);
        busy.clear();
        const bool on_screen = mode == Mode::Sheet && sheet_layered;
        if (on_screen) {
            RefreshPreview(); // (the screen before the start: what it says of the save, again)
        }
        PutQuestion(Ask::Told, ok ? "The title's save was enlarged" : "Not every save could be enlarged",
                    said + (ok ? (on_screen ? " + starts the game." : " A on the game starts it.") : ""), "OK", "Back", !ok);
        return;
    }
    const int rc = Platform::StartLayered(layered_start, said);
    busy.clear();
    if (rc == 0) {
        Finish();
        Platform::EndNow();
    }
    if (rc == 3) {
        // (nx2-layered's two questions: this note, then, if it goes on, the red one)
        PutQuestion(Ask::Bits, "Is that title a 32-bit game?", said + " Start it all the same?", "Start it all the same", "Back", true);
        ask_x = "Load settings";
        return;
    }
    if (rc == 4) {
        PutQuestion(Ask::Services, "The title doesn't allow some services", said + " Start it all the same?", "Start it all the same",
                    "Back", true);
        ask_x = "Load settings";
        return;
    }
    if (rc == 2) {
        PutQuestion(Ask::SmallSave, "The title's save is smaller", said + " Start it all the same?", "Start it", "Back", true);
        ask_x = "Enlarge its save";
    } else if (rc == 1) {
        PutQuestion(Ask::CardOut, "Start it from HOME", OneLine(said), "OK", "Back", false);
        ask_x = "Load settings";
    } else {
        PutQuestion(Ask::Told, "The game wasn't started", said, "OK", "Back", true);
    }
}

void App::AskUnpack(const Game& game) {
    const bool nsp = game.form == Game::Form::Nsp;
    if (nsp && !Exists(kKeys)) {
        PutQuestion(Ask::Told, "The console's keys are needed",
                    std::string{"An NSP file is opened with your console's own keys. Put them on the card as "} + kKeys +
                        " (Lockpick_RCM writes that file), and open this again. They are read on the console only.",
                    "OK", "Back", true);
        return;
    }
    std::uint64_t size = 0;
    std::string error;
    const bool card = game.file.size() > 4 && (LowerCase(game.file.substr(game.file.size() - 4)) == ".xci" ||
                                               LowerCase(game.file.substr(game.file.size() - 4)) == ".xcz");
    if (card && (unpacking.path != game.path || unpack_want == 0)) {
        // a game card's dump: which games it holds (a collection's has several), read with the keys
        std::vector<Extract::Title> found;
        if (!Extract::Games(OnCard(game.path), OnCard(kKeys), found, error)) {
            PutQuestion(Ask::Told, "This dump can't be read", "It " + error + ".", "OK", "Back", true);
            return;
        }
        unpacking = game;
        unpack_games = static_cast<int>(found.size());
        unpack_want = found.size() == 1 ? found[0].title : 0;
        if (found.size() > 1) {
            pick_games = std::move(found);
            pick_cursor = 0;
            mode = Mode::PickGame;
            return;
        }
        if (!found.empty() && !found[0].name.empty()) {
            unpacking.title = found[0].name;
        }
    } else if (!card) {
        unpack_want = 0;
        unpack_games = 1;
    }
    if (nsp) {
        size = game.size; // (about the game folder's size: an NSP's program and files; one compressed in it is checked as it is unpacked)
    } else if (!Extract::NupSize(NupPartsOf(game), size, error)) {
        Notice("This NUP file can't be unpacked: " + error, true);
        return;
    }
    const std::uint64_t free = Extract::FreeSpace(OnCard("/"));
    if (free && free < size + (64ull << 20)) {
        PutQuestion(Ask::Told, "Not enough room on the card",
                    "Unpacking this game needs " + HumanSize(size) + " on the card, and " + HumanSize(free) +
                        " is free. The file is deleted only after it is unpacked, so the room is needed besides it.",
                    "OK", "Back", true);
        return;
    }
    if (!card) {
        unpacking = game;
    }
    const std::string what = card ? (unpack_games > 1 ? "game card's dump (it holds other games: it is kept)" : "game card's dump")
                             : nsp ? (game.update.empty() ? "NSP file" : "NSP file and its update's")
                                   : "NUP file";
    PutQuestion(Ask::Unpack, "Unpack it for LayeredFS?",
                "Started through kaiHEN's LayeredFS, a game runs as on its own console, in place of a title installed on it. For that, "
                "this game is unpacked once into a folder of its own: " + HumanSize(size) + ", a few minutes. When it is whole, the " +
                    what + " is deleted, to keep room" + (nsp ? "" : ", and with it the game's added content") +
                    ". Not unpacked, it starts with the game loader: its options (Y) can say so.",
                "Unpack", "Back");
}

void App::BeginUnpack() {
    std::string name = FolderNameFor(unpacking.title, unpacking.id.empty() ? std::string{"game"} : unpacking.id);
    std::string into = games_folder + "/" + name;
    if (Exists(into)) {
        into += " [" + (unpacking.id.empty() ? std::to_string(static_cast<long long>(time * 1000)) : unpacking.id) + "]";
    }
    unpack_into = into;
    std::string error;
    const bool ok = unpacking.form == Game::Form::Nsp
                        ? Extract::StartNsp(OnCard(unpacking.path), unpacking.update.empty() ? std::string{} : OnCard(unpacking.update),
                                            OnCard(kKeys), OnCard(into), unpack_want, error)
                        : Extract::StartNup(NupPartsOf(unpacking), OnCard(into), error);
    if (!ok) {
        Notice("It can't be unpacked: " + error, true);
        return;
    }
    Platform::KeepAwake(true);
    unpack_since = time;
    mode = Mode::Unpack;
}

void App::UpdateUnpack(const Input& in) {
    const Extract::Progress p = Extract::Look();
    if (p.finished) {
        FinishUnpack(p);
        return;
    }
    if (in.b) {
        PutQuestion(Ask::StopUnpack, "Stop unpacking?", "What is unpacked so far is deleted, and the file stays as it is.", "Stop", "Go on", true);
    }
}

void App::FinishUnpack(const Extract::Progress& p) {
    Platform::KeepAwake(false);
    Extract::Clear();
    mode = Mode::Shelf;
    if (!p.error.empty()) {
        PutQuestion(Ask::Told, "The game wasn't unpacked", Capital(p.error) + ".", "OK", "Back", true);
        Rescan();
        return;
    }
    // the container, deleted now that the folder is whole (an NSP's update with it); a game card's dump of several games is kept
    const bool keep = unpack_games > 1;
    bool removed = keep || RemoveGame(unpacking);
    if (!keep && !unpacking.update.empty()) {
        removed = std::remove(OnCard(unpacking.update).c_str()) == 0 && removed;
    }
    unpack_want = 0;
    unpack_games = 1;
    std::remove(OnCard(std::string{kCache} + "/library.txt").c_str());
    const std::string made = unpack_into;
    Rescan();
    for (std::size_t k = 0; k < games.size(); ++k) {
        if (games[k].path == made) {
            selected = static_cast<int>(k);
            position = static_cast<float>(selected);
        }
    }
    Notice(removed ? "Unpacked. A starts it through LayeredFS." : "Unpacked; the file couldn't all be deleted: delete it by hand.", !removed);
}

void App::UpdatePickGame(const Input& in) {
    const int n = static_cast<int>(pick_games.size());
    if (in.b) {
        mode = Mode::Shelf;
        unpack_want = 0;
        return;
    }
    if (in.up && pick_cursor > 0) {
        --pick_cursor;
    }
    if (in.down && pick_cursor < n - 1) {
        ++pick_cursor;
    }
    if (in.a && pick_cursor < n) {
        const Extract::Title& t = pick_games[pick_cursor];
        unpack_want = t.title;
        Game game = unpacking;
        if (!t.name.empty()) {
            unpacking.title = t.name;
        }
        mode = Mode::Shelf;
        AskUnpack(game);
    }
}

void App::DrawPickGame(Canvas& c) {
    Dim(c);
    const int W = c.Width();
    const int w = 860, x = (W - w) / 2, y = 60, h = 560;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    DrawGameHead(c, x, y, w, unpacking, "Which game of this card?");
    std::vector<Row> rows;
    for (const Extract::Title& t : pick_games) {
        char id[20];
        std::snprintf(id, sizeof id, "%016llx", static_cast<unsigned long long>(t.title));
        rows.push_back({t.name.empty() ? id : t.name, HumanSize(t.size), std::string{"Title "} + id});
    }
    DrawRows(c, x + 28, y + 96 + 12, w - 56, rows, pick_cursor, 7);
    DrawHints(c, {{"A", "Unpack this one"}, {"B", "Back"}});
}

// ---------------------------------------------------------------------------------------------
// Duplicates: the files of games that are unpacked already

void App::OpenDups() {
    dup_list.clear();
    for (const Game& g : games) {
        for (const Game& d : g.dups) {
            dup_list.push_back({d, g.path, false});
        }
    }
    dup_cursor = 0;
    mode = Mode::Dups;
}

void App::UpdateDups(const Input& in) {
    const int n = static_cast<int>(dup_list.size());
    if (in.b) {
        mode = Mode::Settings;
        return;
    }
    if (in.up && dup_cursor > 0) {
        --dup_cursor;
    }
    if (in.down && dup_cursor < n - 1) {
        ++dup_cursor;
    }
    if (in.a && dup_cursor < n) {
        dup_list[dup_cursor].marked = !dup_list[dup_cursor].marked;
    }
    if (in.y && n) {
        const bool all = std::all_of(dup_list.begin(), dup_list.end(), [](const Dup& d) { return d.marked; });
        for (Dup& d : dup_list) {
            d.marked = !all;
        }
    }
    if (in.x) {
        std::size_t count = 0;
        std::uint64_t size = 0;
        for (const Dup& d : dup_list) {
            if (d.marked) {
                ++count;
                size += d.file.size;
            }
        }
        if (!count) {
            Notice("Nothing is marked: A marks a file, Y marks them all", true);
            return;
        }
        PutQuestion(Ask::DeleteMarked, "Delete " + Count(count, "file", "files") + "?",
                    "The " + Count(count, "marked file", "marked files") + " (" + HumanSize(size) +
                        ") are deleted from the card. Their games stay, unpacked for LayeredFS, with their saves and settings; without "
                        "the NUP file a game can't start with the game loader any more.",
                    "Delete them", "Back", true);
    }
}

void App::DeleteMarked() {
    int done = 0, failed = 0;
    for (const Dup& d : dup_list) {
        if (!d.marked) {
            continue;
        }
        bool ok = RemoveGame(d.file);
        if (!d.file.update.empty()) {
            ok = std::remove(OnCard(d.file.update).c_str()) == 0 && ok;
        }
        ok ? ++done : ++failed;
    }
    std::remove(OnCard(std::string{kCache} + "/library.txt").c_str());
    Rescan();
    OpenDups();
    Notice(failed ? Count(static_cast<std::size_t>(done), "file", "files") + " deleted; " + std::to_string(failed) + " couldn't be"
                  : Count(static_cast<std::size_t>(done), "file", "files") + " deleted",
           failed != 0);
}

void App::DrawDups(Canvas& c) {
    Dim(c);
    const int W = c.Width();
    const int w = 960, x = (W - w) / 2, y = 40, h = 600;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    font.Draw(c, x + 28, y + 44, "Duplicates", 26, kColText);
    std::size_t marked = 0;
    std::uint64_t size = 0;
    for (const Dup& d : dup_list) {
        if (d.marked) {
            ++marked;
            size += d.file.size;
        }
    }
    const std::string said = dup_list.empty() ? "No file repeats a game that is unpacked already."
                                              : Count(dup_list.size(), "file", "files") + " of games unpacked already; " +
                                                    std::to_string(marked) + " marked (" + HumanSize(size) + ")";
    font.Draw(c, x + 28, y + 74, font.Truncate(said, 17, w - 56), 17, kColTextDim);
    std::vector<Row> rows;
    for (const Dup& d : dup_list) {
        Row row;
        row.label = d.file.title + "  -  " + d.file.file;
        row.value = HumanSize(d.file.size);
        row.check = d.marked;
        row.help = d.file.path + (d.file.update.empty() ? "" : " and " + d.file.update) + "   (unpacked in " + d.folder + "/)";
        rows.push_back(std::move(row));
    }
    if (!rows.empty()) {
        DrawRows(c, x + 28, y + 96, w - 56, rows, dup_cursor, 7);
        if (dup_cursor < static_cast<int>(rows.size())) {
            DrawHelp(c, x + 34, y + 96 + 7 * (kRowH + kRowGap) + 12, w - 68, rows[dup_cursor].help);
        }
        DrawHints(c, {{"A", "Mark"}, {"Y", "Mark all"}, {"X", "Delete marked"}, {"B", "Back"}});
    } else {
        DrawHints(c, {{"B", "Back"}});
    }
}

void App::LookAtDonors() {
    donors.clear();
    donors_asked = true;
    const Game* game = Selected();
    if (game && lfs.usable) {
        donors = Platform::DonorTitles(game->kind ? game->kind : 1, game->aspace, game->title_id, Value(game_cfg, "self") != "off");
    }
}

void App::PutQuestion(Ask what, std::string title, std::string text, std::string yes, std::string no, bool warning) {
    ask = what;
    ask_title = std::move(title);
    ask_text = std::move(text);
    ask_yes = std::move(yes);
    ask_no = std::move(no);
    ask_warning = warning;
    ask_x.clear();
}

Request App::UpdateAsk(const Input& in) {
    if (in.b) {
        ask = Ask::None;
        pending_launch = {};
        return {};
    }
    if (in.x && !ask_x.empty()) {
        const Ask what = ask;
        ask = Ask::None;
        if (what == Ask::BitsSure) {
            layered_start.bits_ok = true;
            layered_pending = true;
            busy = "Putting the game in place...";
            return {};
        }
        if (what == Ask::CardOut || what == Ask::Bits || what == Ask::Services) {
            // the screen before its start through LayeredFS: another title chosen there, and Start
            OpenPrestart();
        } else if (what == Ask::SmallSave) {
            PutQuestion(Ask::Enlarge, "Enlarge the title's save?", kEnlargeText, "", "No", true);
            ask_x = "Yes, enlarge it";
        } else if (what == Ask::DeleteDups) {
            if (Game* game = Selected()) {
                Settings cfg = ReadSettings(game->Folder() + "/game.cfg");
                cfg["keep_file"] = "on";
                MakeFolders(game->Folder());
                WriteSettings(game->Folder() + "/game.cfg", cfg);
                Launch(*game);
            }
        } else if (what == Ask::DeleteMarkedSure) {
            DeleteMarked();
        } else if (what == Ask::Enlarge) {
            busy = "Copying each save, then enlarging it. Don't turn the console off...";
            layered_pending = true;
            layered_start.warned = false;
            enlarge_pending = true;
        }
        return {};
    }
    if (!in.a || ask_yes.empty()) {
        return {}; // (a question whose yes is X alone: A says nothing)
    }
    const Ask what = ask;
    ask = Ask::None;
    Game* game = Selected();
    switch (what) {
    case Ask::OpenAdvanced:
        advanced_cursor = 0;
        mode = Mode::Advanced;
        break;
    case Ask::DeleteSlot:
        if (game) {
            const bool in_use = SlotInUse() == ask_name;
            if (!RemoveFolder(SlotDir(*game, ask_name))) {
                Notice("Not all of \"" + ask_name + "\" could be deleted", true);
            } else if (in_use) {
                Notice("\"" + ask_name + "\" deleted. The game uses the default slot again.");
            } else {
                Notice("\"" + ask_name + "\" deleted");
            }
            if (in_use) {
                game_cfg["save"].clear();
                game->slot.clear();
                WriteGameCfg();
            }
            LookAtSlots();
            saves_cursor = std::min(saves_cursor, static_cast<int>(save_slots.size()) - 1);
        }
        break;
    case Ask::MakeSlot:
        MakeSlot(ask_name, ask_copy);
        break;
    case Ask::LeaveTransfer:
        LeaveTransfer();
        break;
    case Ask::LaunchWarning: {
        Request req = std::move(pending_launch);
        pending_launch = {};
        if (req.kind == Request::Kind::Launch) {
            Finish();
            return req;
        }
        break;
    }
    case Ask::Unpack:
        BeginUnpack();
        break;
    case Ask::SmallSave:
        layered_start.warned = true;
        layered_pending = true;
        busy = "Putting the game in place...";
        break;
    case Ask::Services:
        layered_start.svc_ok = true;
        layered_pending = true;
        busy = "Putting the game in place...";
        break;
    case Ask::StopUnpack:
        Extract::Cancel();
        break;
    case Ask::UseLoaderSaves:
        UseLoaderSaves();
        break;
    case Ask::Bits:
        PutQuestion(Ask::BitsSure, "Start it anyway? It will most likely fail", kBitsSure, "", "No, choose another title", true);
        ask_x = "Yes, start it all the same";
        break;
    case Ask::DeleteMarked:
        // (the second question: yes is X alone, so that two presses of A don't delete)
        PutQuestion(Ask::DeleteMarkedSure, "Sure? This can't be undone",
                    "The marked files are deleted for good: there is no bin to take them back from.", "", "No, keep them", true);
        ask_x = "Yes, delete them";
        break;
    case Ask::DeleteDups:
        if (game) {
            bool removed = true;
            for (const Game& d : game->dups) {
                removed = RemoveGame(d) && removed;
                if (!d.update.empty()) {
                    removed = std::remove(OnCard(d.update).c_str()) == 0 && removed;
                }
            }
            game->dups.clear();
            std::remove(OnCard(std::string{kCache} + "/library.txt").c_str());
            if (!removed) {
                Notice("Not all of the file could be deleted: delete it by hand", true);
            }
            Launch(*game);
        }
        break;
    case Ask::Told:
    case Ask::BitsSure:
    case Ask::DeleteMarkedSure:
    case Ask::CardOut:
    case Ask::Enlarge:
    case Ask::None:
        break;
    }
    return {};
}

// ---------------------------------------------------------------------------------------------
// A game's options

void App::OpenSheet() {
    Game* game = Selected();
    if (!game || game->id.empty()) {
        Notice("This file has no game this can read", true);
        return;
    }
    if (std::string said; TakeFromNx2Flow(*game, said)) {
        Notice(said, said.find("couldn't") != std::string::npos);
    }
    game_cfg = ReadSettings(game->Folder() + "/game.cfg");
    mod_sets = ModSets(*game);
    sheet_cursor = 0;
    donors.clear();
    donors_asked = false; // (asked when the row is first changed: reading every title's name takes a moment)
    mode = Mode::Sheet;
}

bool App::WriteGameCfg() {
    const Game* game = Selected();
    if (!game) {
        return false;
    }
    MakeFolders(game->Folder());
    if (!WriteSettings(game->Folder() + "/game.cfg", game_cfg)) {
        Notice("The card couldn't be written to", true);
        return false;
    }
    return true;
}

std::vector<App::Row> App::SheetRows() {
    std::vector<Row> rows;
    const Game* game = Selected();
    if (!game) {
        return rows;
    }
    rows.push_back({"Detailed log", Exists(game->Folder() + "/debug") ? "On" : "Off",
                    "Every call the game makes is written to its log. Slower: for a report of a game that doesn't run.", true});
    const bool mods_on = Value(game_cfg, "mods") != "off";
    rows.push_back({"Mods", mods_on ? "On" : "Off",
                    "Off: the game starts with its own files alone, and no code of a mod is loaded. The mod set is kept for later.", true});
    const std::string set = Value(game_cfg, "modset");
    const bool there = set.empty() || std::find(mod_sets.begin(), mod_sets.end(), set) != mod_sets.end();
    rows.push_back({"Mod set", set.empty() ? "mods (default)" : there ? set : set + " (not there)",
                    "The folder of files laid over the game's own: mods/, or one of the folders of modsets/ in the game's folder.", true});
    // (the set's Code/ folder: hook files, .nxh, code made for one game and one version of it that the loader maps as the game starts)
    std::vector<std::string> code_files;
    ListFolders(folder_of_set(*game, set) + "/Code", &code_files);
    const auto hook_files = std::count_if(code_files.begin(), code_files.end(), [](const std::string& name) {
        return name.size() > 4 && name.compare(name.size() - 4, 4, ".nxh") == 0;
    });
    const bool hooks_on = Value(game_cfg, "hooks") != "off";
    const std::string files_said = hook_files == 0 ? "none in this set" : std::to_string(hook_files) + (hook_files == 1 ? " file" : " files");
    rows.push_back({"Code mods", !mods_on ? "Off (mods are off)" : (hooks_on ? "On, " : "Off, ") + files_said,
                    "Files .nxh in the mod set's Code/ folder: code made for this game and this version of it, run as the game "
                    "starts. Each is checked first and the log says what was used. Off: none of them is loaded.", true});
    rows.push_back({"Saved data", SlotInUse(),
                    "The slot of saved data the game uses. A opens the slots: pick another, make an empty one, copy this one. "
                    "Started through LayeredFS, a slot's saves are apart from the game loader's: one for each user."});
    // How it starts: through kaiHEN's LayeredFS (in place of a title installed on the console), or with the game loader
    const bool only_layered = game->form != Game::Form::Nup && !NupDup(*game);
    const std::string said = Value(game_cfg, "start");
    std::string start = only_layered    ? "Through LayeredFS (the only way for it)"
                        : said.empty()  ? std::string{"As the menu says ("} + (start_layered ? "through LayeredFS)" : "the game loader)")
                        : said == "layered" ? "Through LayeredFS"
                                            : "With the game loader";
    std::string start_help = only_layered
                                 ? "This game is a folder unpacked for LayeredFS (or an NSP file to be): it runs in place of a title "
                                   "installed on the console, with its own code and graphics, as on its own console."
                                 : "Through LayeredFS it runs in place of a title installed on the console, as on its own console: the NUP "
                                   "file is unpacked once for it (and deleted). The game loader runs it from the NUP file, as before.";
    if (!lfs.usable) {
        start_help += " Now: " + lfs.why;
    }
    rows.push_back({"Start", start, start_help, !only_layered});
    const bool layered = StartsLayered(*game);
    std::string donor = Value(game_cfg, "donor"), donor_said = "Automatic";
    if (donor == "current") {
        donor_said = "The title the menu is opened over";
    } else if (donor == "random") {
        donor_said = "At random";
    } else if (donor.size() == 16) {
        donor_said = "The title " + donor;
        for (const auto& [id, name] : donors) {
            if (id == std::strtoull(donor.c_str(), nullptr, 16)) {
                donor_said = name;
            }
        }
    }
    const char* kind_rule = game->kind == 2   ? "A native game runs in place of a native title."
                            : game->kind == 3 ? "An enhanced edition runs in place of an enhanced edition, or of a native title when there is none."
                            : game->kind == 4 ? "A 32-bit game runs in place of a 32-bit compatibility-mode title with the same address space."
                                              : "A game run in the compatibility mode runs in place of another such title.";
    rows.push_back({"In place of", layered ? donor_said : "(through LayeredFS only)",
                    std::string{"The installed title the game runs in place of: its saves are swapped with the game's while it runs, and put "
                                "back when ns2LOAD is opened again. Automatic: the title the menu is opened over when it fits, else another. "} +
                        kind_rule,
                    layered});
    rows.push_back({"May replace its own copy", Value(game_cfg, "self") == "off" ? "No" : "Yes",
                    "Whether the game may run in place of its own installed copy, which then gives it its installed update, added content "
                    "and saves (they may not match the version unpacked here).",
                    layered});
    const std::string whole = Value(game_cfg, "whole");
    rows.push_back({"Whole RomFS",
                    !layered        ? "(through LayeredFS only)"
                    : whole.empty() ? std::string{"As the menu says ("} + (whole_romfs ? "on)" : "off)")
                    : whole == "on" ? "On"
                                    : "Off",
                    kWholeHelp, layered});
    std::string advanced;
    if (const std::string memory = Value(game_cfg, "memory"); !memory.empty()) {
        advanced = "memory " + memory + " MB";
    }
    if (const std::string room = Value(game_cfg, "room"); !room.empty()) {
        advanced += (advanced.empty() ? "" : ", ") + std::string{"room "} + room + " MB";
    }
    rows.push_back({"Advanced", advanced.empty() ? "Automatic" : advanced,
                    "The memory the game is told of and the room the loader keeps. They can keep a game from starting."});
    const std::string folder = game->Folder();
    const bool has_crash = Exists(folder + "/crash.txt");
    const bool has_log = Exists(folder + "/log.txt");
    if (has_crash || has_log) {
        const std::string help = has_crash && has_log
                                     ? "Shows the header and last lines of crash.txt right here, without pulling the card. X switches to log.txt inside."
                                     : has_crash ? "Shows the header and last lines of crash.txt right here, without pulling the card."
                                                 : "Shows the header and last lines of log.txt right here, without pulling the card.";
        rows.push_back({has_crash ? "View crash log" : "View last log", has_crash ? "crash.txt" : "log.txt", help});
    }
    for (std::size_t k = 0; k < rows.size(); ++k) {
        rows[k].id = static_cast<int>(k); // (pushed in SheetRow's order)
    }
    if (sheet_layered) {
        // The screen before its start through LayeredFS (nx2-layered's): the title it runs in place of, its saves, whole RomFS,
        // whether to show this again, and Start. Whether it may replace its own copy stays in the full options (Y).
        std::vector<Row> only;
        for (const int id : {kSheetDonor, kSheetSaves, kSheetWhole}) {
            for (Row& row : rows) {
                if (row.id == id) {
                    only.push_back(std::move(row));
                }
            }
        }
        for (Row& row : only) {
            if (row.id != kSheetSaves) {
                continue;
            }
            row.arrows = true;
            if (preview.ok && preview.self) {
                // (in place of itself: its saves on the console are its own; a slot of the card only if chosen for that)
                const std::string self_save = Value(game_cfg, "selfsave");
                row.label = "Saves (in place of itself)";
                row.value = self_save.empty() ? "The console's saves (recommended)" : "Slot " + self_save;
                row.help = "The game runs in place of its own installed copy, so its saves on the console are its own: recommended, as a "
                           "plain start of it uses them. Left/Right: one of the card's slots instead; the console's own saves are copied "
                           "aside and put back the next time ns2LOAD opens.";
            } else {
                row.help = "Which slot of saves on the card the game plays with, one save for each user (" + SlotDir(*game, SlotInUse()) +
                           "/). Left/Right: another slot; A opens the slots, to make or copy one. An empty slot starts the game anew.";
            }
        }
        const bool shown = Value(game_cfg, "prestart") != "off";
        Row ask_row{"Don't show this again", shown ? "No" : "Yes",
                    "Yes: A on this game starts it at once with these settings. ZR on the shelf opens this screen again, where this can "
                    "be set back.",
                    true};
        ask_row.id = kSheetAsk;
        only.push_back(std::move(ask_row));
        Row go{"Start " + game->title, "A", "", false};
        go.id = kSheetGo;
        if (!preview.ok) {
            go.help = "Can't start now: " + preview.why;
        } else if (preview.self) {
            go.help = Value(game_cfg, "selfsave").empty()
                          ? "Starts the game in place of itself (its installed copy), with the console's saves: its code and files are put "
                            "in place of the installed ones, its saves aren't touched, and it is started."
                          : "Starts the game in place of itself (its installed copy) with the slot above: the console's saves are copied "
                            "aside, the slot's put in their place, and it is started.";
        } else {
            go.help = "Starts the game with these settings: its code and files are put in place of " + preview.name +
                      (preview.random ? " (or another taken at random)" : "") + ", its saves (the slot above) in that title's, and the "
                      "title is started.";
        }
        only.push_back(std::move(go));
        return only;
    }
    return rows;
}

void App::ChangeSheet(int row, int dir, bool press) {
    Game* game = Selected();
    if (!game) {
        return;
    }
    const std::string folder = game->Folder();
    switch (row) {
    case kSheetLog: {
        const std::string file = folder + "/debug";
        if (Exists(file)) {
            std::remove(OnCard(file).c_str());
        } else {
            MakeFolders(folder);
            if (std::FILE* f = std::fopen(OnCard(file).c_str(), "wb")) {
                std::fclose(f);
            } else {
                Notice("The card couldn't be written to", true);
            }
        }
        break;
    }
    case kSheetModsOn:
    case kSheetHooks: {
        const char* key = row == kSheetModsOn ? "mods" : "hooks";
        if (Value(game_cfg, key) == "off") {
            game_cfg.erase(key);
        } else {
            game_cfg[key] = "off";
        }
        WriteGameCfg();
        break;
    }
    case kSheetMods: {
        std::vector<std::string> choices{""};
        choices.insert(choices.end(), mod_sets.begin(), mod_sets.end());
        const std::string now = Value(game_cfg, "modset");
        int at = 0;
        for (std::size_t k = 0; k < choices.size(); ++k) {
            if (choices[k] == now) {
                at = static_cast<int>(k);
            }
        }
        const int n = static_cast<int>(choices.size());
        game_cfg["modset"] = choices[(at + dir + n) % n];
        WriteGameCfg();
        break;
    }
    case kSheetAsk:
        game_cfg["prestart"] = Value(game_cfg, "prestart") == "off" ? "" : "off";
        WriteGameCfg();
        break;
    case kSheetGo:
        if (press) {
            PrestartStart();
        }
        break;
    case kSheetSaves:
        if (sheet_layered && !press) {
            // (the screen before the start: Left/Right go through the slots; in place of itself, the console's saves first)
            LookAtSlots();
            const bool self = preview.ok && preview.self;
            std::vector<std::string> choices;
            if (self) {
                choices.push_back("");
            }
            choices.insert(choices.end(), save_slots.begin(), save_slots.end());
            const char* key = self ? "selfsave" : "save";
            std::string now = Value(game_cfg, key);
            if (!self && now.empty()) {
                now = "default";
            }
            int at = 0;
            for (std::size_t k = 0; k < choices.size(); ++k) {
                if (choices[k] == now) {
                    at = static_cast<int>(k);
                }
            }
            const int n = static_cast<int>(choices.size());
            const std::string next = choices[(at + (dir < 0 ? -1 : 1) + n) % n];
            game_cfg[key] = !self && next == "default" ? "" : next;
            WriteGameCfg();
            break;
        }
        if (press) {
            LookAtSlots();
            saves_cursor = 0;
            for (std::size_t k = 0; k < save_slots.size(); ++k) {
                if (save_slots[k] == SlotInUse()) {
                    saves_cursor = static_cast<int>(k);
                }
            }
            mode = Mode::Saves;
        }
        break;
    case kSheetStart: {
        if (game->form != Game::Form::Nup && !NupDup(*game)) {
            break;
        }
        static const char* const choices[] = {"", "layered", "loader"};
        const std::string now = Value(game_cfg, "start");
        int at = now == "layered" ? 1 : now == "loader" ? 2 : 0;
        at = (at + (dir < 0 ? 2 : 1)) % 3;
        game_cfg["start"] = choices[at];
        WriteGameCfg();
        break;
    }
    case kSheetDonor: {
        if (!StartsLayered(*game)) {
            break;
        }
        if (!donors_asked) {
            LookAtDonors();
        }
        // Automatic, the title the menu is opened over, at random, then each title that fits
        std::vector<std::string> choices{"", "current", "random"};
        for (const auto& [id, name] : donors) {
            char hex[20];
            std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(id));
            choices.push_back(hex);
        }
        const std::string now = Value(game_cfg, "donor");
        int at = 0;
        for (std::size_t k = 0; k < choices.size(); ++k) {
            if (choices[k] == now) {
                at = static_cast<int>(k);
            }
        }
        const int n = static_cast<int>(choices.size());
        game_cfg["donor"] = choices[(at + (dir < 0 ? -1 : 1) + n) % n];
        WriteGameCfg();
        if (donors.empty() && lfs.usable) {
            Notice("No title on this console fits this game: insert or install one of its kind", true);
        }
        break;
    }
    case kSheetSelf:
        if (!StartsLayered(*game)) {
            break;
        }
        game_cfg["self"] = Value(game_cfg, "self") == "off" ? "" : "off";
        WriteGameCfg();
        donors_asked = false;
        break;
    case kSheetWhole: {
        if (!StartsLayered(*game)) {
            break;
        }
        static const char* const choices[] = {"", "on", "off"};
        const std::string now = Value(game_cfg, "whole");
        int at = now == "on" ? 1 : now == "off" ? 2 : 0;
        at = (at + (dir < 0 ? 2 : 1)) % 3;
        game_cfg["whole"] = choices[at];
        WriteGameCfg();
        break;
    }
    case kSheetAdvanced:
        if (press) {
            PutQuestion(Ask::OpenAdvanced, "Advanced options",
                        "These can keep a game from starting; change them only if you know what they do. Each can be put back to "
                        "automatic, which is right for nearly every game.",
                        "I understand", "Back", true);
        }
        break;
    case kSheetViewLog:
        if (press) {
            OpenLogViewer(Exists(folder + "/crash.txt"));
        }
        break;
    default:
        break;
    }
}

void App::UpdateSheet(const Input& in) {
    const std::vector<Row> rows = SheetRows();
    const int count = static_cast<int>(rows.size());
    if (count > 0 && sheet_cursor >= count) {
        sheet_cursor = count - 1;
    }
    if (in.b || (in.y && !sheet_layered)) {
        mode = Mode::Shelf; // (the screen before a start, too: back to the shelf, nothing started)
        sheet_layered = false;
        return;
    }
    if (sheet_layered && in.y && preview.ok && preview.small) {
        PutQuestion(Ask::Enlarge, "Enlarge the title's save?", kEnlargeText, "", "No", true);
        ask_x = "Yes, enlarge it";
        return;
    }
    if (in.up && sheet_cursor > 0) {
        --sheet_cursor;
    }
    if (in.down && sheet_cursor < count - 1) {
        ++sheet_cursor;
    }
    const int id = sheet_cursor < count ? rows[sheet_cursor].id : -1;
    const Settings before = game_cfg;
    if (in.left) {
        ChangeSheet(id, -1, false);
    }
    if (in.right) {
        ChangeSheet(id, 1, false);
    }
    if (in.a) {
        ChangeSheet(id, 1, true);
    }
    if (in.x && !sheet_layered) {
        BeginHealthCheck();
    }
    if (!sheet_layered || mode != Mode::Sheet) {
        return;
    }
    if (in.plus) {
        PrestartStart();
        return;
    }
    // (what the start would do, asked again when the title or the saves changed)
    if (Value(before, "donor") != Value(game_cfg, "donor") || Value(before, "save") != Value(game_cfg, "save") ||
        Value(before, "selfsave") != Value(game_cfg, "selfsave")) {
        RefreshPreview();
    }
}

void App::BeginHealthCheck() {
    if (!Selected()) {
        return;
    }
    health_pending = true;
    busy = "Checking the NUP file...";
}

void App::FinishHealthCheck() {
    health_pending = false;
    busy.clear();
    const Game* game = Selected();
    if (!game) {
        return;
    }
    health_report = Nup::CheckHealth(NupPartsOf(*game));
    mode = Mode::Health;
}

void App::UpdateHealth(const Input& in) {
    if (in.b || in.y) {
        mode = Mode::Sheet;
    }
}

void App::OpenLogViewer(bool crash) {
    const Game* game = Selected();
    if (!game) {
        return;
    }
    const std::string folder = game->Folder();
    const bool has_crash = Exists(folder + "/crash.txt");
    const bool has_log = Exists(folder + "/log.txt");
    log_is_crash = crash && has_crash;
    log_can_switch = has_crash && has_log;
    log_card_path = folder + (log_is_crash ? "/crash.txt" : "/log.txt");
    log_preview = ReadLogPreview(OnCard(log_card_path));
    log_wrapped = WrapLogLines(font, log_preview.lines, 15, 1140 - 96);
    const int max_scroll = std::max(0, static_cast<int>(log_wrapped.size()) - kLogVisible);
    // Start at the top for crash.txt (summary header first) and at the tail for log.txt.
    log_scroll = log_is_crash ? 0 : max_scroll;
    mode = Mode::LogViewer;
}

void App::UpdateLogViewer(const Input& in) {
    if (in.b) {
        mode = Mode::Sheet;
        return;
    }
    if (in.x && log_can_switch) {
        OpenLogViewer(!log_is_crash);
        return;
    }
    const int max_scroll = std::max(0, static_cast<int>(log_wrapped.size()) - kLogVisible);
    if (in.up && log_scroll > 0) {
        --log_scroll;
    }
    if (in.down && log_scroll < max_scroll) {
        ++log_scroll;
    }
    constexpr int page = kLogVisible - 2;
    if (in.l || in.zl || in.left) {
        log_scroll = std::max(0, log_scroll - page);
    }
    if (in.r || in.zr || in.right) {
        log_scroll = std::min(max_scroll, log_scroll + page);
    }
}

std::vector<App::Row> App::AdvancedRows() {
    std::vector<Row> rows;
    const std::string memory = Value(game_cfg, "memory");
    // (what the game loader told the game at its last start, and what it learned: told-last and told-learned, the loader's)
    std::string last, learned;
    bool short_of = false;
    if (const Game* game = Selected()) {
        const Settings told = ReadSettings(game->Folder() + "/told-last");
        last = Value(told, "mb");
        short_of = Value(told, "short") == "1";
        learned = Value(ReadSettings(game->Folder() + "/told-learned"), "mb");
    }
    std::string shown;
    if (!memory.empty()) {
        shown = memory + " MB" + (!last.empty() && last != memory ? " (last start: " + last + " MB)" : "");
    } else if (!learned.empty()) {
        shown = "Automatic: " + learned + " MB, learned";
    } else {
        shown = last.empty() ? "Automatic" : "Automatic (last start: " + last + " MB)";
    }
    if (short_of) {
        shown += ", ran short";  // (the last start had a mapping refused for lack of memory: told of more than there was)
    }
    rows.push_back({"Memory the game is told of", shown,
                    "How much memory the game believes the console has, from " + std::to_string(kMemoryLow) + " to " +
                        std::to_string(kMemoryHigh) + " MB, told as set even past what the console has (some games only check it at their start). "
                        "Automatic: the loader decides, and a game that stands still at its start with less is told of 8992 MB the next time "
                        "(\"learned\"). \"Ran short\": the last start ran out of the memory there really is; a lower figure may help. "
                        "X puts it back to automatic and forgets what was learned.",
                    true});
    const std::string room = Value(game_cfg, "room");
    rows.push_back({"Room the loader keeps for itself", room.empty() ? "Automatic (" + std::to_string(kRoomDefault) + " MB)" : room + " MB",
                    "Memory kept out of the game's reach for the loader's own work, from " + std::to_string(kRoomLow) + " to " +
                        std::to_string(kRoomHigh) + " MB. X puts it back to automatic.",
                    true});
    return rows;
}

void App::ChangeAdvanced(int row, int dir) {
    const char* key = row == kAdvancedMemory ? "memory" : "room";
    const std::string now = Value(game_cfg, key);
    if (dir == 0) {
        bool forgot = false;
        if (row == kAdvancedMemory) {
            if (const Game* game = Selected()) {
                forgot = std::remove(OnCard(game->Folder() + "/told-learned").c_str()) == 0;
            }
        }
        if (now.empty()) {
            if (forgot) {
                Notice("Memory: what was learned is forgotten");
            }
            return;
        }
        game_cfg[key].clear();
        Notice(std::string{row == kAdvancedMemory ? "Memory" : "Room"} + ": back to automatic");
    } else if (row == kAdvancedMemory) {
        // (from automatic, the first step is the console's own 8992; and 8992 is a stop on the way, off the steps of 128)
        if (now.empty()) {
            game_cfg[key] = std::to_string(kMemoryConsole);
        } else {
            const int v = Number(now, kMemoryConsole);
            std::string next = Step(now, dir, kMemoryLow, kMemoryHigh, kMemoryStep);
            const int n = Number(next, 0);
            if (!next.empty() && ((dir > 0 && v < kMemoryConsole && n > kMemoryConsole) || (dir < 0 && v > kMemoryConsole && n < kMemoryConsole))) {
                next = std::to_string(kMemoryConsole);
            }
            game_cfg[key] = next;
        }
    } else {
        game_cfg[key] = Step(now, dir, kRoomLow, kRoomHigh, kRoomStep);
    }
    WriteGameCfg();
}

void App::UpdateAdvanced(const Input& in) {
    if (in.b) {
        mode = Mode::Sheet;
        return;
    }
    if (in.up && advanced_cursor > 0) {
        --advanced_cursor;
    }
    if (in.down && advanced_cursor < 1) {
        ++advanced_cursor;
    }
    if (in.left) {
        ChangeAdvanced(advanced_cursor, -1);
    }
    if (in.right) {
        ChangeAdvanced(advanced_cursor, 1);
    }
    if (in.x) {
        ChangeAdvanced(advanced_cursor, 0);
    }
}

// ---------------------------------------------------------------------------------------------
// Slots of saved data

std::string App::SlotInUse() const {
    const std::string slot = Value(game_cfg, "save");
    return slot.empty() ? "default" : slot;
}

void App::LookAtSlots() {
    save_slots.assign(1, "default");
    if (const Game* game = Selected()) {
        const std::vector<std::string> more = SlotNames(*game);
        save_slots.insert(save_slots.end(), more.begin(), more.end());
    }
    // (a slot game.cfg names and nobody has made yet: the loader makes it when the game runs)
    if (std::find(save_slots.begin(), save_slots.end(), SlotInUse()) == save_slots.end()) {
        save_slots.push_back(SlotInUse());
    }
}

std::string App::NextSlotName() const {
    for (int n = 2;; ++n) {
        const std::string name = "slot " + std::to_string(n);
        const bool taken = std::any_of(save_slots.begin(), save_slots.end(), [&](const std::string& s) { return LowerCase(s) == name; });
        if (!taken) {
            return name;
        }
    }
}

std::vector<App::Row> App::SaveRows() {
    std::vector<Row> rows;
    const Game* game = Selected();
    if (!game) {
        return rows;
    }
    const std::string in_use = SlotInUse();
    for (const std::string& slot : save_slots) {
        const std::string folder = SlotDir(*game, slot);
        const bool there = IsFolder(folder);
        Row row;
        row.label = slot;
        row.check = slot == in_use;
        row.value = row.check ? "In use" : "";
        if (!there) {
            row.value += row.value.empty() ? "nothing saved yet" : ", nothing saved yet";
        }
        row.help = folder + "/";
        rows.push_back(std::move(row));
    }
    rows.push_back({"New empty slot", "A", "A slot with nothing saved in it: the game begins from nothing there."});
    rows.push_back({"Copy \"" + in_use + "\" into a new slot", "A", "A second copy of what is saved in the slot in use, to go on from here in two ways."});
    if (StartsLayered(*game)) {
        const std::string from = IsFolder(SlotFolder(*game, in_use)) ? SlotFolder(*game, in_use) : SlotFolder(*game, "default");
        rows.push_back({"Use the game loader's saves", IsFolder(from) ? "A" : "none",
                        "Through LayeredFS a game keeps one save for each user (in this slot: " + SlotDir(*game, in_use) +
                            "/<user>/). This copies what the game loader saved (" + from + "/, from earlier versions of nx2-flow) into "
                            "the slot in use, for each user of the console. A save already there is kept beside it as <user>.before-copy."});
    }
    return rows;
}

std::string App::SlotDir(const Game& game, const std::string& slot) const {
    return StartsLayered(game) ? LayeredSlotFolder(game, slot) : SlotFolder(game, slot);
}

std::vector<std::string> App::SlotNames(const Game& game) const {
    if (!StartsLayered(game)) {
        return SaveSlots(game);
    }
    if (!game.Nx2Layered()) {
        return ListFolders(game.Folder() + "/lfs-saves");
    }
    // nx2-layered's folder: save-lfs-<N>, by N
    std::vector<std::string> out;
    for (const std::string& name : ListFolders(game.path)) {
        if (name.rfind("save-lfs-", 0) == 0 && name.size() > 9 && name.find('.') == std::string::npos) {
            out.push_back(name.substr(9));
        }
    }
    return out;
}

void App::UseLoaderSaves() {
    const Game* game = Selected();
    if (!game) {
        return;
    }
    const std::string in_use = SlotInUse();
    const std::string from = IsFolder(SlotFolder(*game, in_use)) ? SlotFolder(*game, in_use) : SlotFolder(*game, "default");
    const std::string to = SlotDir(*game, in_use);
    const auto users = Platform::Users();
    if (users.empty()) {
        Notice("The console's users can't be read", true);
        return;
    }
    std::string error;
    int done = 0;
    for (const auto& [id, name] : users) {
        const std::string mine = to + "/" + id;
        if (IsFolder(mine)) {
            RemoveFolder(mine + ".before-copy");
            std::rename(OnCard(mine).c_str(), OnCard(mine + ".before-copy").c_str());
        }
        if (!CopyFolder(from, mine, error)) {
            Notice("The copy for " + name + " stopped: " + error, true);
            return;
        }
        ++done;
    }
    LookAtSlots();
    Notice("The game loader's saves copied into \"" + in_use + "\" for " + Count(static_cast<std::size_t>(done), "user", "users"));
}

void App::BeginNewSlot(bool copy) {
    const std::string suggestion = NextSlotName();
    std::string typed;
    if (!Platform::AskText("Name of the new slot", suggestion, typed)) {
        // No name: the user backed out of the keyboard, or it couldn't be shown. Which of the
        // two can't be told, so it is asked rather than guessed.
        ask_name = suggestion;
        ask_copy = copy;
        PutQuestion(Ask::MakeSlot, "No name was given", "Make the slot as \"" + suggestion + "\"?", "Make it", "Cancel");
        return;
    }
    const std::string name = CleanSlotName(typed);
    if (name.empty()) {
        Notice("That name can't be used: letters, digits, spaces, - _ and . only, and not \"default\"", true);
        return;
    }
    const bool taken = std::any_of(save_slots.begin(), save_slots.end(), [&](const std::string& s) { return LowerCase(s) == LowerCase(name); });
    if (taken) {
        Notice("There is a slot of that name already", true);
        return;
    }
    MakeSlot(name, copy);
}

void App::MakeSlot(const std::string& name, bool copy) {
    const Game* game = Selected();
    if (!game) {
        return;
    }
    const std::string from = SlotDir(*game, SlotInUse()), to = SlotDir(*game, name);
    if (copy && IsFolder(from)) {
        copy_from = from;
        copy_to = to;
        copy_name = name;
        busy = "Copying the saved data of \"" + SlotInUse() + "\"...";
        return;
    }
    MakeFolders(to);
    if (!IsFolder(to)) {
        Notice("The card couldn't be written to", true);
        return;
    }
    LookAtSlots();
    for (std::size_t k = 0; k < save_slots.size(); ++k) {
        if (save_slots[k] == name) {
            saves_cursor = static_cast<int>(k);
        }
    }
    Notice(copy ? "\"" + name + "\" made, empty: there was nothing saved to copy yet. A uses it." : "\"" + name + "\" made. A uses it.");
}

void App::FinishCopy() {
    std::string error;
    const bool ok = CopyFolder(copy_from, copy_to, error);
    const std::string name = copy_name;
    copy_from.clear();
    copy_to.clear();
    copy_name.clear();
    busy.clear();
    LookAtSlots();
    for (std::size_t k = 0; k < save_slots.size(); ++k) {
        if (save_slots[k] == name) {
            saves_cursor = static_cast<int>(k);
        }
    }
    if (ok) {
        Notice("\"" + name + "\" made, a copy of \"" + SlotInUse() + "\". A uses it.");
    } else {
        Notice("The copy stopped: " + error, true);
    }
}

void App::UpdateSaves(const Input& in) {
    Game* game = Selected();
    const int slots = static_cast<int>(save_slots.size());
    const bool layered = game && StartsLayered(*game);
    const int count = slots + (layered ? 3 : 2);
    if (in.b || !game) {
        mode = Mode::Sheet;
        return;
    }
    if (in.a && layered && saves_cursor == slots + 2) {
        const std::string in_use = SlotInUse();
        const std::string from = IsFolder(SlotFolder(*game, in_use)) ? SlotFolder(*game, in_use) : SlotFolder(*game, "default");
        if (!IsFolder(from)) {
            Notice("The game loader has saved nothing of this game", true);
        } else {
            PutQuestion(Ask::UseLoaderSaves, "Use the game loader's saves?",
                        "What the game loader saved (" + from + "/) is copied into the slot \"" + in_use +
                            "\" for each user of the console, to go on from there through LayeredFS. A save of a user already in the slot is "
                            "kept beside it as <user>.before-copy. The game loader's own stays as it is.",
                        "Copy them", "Back");
        }
        return;
    }
    if (in.up && saves_cursor > 0) {
        --saves_cursor;
    }
    if (in.down && saves_cursor < count - 1) {
        ++saves_cursor;
    }
    if (in.a) {
        if (saves_cursor < slots) {
            const std::string& slot = save_slots[saves_cursor];
            game_cfg["save"] = slot == "default" ? std::string{} : slot;
            if (WriteGameCfg()) {
                game->slot = game_cfg["save"];
                Notice("The game now uses \"" + slot + "\"");
            }
        } else {
            BeginNewSlot(saves_cursor == slots + 1);
        }
    }
    if (in.x && saves_cursor < slots) {
        const std::string& slot = save_slots[saves_cursor];
        if (slot == "default") {
            Notice("The default slot isn't deleted from here", true);
        } else if (!IsFolder(SlotDir(*game, slot))) {
            Notice("There is nothing of \"" + slot + "\" on the card to delete", true);
        } else {
            ask_name = slot;
            PutQuestion(Ask::DeleteSlot, "Delete \"" + slot + "\"?",
                        "Everything saved in this slot is deleted from the card. It can't be brought back." +
                            std::string{slot == SlotInUse() ? " The game uses it now: it would go back to the default slot." : ""},
                        "Delete", "Keep it", true);
        }
    }
}

// ---------------------------------------------------------------------------------------------
// The settings

std::vector<App::Row> App::SettingsRows() {
    std::vector<Row> rows;
    rows.push_back({"Games folder", games_folder,
                    "The folder of the card the games are in: NUP files, NSP files, and game folders unpacked for LayeredFS. A opens the "
                    "card's folders to pick one.",
                    false});
    std::string start_help = "Through LayeredFS: a game runs in place of a title installed on the console, with its own code and graphics, "
                             "as on its own console (kaiHEN 20261128.1 or later; a NUP file is unpacked once for it). With the game loader: "
                             "a NUP file runs as before. A game's options can say otherwise for it. ";
    start_help += lfs.usable ? "This kaiHEN has LayeredFS." : "Now: " + lfs.why;
    rows.push_back({"Start games", start_layered ? "Through LayeredFS" : "With the game loader", start_help, true});
    rows.push_back({"Whole RomFS", whole_romfs ? "On" : "Off", kWholeHelp, true});
    rows.push_back({"Shelf", ShelfStyleName(static_cast<ShelfStyle>(style)), "How the games stand in the library. L and R change it from the library too.", true});
    rows.push_back({"Covers", covers_shown ? "Shown" : "Hidden", "Hidden, every game shows the icon its own file has.", true});
    rows.push_back({"Cases", cases ? "On" : "Off", "Covers stand as cases with a side to them, or as flat pictures.", true});
    rows.push_back({"Theme", light ? "Light" : "Dark", "", true});
    const std::string status = Covers::Status();
    rows.push_back({"Download covers", Covers::Downloading() ? "Working..." : "A",
                    status.empty() ? std::string{"From GameTDB, for the games that covers/ids.txt has a code for. Needs internet access."} : status, false});
    rows.push_back({"Receive files from a computer", "A",
                    "Games and anything else, over the local network, from the program that sends to Toronja Transfer. ZL opens it from "
                    "the library too.",
                    false});
    rows.push_back({"Most the receiver takes", CapText(transfer_kbps),
                    "A card that chokes now and then is quicker at a pace it always keeps. No limit: as fast as the card writes.", true});
    rows.push_back({"Look for games again", "A", Count(games.size(), "game", "games") + " found in the games folder.", false});
    std::size_t dups = 0;
    std::uint64_t dup_size = 0;
    for (const Game& g : games) {
        for (const Game& d : g.dups) {
            ++dups;
            dup_size += d.size;
        }
    }
    rows.push_back({"Check for duplicates", dups ? Count(dups, "file", "files") + ", " + HumanSize(dup_size) : "none",
                    "NUP, NSP and game card files of games that are unpacked already for LayeredFS (here or in nx2-layered's /nx2/), "
                    "which LayeredFS doesn't need: marked and deleted at once.",
                    false});
    return rows;
}

void App::ChangeSetting(int row, int dir, bool press) {
    switch (row) {
    case kSetFolder:
        if (press) {
            OpenPicker();
        }
        return;
    case kSetStart:
        start_layered = !start_layered;
        break;
    case kSetWhole:
        whole_romfs = !whole_romfs;
        break;
    case kSetShelf: {
        const int n = static_cast<int>(ShelfStyle::Count);
        style = (style + dir + n) % n;
        break;
    }
    case kSetCovers:
        covers_shown = !covers_shown;
        break;
    case kSetCases:
        cases = !cases;
        g_shelf_cases = cases;
        break;
    case kSetTheme:
        light = !light;
        ApplyTheme(light);
        made.clear();
        break;
    case kSetDownload:
        if (press && !Covers::StartDownload(games)) {
            Notice(Covers::Status(), true);
        }
        return;
    case kSetTransfer:
        if (press) {
            OpenTransfer();
        }
        return;
    case kSetCap: {
        // The choice at or just under what is set, then one step: a number written by hand
        // that isn't one of the choices moves to the nearest.
        const int n = static_cast<int>(std::size(kCapChoices));
        int at = 0;
        for (int k = 0; k < n; ++k) {
            if (kCapChoices[k] <= transfer_kbps) {
                at = k;
            }
        }
        if (dir < 0 && kCapChoices[at] != transfer_kbps) {
            ++at; // (so that one step down lands on the choice just under)
        }
        transfer_kbps = kCapChoices[std::clamp(at + dir, 0, n - 1)];
        break;
    }
    case kSetDups:
        if (press) {
            OpenDups();
        }
        return;
    case kSetRescan:
        if (press) {
            std::remove(OnCard(std::string{kCache} + "/library.txt").c_str());
            Rescan();
            Notice(Count(games.size(), "game", "games") + " found");
        }
        return;
    default:
        return;
    }
    settings_changed = true;
}

void App::UpdateSettings(const Input& in) {
    const int count = static_cast<int>(SettingsRows().size());
    if (in.b || in.minus) {
        Finish();
        mode = Mode::Shelf;
        return;
    }
    if (in.up && settings_cursor > 0) {
        --settings_cursor;
    }
    if (in.down && settings_cursor < count - 1) {
        ++settings_cursor;
    }
    if (in.left) {
        ChangeSetting(settings_cursor, -1, false);
    }
    if (in.right) {
        ChangeSetting(settings_cursor, 1, false);
    }
    if (in.a) {
        ChangeSetting(settings_cursor, 1, true);
    }
}

void App::OpenPicker() {
    picker_path = IsFolder(games_folder) ? games_folder : std::string{};
    if (picker_path == "/") {
        picker_path.clear();
    }
    PickerLook();
    mode = Mode::Picker;
}

void App::PickerLook() {
    picker_folders = ListFolders(picker_path);
    // (a game here may be a whole file, a file in parts, or a folder of parts)
    picker_nups = CountGames(picker_path);
    picker_cursor = 0;
}

void App::UpdatePicker(const Input& in) {
    const int count = static_cast<int>(picker_folders.size());
    if (in.up && picker_cursor > 0) {
        --picker_cursor;
    }
    if (in.down && picker_cursor < count - 1) {
        ++picker_cursor;
    }
    if (in.a && picker_cursor < count) {
        picker_path += "/" + picker_folders[picker_cursor];
        PickerLook();
        return;
    }
    if (in.b) {
        if (picker_path.empty()) {
            mode = Mode::Settings;
        } else {
            const std::size_t slash = picker_path.rfind('/');
            const std::string left = picker_path.substr(slash + 1);
            picker_path.resize(slash);
            PickerLook();
            for (std::size_t k = 0; k < picker_folders.size(); ++k) {
                if (picker_folders[k] == left) {
                    picker_cursor = static_cast<int>(k);
                }
            }
        }
        return;
    }
    if (in.x) {
        games_folder = picker_path.empty() ? "/" : picker_path;
        SaveSettings();
        Rescan();
        mode = Mode::Settings;
        Notice(Count(games.size(), "game", "games") + " found in " + games_folder);
    }
}

// ---------------------------------------------------------------------------------------------
// Files from a computer

void App::OpenTransfer() {
    transfer_back = mode == Mode::Settings ? Mode::Settings : Mode::Shelf;
    Finish();
    Platform::StartNetwork();
    Transfer::Tuning tuning;
    tuning.block_kb = transfer_block_kb;
    tuning.queue = transfer_queue;
    tuning.kbps = transfer_kbps;
    tuning.rcvbuf_kb = transfer_rcvbuf_kb;
    tuning.split_mb = transfer_split_mb;
    Transfer::Start(tuning);
    Platform::KeepAwake(true);
    transfer_files_before = Transfer::Look().files;
    transfer_seen = 0;
    transfer_speed = 0.0f;
    transfer_since = 0.0f;
    address = Platform::Address();
    address_age = 0.0f;
    mode = Mode::Transfer;
}

void App::LeaveTransfer() {
    const std::uint32_t files = Transfer::Look().files - transfer_files_before;
    Transfer::Stop();
    Platform::KeepAwake(false);
    mode = transfer_back;
    if (files != 0) {
        // A game may be among what came, or a cover.
        Rescan();
        Notice(Count(files, "file", "files") + " moved; " + Count(games.size(), "game", "games") + " in the games folder");
    }
}

void App::UpdateTransfer(const Input& in, float dt) {
    address_age += dt;
    if (address_age > 2.0f) {
        address = Platform::Address();
        address_age = 0.0f;
    }
    const Transfer::State state = Transfer::Look();
    // The pace, over about a second: what the bar moved by, smoothed.
    transfer_since += dt;
    if (!state.busy) {
        transfer_seen = 0;
        transfer_speed = 0.0f;
        transfer_since = 0.0f;
    } else if (transfer_since >= 0.25f) {
        const std::uint64_t moved = state.done >= transfer_seen ? state.done - transfer_seen : state.done;
        const float now = static_cast<float>(moved) / transfer_since;
        transfer_speed = transfer_speed == 0.0f ? now : transfer_speed + (now - transfer_speed) * 0.3f;
        transfer_seen = state.done;
        transfer_since = 0.0f;
    }
    if (in.b || in.zl) {
        if (state.busy) {
            PutQuestion(Ask::LeaveTransfer, "A file is on its way", "Leaving stops it. What has arrived of that file is deleted.", "Stop and leave",
                        "Stay", true);
        } else {
            LeaveTransfer();
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Drawing

void App::Draw(Canvas& c) {
    if (mode == Mode::Transfer) {
        // (no shelf behind this one: drawing it would take time from the threads at work)
        DrawBackdrop(c);
        DrawTransfer(c);
    } else {
        DrawShelfScreen(c);
        switch (mode) {
        case Mode::Sheet:
            DrawSheet(c);
            break;
        case Mode::Advanced:
            DrawAdvanced(c);
            break;
        case Mode::Saves:
            DrawSaves(c);
            break;
        case Mode::Settings:
            DrawSettings(c);
            break;
        case Mode::Picker:
            DrawSettings(c);
            DrawPicker(c);
            break;
        case Mode::LogViewer:
            DrawLogViewer(c);
            break;
        case Mode::Health:
            DrawHealth(c);
            break;
        case Mode::Unpack:
            DrawUnpack(c);
            break;
        case Mode::PickGame:
            DrawPickGame(c);
            break;
        case Mode::Dups:
            DrawDups(c);
            break;
        default:
            break;
        }
    }
    if (ask != Ask::None) {
        DrawAsk(c);
    }
    if (!busy.empty()) {
        DrawBusy(c);
    }
    DrawNotice(c);
}

void App::DrawBackdrop(Canvas& c) {
    FillGradientV(c, 0, 0, c.Width(), c.Height(), kColShelfTop, kColShelfHorizon);
}

void App::DrawShelfScreen(Canvas& c) {
    const int W = c.Width(), H = c.Height();
    const int count = static_cast<int>(games.size());

    ShelfView shelf;
    shelf.x = 0;
    shelf.y = 58;
    shelf.w = W;
    shelf.h = H - 58 - 164;
    shelf.style = static_cast<ShelfStyle>(style);
    shelf.position = position;
    shelf.count = count;
    shelf.flip = flip;
    shelf.time = time;

    // Backdrop: a wall that brightens towards the horizon, then a floor that takes the
    // reflections and falls away into the bottom of the screen.
    const int floor = static_cast<int>(ShelfFloorY(shelf));
    FillGradientV(c, 0, 0, W, floor, kColShelfTop, kColShelfHorizon);
    FillGradientV(c, 0, floor, W, H - floor, kColFloorNear, kColFloorFar);

    // Top line: the menu on the left, subtle host summary in the middle, library position on the right.
    font.Draw(c, 28, 40, kName, 24, kColText);
    int right_edge = W - 28;
    if (count > 0) {
        const std::string counter = std::to_string(selected + 1) + " of " + std::to_string(count);
        const int cw = font.Measure(counter, 17);
        font.Draw(c, W - 28 - cw, 38, counter, 17, kColTextDim);
        right_edge = W - 28 - cw - 28;
    }
    if (mode == Mode::Shelf) {
        if (const std::string host_line = FormatHostSummary(host); !host_line.empty()) {
            const int left_edge = 28 + font.Measure(kName, 24) + 28;
            const int room = right_edge - left_edge;
            if (room > 160) {
                const std::string shown = font.Truncate(host_line, 15, room);
                const int hw = font.Measure(shown, 15);
                const int hx = std::clamp((W - hw) / 2, left_edge, right_edge - hw);
                font.Draw(c, hx, 38, shown, 15, HostNeedsWarning(host) ? kColWarnText : kColTextDim);
            }
        }
    }

    const int radius = 30;
    const int bar_y = H - 22 - radius;
    if (count == 0) {
        const char* lines[] = {"No games here yet", nullptr, nullptr, nullptr};
        const std::string where = "Put NUP files in " + games_folder + " on the card,";
        const std::string or_else = "or pick another folder in Settings.";
        const std::string by_network = "ZL receives them from a computer, over the local network.";
        lines[1] = where.c_str();
        lines[2] = or_else.c_str();
        lines[3] = by_network.c_str();
        int y = H / 2 - 64;
        for (int k = 0; k < 4; ++k) {
            const int size = k == 0 ? 28 : 19;
            font.Draw(c, (W - font.Measure(lines[k], size)) / 2, y, lines[k], size, k == 0 ? kColText : kColTextDim);
            y += k == 0 ? 44 : 28;
        }
    } else {
        // What the shelf shows of each game: its cover when there is one and covers are shown,
        // the icon its file has otherwise. A few are decoded a frame, so a new library doesn't
        // stall the menu; what isn't ready yet shows as a case with the game's name.
        int budget = 2;
        std::vector<std::shared_ptr<const Covers::Art>> held; // (kept until the frame is drawn)
        DrawShelf(c, font, shelf, [&](int index) {
            ShelfItem item;
            Game& game = games[index];
            if (covers_shown) {
                if (auto art = Covers::Get(game, budget)) {
                    item.cover = &art->image;
                    item.full_wrap = art->full_wrap;
                    held.push_back(std::move(art));
                }
            }
            LoadIcon(game, budget);
            if (!game.icon.empty()) {
                item.icon = &game.icon;
                item.icon_size = game.icon_size;
            }
            if (!item.cover && (game.icon_tried || game.id.empty())) {
                item.cover = MadeCover(game); // (a case of its own, from its icon and its name)
            }
            item.title = game.title;
            item.publisher = game.publisher;
            item.badge = game.version;
            if (!game.version.empty()) {
                item.back_text.push_back("Version " + game.version);
            }
            if (!game.note.empty()) {
                item.back_text.push_back(game.note);
            }
            if (!game.id.empty()) {
                item.back_text.push_back("Title " + game.id);
                item.back_text.push_back("Saved data: " + (game.slot.empty() ? std::string{"default"} : game.slot));
            }
            item.back_text.push_back(game.file);
            // (a file cut in parts, for a card that takes none of 4 GB or more: the size is of them all)
            item.back_text.push_back(HumanSize(game.size) + (game.parts.size() > 1 ? " in " + std::to_string(game.parts.size()) + " parts" : ""));
            if (!game.error.empty()) {
                item.back_text.push_back("Can't be started: " + game.error);
            }
            return item;
        });

        // Title block, centred under the shelf.
        const Game& game = games[selected];
        const int text_w = W - 2 * 220;
        const std::string title = font.Truncate(game.title, 28, text_w);
        font.Draw(c, (W - font.Measure(title, 28)) / 2, H - 126, title, 28, kColText);
        std::string under = game.publisher;
        if (!game.version.empty()) {
            under += (under.empty() ? "" : "   ") + std::string{"v"} + game.version;
        }
        if (!game.slot.empty()) {
            under += (under.empty() ? "" : "   ") + std::string{"Saved data: "} + game.slot;
        }
        if (!game.error.empty()) {
            under = "Can't be started: " + game.error;
        }
        under = font.Truncate(under, 17, text_w);
        font.Draw(c, (W - font.Measure(under, 17)) / 2, H - 100, under, 17, game.error.empty() ? kColTextDim : kColError);

        if (mode == Mode::Shelf) {
            struct Pill {
                const char* hint;
                const char* label;
            };
            const Pill pills[] = {{"A", "Play"}, {"X", "Flip"}, {"Y", "Options"}, {"ZR", "Start settings"}, {"L R", "Shelf"}};
            int total = 0;
            for (const Pill& p : pills) {
                total += PillWidth(font, p.hint, p.label) + 10;
            }
            int px = (W - (total - 10)) / 2;
            for (const Pill& p : pills) {
                px += DrawPill(c, font, px, bar_y - 17, p.hint, p.label, p.hint[0] == 'A') + 10;
            }
        }
    }
    // The bar's corners: the settings and the receiver on the left, the way out on the right.
    DrawRoundButton(c, font, Icon::Gear, 26 + radius, bar_y, radius, "-", mode == Mode::Settings || mode == Mode::Picker);
    DrawRoundButton(c, font, Icon::Link, 26 + radius + 2 * radius + 22, bar_y, radius, "ZL", false);
    DrawRoundButton(c, font, Icon::Power, W - 26 - radius, bar_y, radius, "+", false);
}

const Image* App::MadeCover(Game& game) {
    if (const auto it = made.find(game.path); it != made.end()) {
        return &it->second;
    }
    constexpr int W = 320, H = 520; // (a case's own shape)
    Canvas canvas;
    canvas.Resize(W, H);
    // The case takes its colour from the icon: what the icon is, on the whole. With no icon,
    // from the name, so that two such games don't look alike.
    u32 sum[3] = {0x50, 0x58, 0x64};
    if (!game.icon.empty()) {
        u64 total[3] = {0, 0, 0};
        for (const u32 px : game.icon) {
            total[0] += px & 0xFF;
            total[1] += (px >> 8) & 0xFF;
            total[2] += (px >> 16) & 0xFF;
        }
        for (int k = 0; k < 3; ++k) {
            sum[k] = static_cast<u32>(total[k] / game.icon.size());
        }
    } else {
        u32 hash = 2166136261u;
        for (const char ch : game.title) {
            hash = (hash ^ static_cast<u8>(ch)) * 16777619u;
        }
        sum[0] = 0x40 + (hash & 0x7F);
        sum[1] = 0x40 + ((hash >> 8) & 0x7F);
        sum[2] = 0x40 + ((hash >> 16) & 0x7F);
    }
    const u32 base = MakeColor(static_cast<u8>(sum[0]), static_cast<u8>(sum[1]), static_cast<u8>(sum[2]));
    FillGradientV(canvas, 0, 0, W, H, MixColor(base, MakeColor(0, 0, 0), 0.30f), MixColor(base, MakeColor(0, 0, 0), 0.78f));
    constexpr int side = 256, top = 40;
    if (!game.icon.empty()) {
        canvas.BlitIcon(game.icon, game.icon_size, (W - side) / 2, top, side);
    } else {
        FillDisc(canvas, W / 2.0f, top + side / 2.0f, side * 0.42f, MixColor(base, MakeColor(255, 255, 255), 0.18f));
        const std::string initial = game.title.substr(0, game.title.empty() ? 0 : 1);
        font.Draw(canvas, (W - font.Measure(initial, 120)) / 2, top + side / 2 + 42, initial, 120, MakeColor(255, 255, 255));
    }
    std::vector<std::string> lines = WrapLines(font, game.title, 27, W - 40);
    if (lines.size() > 3) {
        lines.resize(3);
        lines.back() = font.Truncate(lines.back() + " ...", 27, W - 40);
    }
    int y = top + side + 54;
    for (const std::string& line : lines) {
        font.Draw(canvas, (W - font.Measure(line, 27)) / 2, y, line, 27, MakeColor(255, 255, 255));
        y += 34;
    }
    const std::string publisher = font.Truncate(game.publisher, 16, W - 40);
    font.Draw(canvas, (W - font.Measure(publisher, 16)) / 2, H - 26, publisher, 16, MakeColor(255, 255, 255, 0xB0));
    Image image;
    image.w = W;
    image.h = H;
    image.px.assign(canvas.Data(), canvas.Data() + static_cast<std::size_t>(W) * H);
    return &made.emplace(game.path, std::move(image)).first->second;
}

void App::DrawRows(Canvas& c, int x, int y, int w, const std::vector<Row>& rows, int cursor, int visible) {
    const int count = static_cast<int>(rows.size());
    if (visible <= 0 || visible > count) {
        visible = count;
    }
    const int first = std::clamp(cursor - visible / 2, 0, count - visible);
    for (int k = 0; k < visible; ++k) {
        const int index = first + k;
        const Row& row = rows[index];
        const int ry = y + k * (kRowH + kRowGap);
        const bool focused = index == cursor;
        if (focused) {
            DrawFocusRing(c, x, ry, w, kRowH, 10, time, kColSurfaceHi);
        } else {
            c.FillRoundRect(x, ry, w, kRowH, 10, kColSurface);
        }
        int lx = x + 22;
        if (row.check) {
            DrawIcon(c, Icon::Check, lx + 9.0f, ry + kRowH / 2.0f, 20.0f, kColAccent);
            lx += 30;
        }
        const int value_w = font.Measure(row.value, 19);
        const int side = row.arrows ? 64 : 22;
        // The label has what the value leaves; a value that would leave too little is cut from its front.
        const int label_room = std::max(160, w - (lx - x) - 40 - side - std::min(value_w, w / 2));
        const std::string label = font.Truncate(row.label, 19, label_room);
        font.Draw(c, lx, CenterBaseline(ry, kRowH, 19), label, 19, kColText);
        const int room = w - (lx - x) - font.Measure(label, 19) - 40 - side;
        const std::string value = font.TruncateFront(row.value, 19, std::max(60, room));
        const int vw = font.Measure(value, 19);
        int vx = x + w - 22 - vw;
        if (row.arrows) {
            vx -= 30;
            const u32 arrow = focused ? kColText : kColTextDim;
            font.Draw(c, vx - 26, CenterBaseline(ry, kRowH, 19), "<", 19, arrow);
            font.Draw(c, x + w - 22 - font.Measure(">", 19), CenterBaseline(ry, kRowH, 19), ">", 19, arrow);
        }
        font.Draw(c, vx, CenterBaseline(ry, kRowH, 19), value, 19, kColAccent);
    }
    if (visible < count) {
        // More rows than fit: a bar at the right says where in the list we are.
        const int track_h = visible * (kRowH + kRowGap) - kRowGap;
        const int thumb_h = std::max(24, track_h * visible / count);
        const int thumb_y = y + (track_h - thumb_h) * first / (count - visible);
        c.FillRoundRect(x + w + 9, y, 4, track_h, 2, kColSurface);
        c.FillRoundRect(x + w + 9, thumb_y, 4, thumb_h, 2, kColTextDim);
    }
}

void App::DrawHelp(Canvas& c, int x, int y, int w, const std::string& text) {
    for (const std::string& line : WrapLines(font, text, 16, w)) {
        font.Draw(c, x, y, line, 16, kColTextDim);
        y += 21;
    }
}

void App::DrawHints(Canvas& c, const std::vector<std::pair<const char*, const char*>>& hints) {
    int total = 0;
    for (const auto& [hint, label] : hints) {
        total += PillWidth(font, hint, label) + 10;
    }
    int px = (c.Width() - (total - 10)) / 2;
    const int y = c.Height() - 22 - 30 - 17;
    for (const auto& [hint, label] : hints) {
        px += DrawPill(c, font, px, y, hint, label, false) + 10;
    }
}

void App::DrawGameHead(Canvas& c, int x, int y, int w, const Game& game, const char* section) {
    c.FillRoundRect(x, y, w, 96, 16, kColRail);
    c.FillRect(x, y + 80, w, 16, kColRail);
    c.FillRect(x, y + 96, w, 1, kColLine);
    // The game: its icon, its name, and what the file says of it (or which of its pages this is).
    int tx = x + 28;
    if (!game.icon.empty()) {
        c.BlitIcon(game.icon, game.icon_size, x + 24, y + 16, 64);
        tx = x + 24 + 64 + 18;
    }
    font.Draw(c, tx, y + 44, font.Truncate(game.title, 26, x + w - 28 - tx), 26, kColText);
    std::string under = section ? section : game.publisher;
    if (!section) {
        for (const std::string& more : {game.version.empty() ? std::string{} : "v" + game.version, game.note}) {
            if (!more.empty()) {
                under += (under.empty() ? "" : "   ") + more;
            }
        }
    }
    font.Draw(c, tx, y + 72, font.Truncate(under, 17, x + w - 28 - tx), 17, section ? kColAccent : kColTextDim);
}

void App::DrawSheet(Canvas& c) {
    const Game* game = Selected();
    if (!game) {
        return;
    }
    Dim(c);
    const int W = c.Width();
    const int w = 860, x = (W - w) / 2, y = 26, h = 610;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    DrawGameHead(c, x, y, w, *game, sheet_layered ? "Start settings (LayeredFS)" : nullptr);

    const std::vector<Row> rows = SheetRows();
    int top = y + 96 + 12;
    const bool warn = HostNeedsWarning(host);
    if (warn && !sheet_layered) {
        top += DrawBanner(c, font, x + 28, top, w - 56, HostWarningTitle(host), HostWarningBody(host)) + 10;
    }
    if (sheet_layered) {
        // the screen before the start: what it would do, its warnings first (nx2-layered's)
        const auto kb = [](std::uint64_t b) { return std::to_string(b >> 10) + " KB"; };
        std::string head, body;
        if (!lfs.usable) {
            head = "This kaiHEN can't start it", body = lfs.why;
        } else if (!preview.ok) {
            head = "No title to run it in place of", body = preview.why;
        } else if (preview.small == 1) {
            head = "The title's save is smaller than the game's";
            body = preview.name + "'s save (" + kb(preview.save) + ", journal " + kb(preview.journal) + ") is smaller than this game asks for (" +
                   kb(preview.need) + ", journal " + kb(preview.need_journal) + (preview.note == 1 ? ", as taken from its saves on the card" : "") +
                   "): the game may close when it saves. Y enlarges it (it asks first); + starts it all the same; or choose another title.";
        } else if (preview.small == 2) {
            head = "How large a save this game needs isn't known";
            body = "Its files have no control data, and it has no saves on the card yet. It saves into " + preview.name + "'s" +
                   (preview.save ? " (" + kb(preview.save) + ", journal " + kb(preview.journal) + ")" : std::string{}) +
                   ": if that is too small, the game closes with an error when it saves. Y enlarges it to " +
                   std::to_string(preview.need >> 20) + " MB, journal " + std::to_string(preview.need_journal >> 20) +
                   " MB, which most games fit in (it asks first); + starts it all the same; or choose a title with a larger save.";
        } else if (!preview.services.empty()) {
            head = "The title doesn't allow services this game uses";
            body = preview.name + " doesn't allow: " + preview.services + ". The game runs with that title's permissions, so it is "
                   "refused them, and it may close with an error when it uses one (ngc:u, for one, checks a name as it is entered). "
                   "+ starts it all the same; or choose another title.";
        } else if (preview.bits_unknown) {
            head = "Is that title a 32-bit game?";
            body = "Whether " + preview.name + " is 32-bit can't be read on this console. This game is 32-bit, and in place of a 64-bit "
                   "title the console closes it with an error as it starts (nothing is damaged). Start asks once more.";
        }
        if (!head.empty()) {
            top += DrawBanner(c, font, x + 28, top, w - 56, head, body) + 10;
        } else {
            const std::string line = preview.self ? "The same game is installed: it runs in place of itself. Recommended: the console's saves."
                                     : (preview.random ? "At random, for example: " : "Runs in place of: ") + preview.name +
                                           (game->kind == 4 || game->kind == 1
                                                ? (preview.bits == 64 ? " (64-bit)" : preview.bits == 32 ? " (32-bit)" : " (32/64-bit not read)")
                                                : "") +
                                           (preview.card_out ? " (its game card isn't in: it is set up, then started from HOME)" : "");
            font.Draw(c, x + 34, top + 18, font.Truncate(line, 16, w - 68), 16, preview.self ? kColAccent : kColTextDim);
            top += 32;
        }
    }
    // (as many rows as fit above the help's two lines and the facts at the bottom; the rest scroll)
    const int bottom = sheet_layered ? y + h - 14 : y + h - 124; // (the screen before a start has no facts at the bottom)
    const int visible = std::max(3, (bottom - top - 58) / (kRowH + kRowGap));
    DrawRows(c, x + 28, top, w - 56, rows, sheet_cursor, visible);
    const int shown = visible > 0 ? std::min(static_cast<int>(rows.size()), visible) : static_cast<int>(rows.size());
    if (sheet_cursor < static_cast<int>(rows.size())) {
        DrawHelp(c, x + 34, top + shown * (kRowH + kRowGap) + 12, w - 68, rows[sheet_cursor].help);
    }

    const int id = sheet_cursor < static_cast<int>(rows.size()) ? rows[sheet_cursor].id : -1;
    const bool opens = id == kSheetSaves || id == kSheetAdvanced || id == kSheetViewLog;
    if (sheet_layered && preview.ok && preview.small) {
        DrawHints(c, {opens ? std::pair{"A", "Open"} : std::pair{"< >", "Change"}, {"+", "Start"}, {"Y", "Enlarge its save"}, {"B", "Back"}});
        return;
    }
    if (sheet_layered) {
        DrawHints(c, {id == kSheetGo ? std::pair{"A", "Start"} : opens ? std::pair{"A", "Open"} : std::pair{"< >", "Change"}, {"+", "Start"},
                      {"B", "Back"}});
        return;
    }
    // Where the game's things are on the card.
    c.FillRect(x + 28, y + h - 124, w - 56, 1, kColLine);
    const std::string folder = game->Folder();
    const bool has_crash = Exists(folder + "/crash.txt");
    const auto there = [&](const std::string& path, const char* yes, const char* no) {
        return path + "   " + (Exists(path) ? yes : no);
    };
    const std::pair<const char*, std::string> facts[] = {
        {"Folder", folder + "/"},
        {"Log", there(folder + "/log.txt", "", "(none yet)")},
        {"Crash report", there(folder + "/crash.txt", "(a run ended badly: the file to send with a report)", "(none)")},
        {"Saved data", there(SlotDir(*game, SlotInUse()), "", "(none yet)")},
        {"File", game->path + "   " + HumanSize(game->size)},
    };
    int fy = y + h - 102;
    for (int k = 0; k < 5; ++k) {
        const auto& [label, value] = facts[k];
        font.Draw(c, x + 34, fy, label, 15, kColTextDim);
        const u32 val_col = (k == 2 && has_crash) ? kColWarnText : kColText;
        font.Draw(c, x + 34 + 130, fy, font.TruncateFront(value, 15, w - 68 - 130), 15, val_col);
        fy += 22;
    }
    DrawHints(c, {opens ? std::pair{"A", "Open"} : std::pair{"< >", "Change"}, {"X", "Check file"}, {"B", "Back"}});
}

void App::DrawHealth(Canvas& c) {
    const Game* game = Selected();
    if (!game) {
        return;
    }
    Dim(c);
    const int W = c.Width();
    const int w = 860, x = (W - w) / 2, y = 40, h = 590;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    DrawGameHead(c, x, y, w, *game, "Container check");

    int top = y + 96 + 18;
    const Nup::HealthReport& r = health_report;
    if (r.status == Nup::HealthStatus::Ok) {
        c.FillRoundRect(x + 28, top, w - 56, 66, 10, kColSurface);
        DrawIcon(c, Icon::Check, x + 56.0f, top + 33.0f, 26.0f, kColAccent);
        font.Draw(c, x + 84, top + 30, r.summary, 19, kColText);
        font.Draw(c, x + 84, top + 53, "All referenced tables and file data are present on the card.", 15, kColTextDim);
        top += 66 + 18;
    } else {
        const std::string banner_text = !r.issues.empty() ? r.issues.front() : r.advice;
        top += DrawBanner(c, font, x + 28, top, w - 56, r.summary, banner_text) + 18;
    }

    // Structured container facts.
    std::vector<std::pair<const char*, std::string>> facts;
    std::string container_val = Nup::FormatBytes(r.total_size);
    if (r.parts > 1) {
        container_val += " in " + std::to_string(r.parts) + " parts";
        if (r.mismatched_part > 0) {
            container_val += " (part " + std::to_string(r.mismatched_part) + " size differs)";
        }
    } else if (r.parts == 1) {
        container_val += " (single file)";
    }
    facts.push_back({"Container", container_val});

    if (r.packages > 0) {
        facts.push_back({"Contents", Count(r.packages, "package", "packages") + ", " +
                                         Count(static_cast<std::size_t>(r.dirs), "folder", "folders") + ", " +
                                         Count(static_cast<std::size_t>(r.files), "file", "files")});
    }

    if (r.furthest_data > 0) {
        std::string reach = Nup::FormatBytes(r.furthest_data) + " of " + Nup::FormatBytes(r.total_size);
        reach += r.missing_bytes > 0 ? "   (" + Nup::FormatBytes(r.missing_bytes) + " missing)" : "   (complete)";
        facts.push_back({"Data reach", reach});
    }

    if (r.packages > 0) {
        std::string comp;
        if (r.files == 0) {
            comp = "No file entries";
        } else if (r.zstd_files == 0 && r.unknown_codec_files == 0) {
            comp = "None (" + Count(static_cast<std::size_t>(r.raw_files), "file", "files") + " stored)";
        } else {
            comp = Count(static_cast<std::size_t>(r.zstd_files), "Zstd file", "Zstd files") + " (" +
                   Nup::FormatBytes(r.zstd_packed_bytes) + " -> " + Nup::FormatBytes(r.zstd_unpacked_bytes) + ")";
            if (r.raw_files > 0) {
                comp += ", " + std::to_string(r.raw_files) + " stored";
            }
        }
        facts.push_back({"Compression", comp});
    }

    if (r.zstd_files > 0) {
        std::string largest = Nup::FormatBytes(r.largest_zstd_unpacked) + " unpacked (" +
                              Nup::FormatBytes(r.largest_zstd_packed) + " packed)";
        if (!r.largest_zstd_name.empty()) {
            largest += "   " + r.largest_zstd_name;
        }
        facts.push_back({"Largest Zstd", largest});
    }

    for (const auto& [label, value] : facts) {
        font.Draw(c, x + 34, top + 16, label, 16, kColTextDim);
        font.Draw(c, x + 34 + 140, top + 16, font.Truncate(value, 16, w - 68 - 140), 16, kColText);
        top += 28;
    }

    // Extra issues and actionable advice, clipped cleanly above the card footer.
    const int footer_limit = y + h - 46;
    if (!r.advice.empty() || r.issues.size() > 1) {
        top += 10;
        if (top + 24 < footer_limit) {
            c.FillRect(x + 28, top, w - 56, 1, kColLine);
            top += 24;
            for (std::size_t k = 1; k < r.issues.size() && top < footer_limit; ++k) {
                for (const std::string& line : WrapLines(font, "- " + r.issues[k], 16, w - 68)) {
                    if (top >= footer_limit) {
                        break;
                    }
                    font.Draw(c, x + 34, top, line, 16, kColWarnText);
                    top += 21;
                }
            }
            if (!r.advice.empty() && top < footer_limit) {
                for (const std::string& line : WrapLines(font, r.advice, 16, w - 68)) {
                    if (top >= footer_limit) {
                        break;
                    }
                    font.Draw(c, x + 34, top, line, 16, kColTextDim);
                    top += 21;
                }
            }
        }
    }

    font.Draw(c, x + 34, y + h - 22, font.TruncateFront(game->path, 16, w - 68), 16, kColTextDim);
    DrawHints(c, {{"B", "Back"}});
}

void App::DrawAdvanced(Canvas& c) {
    const Game* game = Selected();
    if (!game) {
        return;
    }
    Dim(c);
    const int W = c.Width();
    const int w = 860, x = (W - w) / 2, y = 40, h = 590;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    DrawGameHead(c, x, y, w, *game, "Advanced options");
    int top = y + 96 + 18;
    top += DrawBanner(c, font, x + 28, top, w - 56, "These can keep a game from starting",
                      "Change them only if you know what they do. A game that no longer starts is put right by setting both back to "
                      "automatic.") +
           18;
    const std::vector<Row> rows = AdvancedRows();
    DrawRows(c, x + 28, top, w - 56, rows, advanced_cursor);
    DrawHelp(c, x + 34, top + static_cast<int>(rows.size()) * (kRowH + kRowGap) + 12, w - 68, rows[advanced_cursor].help);
    font.Draw(c, x + 34, y + h - 24, font.TruncateFront("Written to " + game->Folder() + "/game.cfg", 16, w - 68), 16, kColTextDim);
    DrawHints(c, {{"< >", "Change"}, {"X", "Automatic"}, {"B", "Back"}});
}

void App::DrawSaves(Canvas& c) {
    const Game* game = Selected();
    if (!game) {
        return;
    }
    Dim(c);
    const int W = c.Width();
    const int w = 860, x = (W - w) / 2, y = 40, h = 590;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    DrawGameHead(c, x, y, w, *game, "Saved data");
    const std::vector<Row> rows = SaveRows();
    const int rows_y = y + 96 + 18;
    DrawRows(c, x + 28, rows_y, w - 56, rows, saves_cursor, kSavesVisible);
    const int shown = std::min(static_cast<int>(rows.size()), kSavesVisible);
    if (saves_cursor < static_cast<int>(rows.size())) {
        DrawHelp(c, x + 34, rows_y + shown * (kRowH + kRowGap) + 12, w - 68, rows[saves_cursor].help);
    }
    font.Draw(c, x + 34, y + h - 24, "The slot in use is the one the game reads and writes the next time it runs.", 16, kColTextDim);
    if (saves_cursor < static_cast<int>(save_slots.size())) {
        DrawHints(c, {{"A", "Use this slot"}, {"X", "Delete"}, {"B", "Back"}});
    } else {
        DrawHints(c, {{"A", "Make it"}, {"B", "Back"}});
    }
}

void App::DrawSettings(Canvas& c) {
    Dim(c);
    const int W = c.Width();
    const int w = 860, x = (W - w) / 2, y = 30, h = 598;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    font.Draw(c, x + 28, y + 46, "Settings", 26, kColText);
    const std::string version = std::string{kName} + " " + kVersion;
    font.Draw(c, x + w - 28 - font.Measure(version, 16), y + 44, version, 16, kColTextDim);
    c.FillRect(x + 28, y + 64, w - 56, 1, kColLine);

    const std::vector<Row> rows = SettingsRows();
    const int rows_y = y + 76;
    DrawRows(c, x + 28, rows_y, w - 56, rows, mode == Mode::Settings ? settings_cursor : -1, kSettingsVisible);
    if (settings_cursor < static_cast<int>(rows.size())) {
        DrawHelp(c, x + 34, rows_y + kSettingsVisible * (kRowH + kRowGap) + 14, w - 68, rows[settings_cursor].help);
    }
    if (const std::string host_line = FormatHostSummary(host); !host_line.empty()) {
        font.Draw(c, x + 34, y + h - 38, font.Truncate(host_line, 15, w - 68), 15, HostNeedsWarning(host) ? kColWarnText : kColTextDim);
    }
    const std::string loader = std::string{"Game loader   "} + kGameNro + (Exists(kGameNro) ? "" : "   (NOT THERE: games can't be started)");
    font.Draw(c, x + 34, y + h - 16, font.TruncateFront(loader, 15, w - 68), 15, Exists(kGameNro) ? kColTextDim : kColError);
    if (mode == Mode::Settings) {
        DrawHints(c, {{"< >", "Change"}, {"A", "Open"}, {"B", "Back"}});
    }
}

void App::DrawPicker(Canvas& c) {
    Dim(c);
    const int W = c.Width();
    const int w = 760, x = (W - w) / 2, y = 60, h = 540;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    font.Draw(c, x + 28, y + 44, "Games folder", 24, kColText);
    const std::string here = picker_path.empty() ? "/" : picker_path;
    font.Draw(c, x + 28, y + 74, font.TruncateFront(here, 18, w - 56), 18, kColAccent);
    const std::string found = Count(static_cast<std::size_t>(picker_nups), "game here", "games here");
    font.Draw(c, x + w - 28 - font.Measure(found, 16), y + 44, found, 16, picker_nups ? kColText : kColTextDim);
    c.FillRect(x + 28, y + 90, w - 56, 1, kColLine);

    const int count = static_cast<int>(picker_folders.size());
    const int first = std::clamp(picker_cursor - kPickerRows / 2, 0, std::max(0, count - kPickerRows));
    const int row_h = 44;
    for (int k = 0; k < kPickerRows && first + k < count; ++k) {
        const int index = first + k;
        const int ry = y + 104 + k * (row_h + 6);
        if (index == picker_cursor) {
            DrawFocusRing(c, x + 28, ry, w - 56, row_h, 9, time, kColSurfaceHi);
        } else {
            c.FillRoundRect(x + 28, ry, w - 56, row_h, 9, kColSurface);
        }
        font.Draw(c, x + 50, CenterBaseline(ry, row_h, 18), font.Truncate(picker_folders[index], 18, w - 120), 18, kColText);
    }
    if (count == 0) {
        font.Draw(c, x + 34, y + 140, "No folders in this one.", 18, kColTextDim);
    } else if (count > kPickerRows) {
        const std::string more = std::to_string(picker_cursor + 1) + " of " + std::to_string(count);
        font.Draw(c, x + w - 28 - font.Measure(more, 15), y + h - 18, more, 15, kColTextDim);
    }
    DrawHints(c, {{"A", "Open"}, {"X", "Use this folder"}, {"B", picker_path.empty() ? "Cancel" : "Up"}});
}

void App::DrawTransfer(Canvas& c) {
    const Transfer::State state = Transfer::Look();
    const int W = c.Width();
    const int w = 1140, x = (W - w) / 2, y = 30, h = 600;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    font.Draw(c, x + 28, y + 46, "Receive files from a computer", 26, kColText);
    const std::string version = std::string{kName} + " " + kVersion;
    font.Draw(c, x + w - 28 - font.Measure(version, 16), y + 44, version, 16, kColTextDim);
    c.FillRect(x + 28, y + 64, w - 56, 1, kColLine);

    // Where to send: the one thing the person at the computer has to read off this screen.
    if (address.empty()) {
        font.Draw(c, x + 28, y + 118, "This console is on no network", 30, kColError);
        font.Draw(c, x + 28, y + 150, "Connect it to one in the console's settings: its address then shows here.", 17, kColTextDim);
    } else {
        font.Draw(c, x + 28, y + 92, "Send to", 16, kColTextDim);
        font.Draw(c, x + 28, y + 140, address, 44, kColAccent);
        const int after = x + 28 + font.Measure(address, 44) + 18;
        font.Draw(c, after, y + 140, "port " + std::to_string(Transfer::kPort), 20, kColTextDim);
        const char* how[] = {"The program that sends to Toronja Transfer sends here:", "the same port, the same commands."};
        for (int k = 0; k < 2; ++k) {
            font.Draw(c, x + w - 28 - font.Measure(how[k], 16), y + 112 + k * 22, how[k], 16, kColTextDim);
        }
    }

    // What is happening.
    std::string doing = !state.running ? "Not listening" : !state.listening ? "Opening the port..." : "Waiting for a computer...";
    if (state.busy) {
        doing = state.current;
    } else if (state.connected) {
        doing = "A computer is connected";
    }
    font.Draw(c, x + 28, y + 196, font.TruncateFront(doing, 20, w - 56), 20, kColText);
    const int bar_x = x + 28, bar_y = y + 212, bar_w = w - 56, bar_h = 16;
    c.FillRoundRect(bar_x, bar_y, bar_w, bar_h, bar_h / 2, kColSurface);
    if (state.busy && state.total > 0) {
        const double part = std::min(1.0, static_cast<double>(state.done) / static_cast<double>(state.total));
        const int filled = std::max(bar_h, static_cast<int>(bar_w * part));
        c.FillRoundRect(bar_x, bar_y, filled, bar_h, bar_h / 2, kColAccent);
        const std::string amount = HumanSize(state.done) + " of " + HumanSize(state.total) + "   " + std::to_string(static_cast<int>(part * 100)) + "%";
        font.Draw(c, bar_x, bar_y + 42, amount, 17, kColText);
        const std::string pace = Megabytes(transfer_speed) + "/s";
        font.Draw(c, bar_x + bar_w - font.Measure(pace, 17), bar_y + 42, pace, 17, kColText);
        // How many blocks wait for the card: full means the card is what holds the pace.
        const std::string waiting = "Waiting for the card: " + std::to_string(state.queue_now) + " of " + std::to_string(state.queue_size) + " blocks";
        const int mid = bar_x + (bar_w - font.Measure(waiting, 16)) / 2;
        font.Draw(c, mid, bar_y + 42, waiting, 16, kColTextDim);
    }

    // The session, and how the receiver is set.
    const std::string session = "Since the menu was opened: " + Count(state.files, "file", "files") + ", " + HumanSize(state.bytes);
    font.Draw(c, x + 28, y + 292, session, 16, kColTextDim);
    const std::string set = "Blocks of " + std::to_string(transfer_block_kb) + " KB, a queue of " + std::to_string(transfer_queue) + ", " +
                            (transfer_kbps > 0 ? "at most " + CapText(transfer_kbps) : std::string{"no limit"});
    font.Draw(c, x + w - 28 - font.Measure(set, 16), y + 292, set, 16, kColTextDim);
    c.FillRect(x + 28, y + 306, w - 56, 1, kColLine);

    int ly = y + 334;
    for (const std::string& line : state.lines) {
        font.Draw(c, x + 28, ly, font.Truncate(line, 15, w - 56), 15, kColText);
        ly += 25;
    }
    font.Draw(c, x + 28, y + h - 20, "Every large file's figures are kept in /ns2LOAD/transfer.log; the receiver's numbers are in /ns2LOAD/menu.cfg.", 15,
              kColTextDim);
    DrawHints(c, {{"B", "Back"}});
}

void App::DrawLogViewer(Canvas& c) {
    const Game* game = Selected();
    if (!game) {
        return;
    }
    Dim(c);
    const int W = c.Width();
    const int w = 1140, x = (W - w) / 2, y = 30, h = 600;
    c.FillRoundRect(x, y, w, h, 16, kColBg);

    int tx = x + 28;
    if (log_is_crash) {
        DrawIcon(c, Icon::Warning, x + 42.0f, y + 36.0f, 24.0f, kColWarnText);
        tx += 34;
    }
    const char* title = log_is_crash ? "Crash report" : "Last log";
    font.Draw(c, tx, y + 46, title, 26, kColText);

    const std::string meta = game->title + " \xC2\xB7 " + (log_is_crash ? "crash.txt" : "log.txt") +
                             (log_preview.ok ? " \xC2\xB7 " + HumanSize(log_preview.file_size) : "");
    const int meta_room = w - (tx - x) - font.Measure(title, 26) - 56;
    if (meta_room > 120) {
        const std::string shown_meta = font.Truncate(meta, 15, meta_room);
        font.Draw(c, x + w - 28 - font.Measure(shown_meta, 15), y + 44, shown_meta, 15, kColTextDim);
    }
    c.FillRect(x + 28, y + 64, w - 56, 1, kColLine);

    const int pane_x = x + 24, pane_y = y + 76, pane_w = w - 48, pane_h = h - 118;
    c.FillRoundRect(pane_x, pane_y, pane_w, pane_h, 10, kColSurface);

    const int total = static_cast<int>(log_wrapped.size());
    if (!log_preview.ok) {
        font.Draw(c, pane_x + 20, pane_y + 42, log_preview.error, 17, kColError);
    } else if (log_preview.empty || total == 0) {
        font.Draw(c, pane_x + 20, pane_y + 42, "This file is empty.", 17, kColTextDim);
    } else {
        const int line_w = pane_w - 48;
        int ly = pane_y + 28;
        for (int k = 0; k < kLogVisible && log_scroll + k < total; ++k) {
            const std::string& line = log_wrapped[log_scroll + k];
            if (!line.empty()) {
                u32 col = kColText;
                if (line.rfind("--- ", 0) == 0) {
                    col = kColAccent;
                } else if (log_is_crash && (line.rfind("ended:", 0) == 0 || line.rfind("console's record:", 0) == 0)) {
                    col = kColWarnText;
                }
                font.Draw(c, pane_x + 16, ly, font.Truncate(line, 15, line_w), 15, col);
            }
            ly += 21;
        }
        if (total > kLogVisible) {
            const int track_h = pane_h - 24;
            const int thumb_h = std::max(24, track_h * kLogVisible / total);
            const int max_scroll = std::max(1, total - kLogVisible);
            const int thumb_y = pane_y + 12 + (track_h - thumb_h) * log_scroll / max_scroll;
            c.FillRoundRect(pane_x + pane_w - 12, pane_y + 12, 4, track_h, 2, kColBg);
            c.FillRoundRect(pane_x + pane_w - 12, thumb_y, 4, thumb_h, 2, kColTextDim);
        }
    }

    const std::string footer_left = log_card_path + (log_preview.truncated ? "   (header + last 120 lines)" : "");
    std::string footer_right;
    if (log_preview.ok && total > 0) {
        const int first_line = log_scroll + 1;
        const int last_line = std::min(total, log_scroll + kLogVisible);
        footer_right = "Lines " + std::to_string(first_line) + "-" + std::to_string(last_line) + " of " + std::to_string(total);
    }
    const int right_w = footer_right.empty() ? 0 : font.Measure(footer_right, 15) + 24;
    font.Draw(c, x + 28, y + h - 16, font.TruncateFront(footer_left, 15, w - 56 - right_w), 15, kColTextDim);
    if (!footer_right.empty()) {
        font.Draw(c, x + w - 28 - font.Measure(footer_right, 15), y + h - 16, footer_right, 15, kColTextDim);
    }

    std::vector<std::pair<const char*, const char*>> hints = {{"Up Down", "Scroll"}, {"L R", "Page"}};
    if (log_can_switch) {
        hints.push_back({"X", log_is_crash ? "Last log" : "Crash report"});
    }
    hints.push_back({"B", "Back"});
    DrawHints(c, hints);
}

void App::DrawAsk(Canvas& c) {
    Dim(c);
    const int W = c.Width(), H = c.Height();
    const int w = 680;
    const std::vector<std::string> lines = WrapLines(font, ask_text, 18, w - 64);
    const int h = 84 + static_cast<int>(lines.size()) * 25 + 76;
    const int x = (W - w) / 2, y = (H - h) / 2;
    c.FillRoundRect(x - 2, y - 2, w + 4, h + 4, 18, ask_warning ? kColWarnText : kColLine);
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    int tx = x + 32;
    if (ask_warning) {
        DrawIcon(c, Icon::Warning, x + 46.0f, y + 44.0f, 28.0f, kColWarnText);
        tx += 38;
    }
    font.Draw(c, tx, y + 54, font.Truncate(ask_title, 24, x + w - 32 - tx), 24, ask_warning ? kColWarnText : kColText);
    int ty = y + 94;
    for (const std::string& line : lines) {
        font.Draw(c, x + 32, ty, line, 18, kColText);
        ty += 25;
    }
    int total = PillWidth(font, "B", ask_no);
    if (!ask_yes.empty()) {
        total += PillWidth(font, "A", ask_yes) + 12;
    }
    if (!ask_x.empty()) {
        total += PillWidth(font, "X", ask_x) + 12;
    }
    int px = x + (w - total) / 2;
    if (!ask_yes.empty()) {
        px += DrawPill(c, font, px, y + h - 56, "A", ask_yes, true) + 12;
    }
    if (!ask_x.empty()) {
        px += DrawPill(c, font, px, y + h - 56, "X", ask_x, ask_yes.empty()) + 12;
    }
    DrawPill(c, font, px, y + h - 56, "B", ask_no, false);
}

void App::DrawUnpack(Canvas& c) {
    Dim(c);
    const int W = c.Width();
    const int w = 860, x = (W - w) / 2, y = 150, h = 330;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    DrawGameHead(c, x, y, w, unpacking, "Unpacking for LayeredFS");
    const Extract::Progress p = Extract::Look();
    const double part = p.total ? std::min(1.0, static_cast<double>(p.done) / static_cast<double>(p.total)) : 0.0;
    int ty = y + 96 + 46;
    font.Draw(c, x + 34, ty, font.Truncate(p.stage, 20, w - 68), 20, kColText);
    ty += 26;
    const int bx = x + 34, bw = w - 68;
    c.FillRoundRect(bx, ty, bw, 14, 7, kColRail);
    if (part > 0.0) {
        c.FillRoundRect(bx, ty, std::max(14, static_cast<int>(bw * part)), 14, 7, kColAccent);
    }
    ty += 44;
    const float seconds = time - unpack_since;
    std::string said = HumanSize(p.done) + " of " + HumanSize(p.total);
    if (seconds > 2.0f && p.done) {
        const double rate = static_cast<double>(p.done) / seconds;
        said += "   " + Megabytes(rate) + "/s";
        if (part > 0.02 && part < 1.0) {
            const int left = static_cast<int>(static_cast<double>(p.total - std::min(p.total, p.done)) / rate);
            said += "   about " + (left >= 60 ? std::to_string(left / 60) + " min" : std::to_string(left) + " s") + " left";
        }
    }
    font.Draw(c, x + 34, ty, said, 17, kColTextDim);
    ty += 30;
    font.Draw(c, x + 34, ty, font.TruncateFront(unpack_into + "/", 15, w - 68), 15, kColTextDim);
    DrawHints(c, {{"B", "Stop"}});
}

void App::DrawBusy(Canvas& c) {
    Dim(c);
    const int size = 22;
    const std::string text = font.Truncate(busy, size, c.Width() - 200);
    const int w = font.Measure(text, size) + 80, h = 90;
    const int x = (c.Width() - w) / 2, y = (c.Height() - h) / 2;
    c.FillRoundRect(x, y, w, h, 16, kColBg);
    font.Draw(c, x + 40, CenterBaseline(y, h, size), text, size, kColText);
}

void App::DrawNotice(Canvas& c) {
    if (notice_left <= 0.0f || notice.empty()) {
        return;
    }
    const int size = 18;
    const std::string text = font.Truncate(notice, size, c.Width() - 160);
    const int w = font.Measure(text, size) + 44, h = 44;
    // Under the top line on the shelf; over the bar of buttons when a panel is up (which has the top).
    const int x = (c.Width() - w) / 2, y = mode == Mode::Shelf ? 66 : c.Height() - 22 - 30 - 22;
    c.FillRoundRect(x, y, w, h, h / 2, notice_error ? kColWarnBg : kColSurfaceHi);
    font.Draw(c, x + 22, CenterBaseline(y, h, size), text, size, notice_error ? kColWarnText : kColText);
}

} // namespace Flow
