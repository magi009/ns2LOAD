// SPDX-License-Identifier: GPL-2.0-or-later

// The menu itself: the shelf of games, a game's options and its slots of saved data, the menu's
// settings, and the screen that brings files to the card from a computer. It draws on a plain canvas and is told what was pressed, so the same
// code runs on the console and renders the previews on a PC.

#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "diagnostics.h"
#include "extract.h"
#include "library.h"
#include "nup_health.h"
#include "platform.h"

namespace Flow {

inline constexpr const char* kVersion = "0.3.2";

/// What was pressed since the last frame (a direction held repeats: the caller sees to it).
struct Input {
    bool a{}, b{}, x{}, y{};
    bool l{}, r{}, zl{}, zr{};
    bool plus{}, minus{};
    bool up{}, down{}, left{}, right{};
};

/// What the menu asks of its caller after a frame.
struct Request {
    enum class Kind { None, Exit, Launch } kind{Kind::None};
    std::string nup;  // Launch: the container, as a path of the card (Game::path: of one in parts, the first part or their folder).
    std::string room; // Launch: game.cfg's "room" (MB), which the loader is told as an argument; empty when unset.
};

class App {
public:
    void Start();
    Request Update(const Input& in, float dt);
    void Draw(SwitchFrontend::Ui::Canvas& c);
    /// The settings as they stand, written if they changed (the caller is about to leave).
    void Finish();
    /// Seconds the caller should rest after showing a frame. Not zero while a file is moving:
    /// drawing takes the processor from the threads that move it.
    float FramePause() const;

private:
    enum class Mode { Shelf, Sheet, Advanced, Saves, Settings, Picker, Transfer, LogViewer, Health, Unpack, PickGame, Dups };
    /// A question put to the user over whatever is on screen, and what a yes does (and X, when it has a third answer).
    enum class Ask { None, OpenAdvanced, DeleteSlot, MakeSlot, LeaveTransfer, LaunchWarning, Unpack, SmallSave, StopUnpack, Told, CardOut,
                     Enlarge, UseLoaderSaves, DeleteDups, DeleteMarked, DeleteMarkedSure, Bits, BitsSure, Services };

    struct Row {
        std::string label;
        std::string value;
        std::string help;
        bool arrows{}; // Left and right change it.
        bool check{};  // Marked as the one in use.
        int id{-1};    // Which row it is (a game's options: SheetRow), where some are left out.
    };

    void LoadSettings();
    void SaveSettings();
    void Rescan();
    void Notice(std::string text, bool error = false);
    Game* Selected();

    Request UpdateShelf(const Input& in);
    void UpdateSheet(const Input& in);
    void UpdateAdvanced(const Input& in);
    void UpdateSaves(const Input& in);
    void UpdateSettings(const Input& in);
    void UpdatePicker(const Input& in);
    void UpdateTransfer(const Input& in, float dt);
    void UpdateLogViewer(const Input& in);
    void UpdateHealth(const Input& in);
    Request UpdateAsk(const Input& in);

    Request BuildLaunchRequest(const Game& game) const;
    void BeginHealthCheck();
    void FinishHealthCheck();

    // Starting a game through kaiHEN's LayeredFS, and unpacking one for it.
    /// Whether the game is to start through LayeredFS (its settings, else the menu's; a game folder and an NSP always are).
    bool StartsLayered(const Game& game) const;
    /// A press of A on the shelf: the game started, or what it needs first asked.
    Request StartGame(Game& game);
    Platform::LayeredStart LayeredFor(const Game& game) const;
    void DoLayeredStart();
    void AskUnpack(const Game& game);
    void BeginUnpack();
    void UpdateUnpack(const Input& in);
    void FinishUnpack(const Extract::Progress& p);
    void DrawUnpack(SwitchFrontend::Ui::Canvas& c);
    void LookAtDonors();
    void UpdatePickGame(const Input& in);
    void DrawPickGame(SwitchFrontend::Ui::Canvas& c);
    /// A game's slots of saved data as its start has them: the game loader's (save/, saves/<slot>/), or LayeredFS's
    /// (lfs-save/, lfs-saves/<slot>/, a folder for each user in each).
    std::string SlotDir(const Game& game, const std::string& slot) const;
    std::vector<std::string> SlotNames(const Game& game) const;
    void UseLoaderSaves();
    // The duplicates screen (the settings): the files of games that are unpacked already, to mark and delete.
    void OpenDups();
    void UpdateDups(const Input& in);
    void DrawDups(SwitchFrontend::Ui::Canvas& c);
    void DeleteMarked();

