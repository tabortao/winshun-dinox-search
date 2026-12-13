// dinox.h — talking to Dinox (dino 命令行) from the Win顺 plugin.
//
// The Dinox CLI is `dino` (npm package @dinoxx/dinox-cli). It is a Node script,
// so this plugin runs it as `node.exe <…>\dist\dinox.js …` — no cmd.exe, no
// code page trouble with Chinese keywords. A standalone `dinox.exe` or the
// `.cmd` shim still work if the user points the cliPath setting at one.
//
// Everything here is read-only: `note search`, `note semantic`, `note preview`,
// `note detail`, `note export`, `meta stats`, `doctor`, `--version`. Nothing
// writes to the user's knowledge base, and no environment variable is read or
// set for the plugin's own settings.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <optional>
#include <string>
#include <vector>

#include "winshun.h"

namespace dx {

enum class Kind { None, NotFound, Timeout, Cli, BadOutput, NotLoggedIn };

struct Error {
    Kind kind = Kind::None;
    std::string title;   // one line: what went wrong
    std::string detail;  // the CLI's own words, cut short
    std::string next;    // what the user can do about it
};

// What the CLI was resolved to: an exe (dino.exe), a script (dinox.js) run by
// node.exe, or the npm .cmd shim run by cmd.exe.
struct Cli {
    enum class Mode { None, Exe, Script, Cmd } mode = Mode::None;
    std::string exe;     // dino.exe / node.exe / cmd.exe
    std::string script;  // dinox.js, when mode is Script
    std::string shim;    // dinox.cmd, when mode is Cmd
    std::string display; // what the settings window shows
    bool ok() const { return mode != Mode::None; }
};

struct Row {
    std::string id;
    std::string title;    // the note's title, whitespace collapsed
    std::string text;     // summary / body text, whitespace collapsed
    std::string subtitle; // 文件夹 · 标签 · 时间
    std::string boxes;
    std::string tags;
    std::string created; // 2026-07-14 13:19 (local time)
    std::string score;   // semantic search only: "19%"
};

struct Result {
    std::vector<Row> rows;
    long long total = 0;
    bool stale = false; // the local cache was read without waiting for a sync
};

// ---- small helpers ------------------------------------------------------------

std::string trim(const std::string& s);
// Newlines and runs of spaces turned into one line.
std::string compact(const std::string& s);
// A UTF-8 string cut to `limit` characters (never inside one).
std::string head(const std::string& s, std::size_t limit);
// "2026-07-14 05:19:33.919Z" (UTC) -> "2026-07-14 13:19" local; "" when unreadable.
std::string when(const std::string& stamp);

bool isFile(const std::wstring& path);

// settings helpers (values arrive as JSON from the host)
std::string settingText(const winshun::Json& settings, const char* key);
int settingInt(const winshun::Json& settings, const char* key, int fallback);
bool settingBool(const winshun::Json& settings, const char* key, bool fallback);

// ---- discovery ----------------------------------------------------------------

// The CLI and the node.exe that runs it; cached for two minutes.
Cli locate(const winshun::Json& settings, bool refresh = false);
void forget();

// ---- the settings window's 测试连接 ------------------------------------------

struct Probe {
    bool ok = false;
    long long ms = 0;
    std::string detail; // "3.5.2" / "792 条笔记 · 120 个标签 · 13 个文件夹"
    std::string error;
};

struct Test {
    Cli cli;
    Probe version; // dino --version
    Probe doctor;  // dino doctor --format json (auth / sync / index / daemon / db)
    Probe stats;   // dino meta stats (reads the local database)
};

Test test(const winshun::Json& settings);

// ---- search -------------------------------------------------------------------

// Rows for `keyword`; nullopt with `error` filled when nothing could be had.
std::optional<Result> search(const winshun::Json& settings, const std::string& keyword, int limit,
                             Error& error);

// The first `lines` lines of a note (`note preview`), for the details pane.
bool previewNote(const winshun::Json& settings, const std::string& id, int lines,
                 std::string& text, std::string& extra, std::string& why);

// The note's full plain text (`note detail --content text`), for Ctrl+Enter.
bool noteText(const winshun::Json& settings, const std::string& id, std::size_t maxChars,
              std::string& text, std::string& why);

// Exports one note as Markdown into `folder` and returns the file written.
bool exportNote(const winshun::Json& settings, const std::string& id, const std::string& folder,
                std::string& path, std::string& why);

// %TEMP%\winshun-dinox, made when missing: where an export lands when the
// Dinox app is not installed and Enter has to open something local instead.
std::string tempFolder();

// ---- opening -------------------------------------------------------------------

// True when the Dinox app registered one of its note links (dinoxapp://,
// dinox://, dinox-note://) on this machine.
bool appRegistered();

// Where Dinox.exe is: the appPath setting, else found from the uninstall entry
// (DisplayIcon) and the usual folders. Empty: not installed / path is gone.
std::wstring appExe(const winshun::Json& settings);

// Starts Dinox.exe with the note URL as its argument — what a registered
// dinoxapp:// handler would run, and what Dinox 6 does not always register.
// The launcher process exits by itself; it is not waited for or inherited.
bool launchApp(const std::wstring& exe, const std::string& url, std::string& why);

} // namespace dx