    void OpenSheet();
    void OpenLogViewer(bool crash);
    void OpenPicker();
    void PickerLook();
    void OpenTransfer();
    void LeaveTransfer();
    void PutQuestion(Ask what, std::string title, std::string text, std::string yes, std::string no, bool warning = false);

    std::vector<Row> SheetRows();
    std::vector<Row> AdvancedRows();
    std::vector<Row> SaveRows();
    std::vector<Row> SettingsRows();
    void ChangeSheet(int row, int dir, bool press);
    void ChangeAdvanced(int row, int dir);
    void ChangeSetting(int row, int dir, bool press);
    bool WriteGameCfg();

    // Slots of saved data.
    void LookAtSlots();
    std::string SlotInUse() const;
    std::string NextSlotName() const;
    void BeginNewSlot(bool copy);
    void MakeSlot(const std::string& name, bool copy);
    void FinishCopy();

    void DrawShelfScreen(SwitchFrontend::Ui::Canvas& c);
    void DrawBackdrop(SwitchFrontend::Ui::Canvas& c);
    void DrawGameHead(SwitchFrontend::Ui::Canvas& c, int x, int y, int w, const Game& game, const char* section);
    void DrawSheet(SwitchFrontend::Ui::Canvas& c);
    void DrawAdvanced(SwitchFrontend::Ui::Canvas& c);
    void DrawSaves(SwitchFrontend::Ui::Canvas& c);
    void DrawSettings(SwitchFrontend::Ui::Canvas& c);
    void DrawPicker(SwitchFrontend::Ui::Canvas& c);
    void DrawTransfer(SwitchFrontend::Ui::Canvas& c);
    void DrawLogViewer(SwitchFrontend::Ui::Canvas& c);
    void DrawHealth(SwitchFrontend::Ui::Canvas& c);
    void DrawAsk(SwitchFrontend::Ui::Canvas& c);
    void DrawBusy(SwitchFrontend::Ui::Canvas& c);
    /// `visible`: how many rows fit; more than that scroll, the focused one kept in sight.
    void DrawRows(SwitchFrontend::Ui::Canvas& c, int x, int y, int w, const std::vector<Row>& rows, int cursor, int visible = 0);
    void DrawHelp(SwitchFrontend::Ui::Canvas& c, int x, int y, int w, const std::string& text);
    void DrawHints(SwitchFrontend::Ui::Canvas& c, const std::vector<std::pair<const char*, const char*>>& hints);
    void DrawNotice(SwitchFrontend::Ui::Canvas& c);
    const SwitchFrontend::Ui::Image* MadeCover(Game& game);

    SwitchFrontend::Ui::Font font;
    Mode mode{Mode::Shelf};
    std::vector<Game> games;
    // A front made here for a game that has no cover (or when covers are hidden): its icon and
    // its name on a case's shape, by the container's path.
    std::unordered_map<std::string, SwitchFrontend::Ui::Image> made;
    float time{};

    // The settings (menu.cfg).
    std::string games_folder{kDefaultGames};
    int style{};
    bool covers_shown{true};
    bool cases{true};
    bool light{};
    int transfer_kbps{};
    int transfer_block_kb{1024};
    int transfer_queue{8};
    int transfer_rcvbuf_kb{256};
    int transfer_split_mb{}; // menu.cfg's "split": files over this many MB are received in parts; 0: only when the card needs it.
    bool settings_changed{};

    // The shelf.
    int selected{};
    float position{};
    bool flipped{};
    float flip{};

    // A game's options, its advanced ones, and its slots of saved data.
    int sheet_cursor{};
    int advanced_cursor{};
    Settings game_cfg;
    std::vector<std::string> mod_sets;
    std::vector<std::string> save_slots; // "default" first.
    int saves_cursor{};
    // A copy of saved data that is about to be made: done on the frame after the one that
    // says so, since it can take a while and nothing is drawn meanwhile.
    std::string copy_from, copy_to, copy_name;
    std::string busy;

    // The question on screen, if any.
    Ask ask{Ask::None};
    std::string ask_title, ask_text, ask_yes, ask_no;
    std::string ask_x; // A third answer, X: empty when there is none.
    bool ask_warning{};
    std::string ask_name; // The slot it is about.
    bool ask_copy{};
    Request pending_launch;

    // Pre-launch NUP container health check.
    bool health_pending{};
    Nup::HealthReport health_report;

    // The settings page and its folder picker.
    int settings_cursor{};
    std::string picker_path;
    std::vector<std::string> picker_folders;
    int picker_nups{}; // The games in the folder shown.
    int picker_cursor{};

    // Files from a computer.
    Mode transfer_back{Mode::Shelf};
    std::string address;
    float address_age{};
    std::uint32_t transfer_files_before{};
    std::uint64_t transfer_seen{};
    float transfer_speed{}; // Bytes a second, smoothed.
    float transfer_since{};

    std::string notice;
    bool notice_error{};
    float notice_left{};

    // Active host diagnostics (queried once at startup).
    HostInfo host;

    // kaiHEN's LayeredFS (asked once at startup), and menu.cfg's "start": games start through it, or with the game loader.
    Platform::LayeredSupport lfs;
    bool start_layered{false};
    // menu.cfg's "whole": a game started through LayeredFS gets romfs.whole (its romfs.bin served as the whole RomFS, by a kaiHEN
    // fork) unless its game.cfg says otherwise. On unless it says "off" (nx2-layered's default too).
    bool whole_romfs{true};
    // The screen before a start through LayeredFS (sheet_layered): what the start would do, asked again when a setting changes;
    // and whether it was passed (its Start pressed), so that the start goes on without it.
    Platform::LayeredPreview preview;
    bool prestart_passed{};
    void OpenPrestart();
    void RefreshPreview();
    void PrestartStart();
    /// A game folder's start through LayeredFS: its screen first, unless the game's options say not to show it.
    void Launch(Game& game);
    /// The game's saves on the card, the largest user's of any slot (and the game loader's): what its save size is taken from
    /// when nothing else tells it.
    std::uint64_t CardSave(const Game& game) const;
    // The titles the game whose options are open can run in place of (asked when they are opened).
    std::vector<std::pair<std::uint64_t, std::string>> donors;
    bool donors_asked{};
    // A start through LayeredFS about to be made: on the frame after the one that says so.
    bool layered_pending{};
    bool enlarge_pending{}; // The title's save is to be enlarged first (asked, in red).
    Platform::LayeredStart layered_start;
    // A game being unpacked: a copy of it as it was listed, and the folder made of it.
    Game unpacking;
    std::string unpack_into;
    float unpack_since{};
    // A game card's dump of several games: which one is unpacked (0: not chosen yet), how many it has, and the list to choose from.
    std::uint64_t unpack_want{};
    int unpack_games{1};
    std::vector<Extract::Title> pick_games;
    int pick_cursor{};
    // The game's options shown for its start through LayeredFS only (from the game card message).
    bool sheet_layered{};
    // The duplicates screen: each file, the game folder it repeats, whether it is marked.
    struct Dup {
        Game file;
        std::string folder;
        bool marked{};
    };
    std::vector<Dup> dup_list;
    int dup_cursor{};

    // In-app crash.txt / log.txt tail viewer.
    std::string log_card_path;
    bool log_is_crash{};
    bool log_can_switch{};
    LogPreview log_preview;
    std::vector<std::string> log_wrapped;
    int log_scroll{};
};

} // namespace Flow
