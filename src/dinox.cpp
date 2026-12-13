#include "dinox.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <cstring>
#include <mutex>

#include <windows.h>

namespace dx {
namespace {

using winshun::Json;

bool endsWith(const std::wstring& text, const wchar_t* tail)
{
    const std::size_t n = std::wcslen(tail);
    return text.size() >= n && text.compare(text.size() - n, n, tail) == 0;
}

std::wstring envDir(const wchar_t* name)
{
    const DWORD n = ::GetEnvironmentVariableW(name, nullptr, 0);
    if (n == 0)
        return {};
    std::vector<wchar_t> buffer(n);
    if (::GetEnvironmentVariableW(name, buffer.data(), n) == 0)
        return {};
    std::wstring value(buffer.data());
    return value;
}

std::vector<std::wstring> pathDirs()
{
    std::vector<std::wstring> dirs;
    const std::wstring all = envDir(L"PATH");
    std::size_t at = 0;
    while (at <= all.size()) {
        const std::size_t semi = all.find(L';', at);
        std::wstring dir = all.substr(at, semi == std::wstring::npos ? std::wstring::npos : semi - at);
        if (dir.size() >= 2 && dir.front() == L'"' && dir.back() == L'"')
            dir = dir.substr(1, dir.size() - 2);
        if (!dir.empty())
            dirs.push_back(dir);
        if (semi == std::wstring::npos)
            break;
        at = semi + 1;
    }
    return dirs;
}

// First existing file of the given names in a folder (used for PATH lookups).
std::wstring findIn(const std::wstring& dir, std::initializer_list<const wchar_t*> names)
{
    if (dir.empty())
        return {};
    for (const wchar_t* name : names) {
        std::wstring path = dir;
        if (!path.empty() && path.back() != L'\\' && path.back() != L'/')
            path.push_back(L'\\');
        path += name;
        if (isFile(path))
            return path;
    }
    return {};
}

std::wstring findOnPath(std::initializer_list<const wchar_t*> names)
{
    for (const std::wstring& dir : pathDirs()) {
        if (const std::wstring found = findIn(dir, names); !found.empty())
            return found;
    }
    return {};
}

std::wstring quoteArg(const std::wstring& arg)
{
    if (arg.find_first_of(L" \t\n\v\"") == std::wstring::npos)
        return arg;
    std::wstring out = L"\"";
    for (std::size_t i = 0;; ++i) {
        std::size_t backslashes = 0;
        while (i < arg.size() && arg[i] == L'\\') {
            ++i;
            ++backslashes;
        }
        if (i == arg.size()) {
            out.append(backslashes * 2, L'\\');
            break;
        }
        if (arg[i] == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(backslashes, L'\\');
            out.push_back(arg[i]);
        }
    }
    out.push_back(L'"');
    return out;
}

// Runs one command with no window, reading both pipes while it works.
bool runCapture(const std::wstring& exe, const std::vector<std::wstring>& args, int timeoutMs,
                std::string& stdoutText, std::string& stderrText, DWORD& exitCode, std::string& why)
{
    SECURITY_ATTRIBUTES inherit{};
    inherit.nLength = sizeof inherit;
    inherit.bInheritHandle = TRUE;

    HANDLE outRead = nullptr, outWrite = nullptr, errRead = nullptr, errWrite = nullptr;
    if (!::CreatePipe(&outRead, &outWrite, &inherit, 0) || !::CreatePipe(&errRead, &errWrite, &inherit, 0)) {
        why = "CreatePipe failed";
        return false;
    }
    ::SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
    ::SetHandleInformation(errRead, HANDLE_FLAG_INHERIT, 0);

    std::wstring command = quoteArg(exe);
    for (const std::wstring& arg : args)
        command += L" " + quoteArg(arg);

    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    startup.hStdOutput = outWrite;
    startup.hStdError = errWrite;
    startup.hStdInput = nullptr;

    PROCESS_INFORMATION process{};
    std::vector<wchar_t> writable(command.begin(), command.end());
    writable.push_back(L'\0');

    const BOOL started = ::CreateProcessW(exe.c_str(), writable.data(), nullptr, nullptr, TRUE,
                                          CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    ::CloseHandle(outWrite);
    ::CloseHandle(errWrite);
    if (!started) {
        why = "CreateProcess failed " + std::to_string(::GetLastError());
        ::CloseHandle(outRead);
        ::CloseHandle(errRead);
        return false;
    }

    const auto startedAt = std::chrono::steady_clock::now();
    bool finished = false;
    for (;;) {
        for (auto [pipe, sink] : {std::pair<HANDLE, std::string*>{outRead, &stdoutText},
                                  std::pair<HANDLE, std::string*>{errRead, &stderrText}}) {
            DWORD available = 0;
            while (::PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr) && available > 0) {
                char chunk[8192];
                DWORD got = 0;
                const DWORD want = available < sizeof chunk ? available : static_cast<DWORD>(sizeof chunk);
                if (!::ReadFile(pipe, chunk, want, &got, nullptr) || got == 0)
                    break;
                sink->append(chunk, got);
            }
        }
        if (::WaitForSingleObject(process.hProcess, 0) == WAIT_OBJECT_0) {
            finished = true;
            for (auto [pipe, sink] : {std::pair<HANDLE, std::string*>{outRead, &stdoutText},
                                      std::pair<HANDLE, std::string*>{errRead, &stderrText}}) {
                char chunk[8192];
                DWORD got = 0;
                while (::ReadFile(pipe, chunk, sizeof chunk, &got, nullptr) && got > 0)
                    sink->append(chunk, got);
            }
            break;
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - startedAt)
                                 .count();
        if (elapsed > timeoutMs) {
            ::TerminateProcess(process.hProcess, 1);
            ::WaitForSingleObject(process.hProcess, 2000);
            why = "timeout";
            break;
        }
        ::Sleep(5);
    }
    ::GetExitCodeProcess(process.hProcess, &exitCode);
    ::CloseHandle(process.hThread);
    ::CloseHandle(process.hProcess);
    ::CloseHandle(outRead);
    ::CloseHandle(errRead);
    return finished;
}

// ---------------------------------------------------------------- resolution

Cli classify(const std::wstring& path)
{
    Cli cli;
    cli.mode = Cli::Mode::Exe;
    cli.exe = winshun::utf8(path);
    if (endsWith(path, L".js")) {
        cli.mode = Cli::Mode::Script;
        cli.script = cli.exe;
        cli.exe.clear();
    } else if (endsWith(path, L".cmd") || endsWith(path, L".bat")) {
        cli.mode = Cli::Mode::Cmd;
        cli.exe = winshun::utf8(envDir(L"ComSpec"));
        if (cli.exe.empty())
            cli.exe = "C:\\Windows\\System32\\cmd.exe";
        cli.shim = winshun::utf8(path);
    }
    cli.display = winshun::utf8(path);
    return cli;
}

std::wstring nodeExe(const std::string& configured)
{
    const std::string wanted = trim(configured);
    if (!wanted.empty()) {
        const std::wstring path = winshun::wide(wanted);
        if (isFile(path))
            return path;
    }
    const std::wstring npm = envDir(L"APPDATA");
    const std::wstring local = envDir(L"LOCALAPPDATA");
    const std::wstring programFiles = envDir(L"ProgramFiles");
    for (const std::wstring& dir : {npm, local}) {
        if (!dir.empty()) {
            if (const std::wstring found = findIn(dir + L"\\npm", {L"node.exe"}); !found.empty())
                return found;
        }
    }
    const std::wstring nodeDir = programFiles + L"\\nodejs";
    if (const std::wstring found = findIn(nodeDir, {L"node.exe"}); !found.empty())
        return found;
    if (const std::wstring found = findIn(local + L"\\Programs\\nodejs", {L"node.exe"}); !found.empty())
        return found;
    if (const std::wstring found = findIn(envDir(L"LOCALAPPDATA") + L"\\Volta\\bin", {L"node.exe"}); !found.empty())
        return found;
    return findOnPath({L"node.exe"});
}

std::wstring cliScript()
{
    const std::wstring appdata = envDir(L"APPDATA");
    const std::wstring local = envDir(L"LOCALAPPDATA");
    const wchar_t* tail = L"\\node_modules\\@dinoxx\\dinox-cli\\dist\\dinox.js";
    for (const std::wstring& base : {appdata + L"\\npm", local + L"\\npm"}) {
        const std::wstring path = base + tail;
        if (isFile(path))
            return path;
    }
    return {};
}

// `script` overrides the cliPath setting (auto-detection has no settings copy
// to put it in: a Json copy would share its object with the host's).
Cli resolve(const Json& settings, const std::wstring& script = {})
{
    Cli cli;
    const std::string configured = script.empty() ? trim(settingText(settings, "cliPath"))
                                                  : winshun::utf8(script);
    if (!configured.empty())
        cli = classify(winshun::wide(configured));

    if (cli.mode == Cli::Mode::None || !cli.ok())
        return cli;

    // A script needs node.exe beside it; when node cannot be found, the npm
    // shim (which looks node up itself) is the way in.
    if (cli.mode == Cli::Mode::Script) {
        const std::wstring node = nodeExe(settingText(settings, "nodePath"));
        if (node.empty()) {
            const std::wstring shim = findIn(envDir(L"APPDATA") + L"\\npm", {L"dinox.cmd"});
            if (!shim.empty())
                return classify(shim);
            cli.mode = Cli::Mode::None;
            cli.display.clear();
            return cli;
        }
        cli.exe = winshun::utf8(node);
        cli.display = cli.script;
        return cli;
    }
    return cli;
}

struct Cache {
    std::string key;
    Cli cli;
    std::chrono::steady_clock::time_point at{};
};

Cache& cache()
{
    static Cache value;
    return value;
}

constexpr auto CLI_TTL = std::chrono::seconds(120);

Cli locateFresh(const Json& settings)
{
    Cli cli;
    const std::string configured = trim(settingText(settings, "cliPath"));
    if (!configured.empty()) {
        const std::wstring path = winshun::wide(configured);
        const bool absolute = path.size() > 1
            && (path[1] == L':' || (path.size() > 2 && path[0] == L'\\' && path[1] == L'\\'));
        if (absolute && !isFile(path))
            return cli; // a path the user typed is a decision: report it, do not guess
        cli = resolve(settings);
        if (cli.ok())
            return cli;
    }

    if (const std::wstring script = cliScript(); !script.empty()) {
        cli = resolve(settings, script);
        if (cli.ok())
            return cli;
    }
    if (const std::wstring shim = findIn(envDir(L"APPDATA") + L"\\npm", {L"dinox.cmd"}); !shim.empty())
        return classify(shim);
    if (const std::wstring exe = findOnPath({L"dinox.exe"}); !exe.empty())
        return classify(exe);
    if (const std::wstring shim = findOnPath({L"dinox.cmd", L"dinox.bat"}); !shim.empty())
        return classify(shim);
    return cli;
}

std::string commandKey(const Json& settings)
{
    return settingText(settings, "cliPath") + "\n" + settingText(settings, "nodePath");
}

std::vector<std::wstring> prefix(const Cli& cli)
{
    std::vector<std::wstring> args;
    if (cli.mode == Cli::Mode::Script) {
        args.push_back(winshun::wide(cli.script));
    } else if (cli.mode == Cli::Mode::Cmd) {
        args.push_back(L"/c");
        args.push_back(winshun::wide(cli.shim));
    }
    return args;
}

// ---------------------------------------------------------------- JSON helpers

std::string textOf(const Json& value)
{
    if (value.isString())
        return value.toString();
    return {};
}

std::string arrayJoined(const Json& value, const char* sep)
{
    std::string out;
    for (const Json& item : value.toArray()) {
        const std::string text = trim(textOf(item));
        if (text.empty())
            continue;
        if (!out.empty())
            out += sep;
        out += text;
    }
    return out;
}

// The CLI's own error object, cut to something a result row can hold.
std::string errorText(const Json& answer)
{
    std::string message = trim(textOf(answer["message"]));
    if (message.empty())
        message = trim(textOf(answer["error"]["message"]));
    if (message.empty())
        return {};
    std::replace(message.begin(), message.end(), '\r', ' ');
    std::replace(message.begin(), message.end(), '\n', ' ');
    message = compact(message);
    return head(message, 220);
}

std::string suggested(const Json& answer)
{
    return trim(textOf(answer["suggested_action"]["command"]));
}

// ---------------------------------------------------------------- cache

struct SearchCache {
    std::string key;
    Result result;
    std::chrono::steady_clock::time_point at{};
};

SearchCache& searches()
{
    static SearchCache value;
    return value;
}

constexpr auto SEARCH_TTL = std::chrono::seconds(20);

std::string cacheKey(const Json& settings, const std::string& keyword, int limit)
{
    return commandKey(settings) + "\n" + keyword + "\n" + std::to_string(limit) + "\n"
        + (settingBool(settings, "offline", false) ? "offline" : "sync") + "\n"
        + settingText(settings, "mode") + "\n" + settingText(settings, "tags") + "\n"
        + settingText(settings, "boxes");
}

// `mode` = semantic: dino matches by meaning (online) instead of by words.
bool semanticMode(const Json& settings)
{
    return settingText(settings, "mode") == "semantic";
}

// The tags / folders the user limited the search to (docs: --tags / --boxes).
void appendFilters(const Json& settings, std::vector<std::wstring>& args)
{
    const std::string tags = trim(settingText(settings, "tags"));
    if (!tags.empty()) {
        args.push_back(L"--tags");
        args.push_back(winshun::wide(tags));
    }
    const std::string boxes = trim(settingText(settings, "boxes"));
    if (!boxes.empty()) {
        args.push_back(L"--boxes");
        args.push_back(winshun::wide(boxes));
    }
}

std::optional<Result> runSearch(const Json& settings, const Cli& cli, const std::string& keyword,
                                int limit, Error& error)
{
    const bool semantic = semanticMode(settings);
    // 语义搜索要问云端，比查本地慢；给它至少 8 秒，别让默认 3 秒把它掐掉。
    const int configured = std::max(500, std::min(10000, settingInt(settings, "timeoutMs", 3000)));
    const int timeoutMs = semantic ? std::max(8000, configured) : configured;
    std::vector<std::wstring> args = prefix(cli);
    args.push_back(L"note");
    args.push_back(semantic ? L"semantic" : L"search");
    args.push_back(winshun::wide(keyword));
    for (const wchar_t* part : {L"--format", L"json", L"--limit"})
        args.push_back(part);
    args.push_back(std::to_wstring(limit));
    args.push_back(L"--select");
    args.push_back(semantic
                       ? L"notes.id,notes.title,notes.score,notes.tags,notes.created_at,notes.boxes"
                       : L"notes.id,notes.title,notes.summary,notes.tags,notes.created_at,notes.boxes");
    appendFilters(settings, args);
    // `note semantic` asks the cloud: --offline would only break it.
    if (!semantic && settingBool(settings, "offline", false))
        args.push_back(L"--offline");

    std::string out, err;
    DWORD code = 0;
    std::string why;
    const bool finished = runCapture(winshun::wide(cli.exe), args, timeoutMs, out, err, code, why);
    if (!finished && why == "timeout") {
        error = {Kind::Timeout, std::string("dino 没有在 ") + std::to_string(timeoutMs) + " ms 内返回",
                 "搜「" + keyword + "」时超时；可以在插件设置里把超时放宽，或先让 dino sync 跑完",
                 semantic ? "语义搜索要联网，断网时换回关键词搜索"
                          : "dino daemon status 看后台服务是否在跑"};
        return std::nullopt;
    }
    if (!finished) {
        error = {Kind::Cli, "起不了 dino 命令行", why, "检查插件设置里的 cliPath / nodePath"};
        return std::nullopt;
    }

    const std::string text = trim(out);
    const auto parsed = Json::parse(text);
    if (parsed && parsed->isObject()) {
        if ((*parsed)["ok"].isBool() && !(*parsed)["ok"].toBool()) {
            const std::string detail = errorText(*parsed);
            const std::string next = suggested(*parsed);
            const std::string kind = textOf((*parsed)["code"]);
            if (kind.find("AUTH") != std::string::npos || kind.find("LOGIN") != std::string::npos) {
                error = {Kind::NotLoggedIn, "dino 还没有登录 Dinox 账号",
                         detail.empty() ? "dino auth status 说没有登录" : detail,
                         next.empty() ? "在终端运行 dino auth login 扫码登录" : next};
                return std::nullopt;
            }
            error = {Kind::Cli, "dino 搜索失败",
                     detail.empty()
                         ? "退出码 " + std::to_string((*parsed)["exit_code"].toInt(code == 0 ? 0 : 1))
                         : detail,
                     next.empty() ? "在终端跑一次 dino note search 看看" : next};
            return std::nullopt;
        }
        Result result;
        const Json& notes = (*parsed)["data"]["notes"];
        const Json& meta = (*parsed)["data"]["meta"];
        result.total = meta["total_count"].toInt(static_cast<long long>(notes.toArray().size()));
        result.stale = meta["stale"].toBool();
        for (const Json& note : notes.toArray()) {
            Row row;
            row.id = textOf(note["id"]);
            if (row.id.empty())
                continue;
            const std::string rawTitle = compact(textOf(note["title"]));
            const std::string summary = compact(textOf(note["summary"]));
            row.text = summary;
            row.title = rawTitle.empty() ? head(summary, 120) : head(rawTitle, 140);
            if (row.title.empty())
                row.title = row.id;
            row.boxes = arrayJoined(note["boxes"], " / ");
            row.tags = arrayJoined(note["tags"], " ");
            row.created = when(textOf(note["created_at"]));
            if (semantic) {
                const double score = note["score"].toNumber(-1);
                if (score >= 0)
                    row.score = std::to_string(static_cast<int>(std::lround(score * 100))) + "%";
            }

            std::vector<std::string> parts;
            if (!row.score.empty())
                parts.push_back("相关度 " + row.score);
            if (!row.boxes.empty())
                parts.push_back(row.boxes);
            if (!row.tags.empty())
                parts.push_back(row.tags);
            if (!row.created.empty())
                parts.push_back(row.created);
            for (std::size_t i = 0; i < parts.size(); ++i)
                row.subtitle += (i ? " · " : "") + parts[i];
            result.rows.push_back(std::move(row));
        }
        return result;
    }

    std::string detail = compact(trim(err.empty() ? text : err));
    if (detail.empty())
        detail = "退出码 " + std::to_string(code);
    error = {Kind::BadOutput, "看不懂 dino 的输出", head(detail, 220),
             "在终端跑一次 dino note search " + keyword + " --format json 看看"};
    return std::nullopt;
}

} // namespace

// ---------------------------------------------------------------- helpers

std::string trim(const std::string& s)
{
    std::size_t a = 0;
    std::size_t b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n'))
        ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n'))
        --b;
    return s.substr(a, b - a);
}

std::string compact(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    bool space = false;
    for (const char ch : s) {
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            space = !out.empty();
            continue;
        }
        if (space) {
            out.push_back(' ');
            space = false;
        }
        out.push_back(ch);
    }
    return out;
}

std::string head(const std::string& s, std::size_t limit)
{
    std::size_t chars = 0;
    std::size_t at = 0;
    while (at < s.size()) {
        if (chars >= limit)
            return s.substr(0, at) + "…";
        const unsigned char lead = static_cast<unsigned char>(s[at]);
        std::size_t width = 1;
        if ((lead & 0x80) == 0)
            width = 1;
        else if ((lead & 0xE0) == 0xC0)
            width = 2;
        else if ((lead & 0xF0) == 0xE0)
            width = 3;
        else if ((lead & 0xF8) == 0xF0)
            width = 4;
        if (at + width > s.size())
            break;
        at += width;
        ++chars;
    }
    return s;
}

std::string when(const std::string& stamp)
{
    // "2026-07-14 05:19:33.919Z": the CLI writes UTC. Anything else is shown as-is.
    if (stamp.size() < 19 || stamp[4] != '-' || stamp[7] != '-' || stamp[10] != ' ' || stamp[13] != ':')
        return head(stamp, 16);
    auto number = [&stamp](std::size_t at, std::size_t len, int fallback) {
        int value = 0;
        for (std::size_t i = 0; i < len; ++i) {
            const char ch = stamp[at + i];
            if (ch < '0' || ch > '9')
                return fallback;
            value = value * 10 + (ch - '0');
        }
        return value;
    };
    SYSTEMTIME utc{};
    utc.wYear = static_cast<WORD>(number(0, 4, 0));
    utc.wMonth = static_cast<WORD>(number(5, 2, 0));
    utc.wDay = static_cast<WORD>(number(8, 2, 0));
    utc.wHour = static_cast<WORD>(number(11, 2, 0));
    utc.wMinute = static_cast<WORD>(number(14, 2, 0));
    utc.wSecond = static_cast<WORD>(number(17, 2, 0));
    if (utc.wYear < 1970 || utc.wMonth == 0 || utc.wDay == 0)
        return head(stamp, 16);
    FILETIME from{};
    if (!::SystemTimeToFileTime(&utc, &from))
        return head(stamp, 16);
    SYSTEMTIME local{};
    FILETIME to{};
    if (stamp.back() == 'Z') {
        if (!::FileTimeToLocalFileTime(&from, &to) || !::FileTimeToSystemTime(&to, &local))
            return head(stamp, 16);
    } else {
        local = utc;
    }
    char text[32] = {};
    std::snprintf(text, sizeof text, "%04u-%02u-%02u %02u:%02u", static_cast<unsigned>(local.wYear),
                  static_cast<unsigned>(local.wMonth), static_cast<unsigned>(local.wDay),
                  static_cast<unsigned>(local.wHour), static_cast<unsigned>(local.wMinute));
    return text;
}

bool isFile(const std::wstring& path)
{
    if (path.empty())
        return false;
    const DWORD attributes = ::GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::string settingText(const Json& settings, const char* key)
{
    const Json& value = settings[key];
    return value.isString() ? value.toString() : std::string();
}

int settingInt(const Json& settings, const char* key, int fallback)
{
    const Json& value = settings[key];
    if (value.isNumber())
        return static_cast<int>(value.toNumber());
    if (value.isString()) {
        try {
            return std::stoi(trim(value.toString()));
        } catch (...) {
            return fallback;
        }
    }
    return fallback;
}

bool settingBool(const Json& settings, const char* key, bool fallback)
{
    const Json& value = settings[key];
    if (value.isBool())
        return value.toBool();
    if (value.isString()) {
        const std::string text = trim(value.toString());
        if (text == "true" || text == "1")
            return true;
        if (text == "false" || text == "0")
            return false;
    }
    return fallback;
}

std::string tempFolder()
{
    std::wstring base;
    const DWORD n = ::GetTempPathW(0, nullptr);
    if (n > 0) {
        std::vector<wchar_t> buffer(n);
        if (::GetTempPathW(n, buffer.data()) > 0)
            base.assign(buffer.data());
    }
    if (base.empty())
        base = envDir(L"TEMP");
    if (base.empty())
        base = L"C:\\Windows\\Temp";
    const std::wstring folder = base + L"winshun-dinox";
    ::CreateDirectoryW(folder.c_str(), nullptr);
    return winshun::utf8(folder);
}

// ---------------------------------------------------------------- discovery

Cli locate(const Json& settings, bool refresh)
{
    const std::string key = commandKey(settings);
    auto& store = cache();
    const auto now = std::chrono::steady_clock::now();
    if (!refresh && !store.key.empty() && store.key == key && now - store.at < CLI_TTL)
        return store.cli;
    store.cli = locateFresh(settings);
    store.key = key;
    store.at = now;
    winshun::debug("dinox: cli=" + (store.cli.ok() ? store.cli.display : std::string("(none)"))
                   + " mode=" + std::to_string(static_cast<int>(store.cli.mode))
                   + " exe=" + store.cli.exe);
    return store.cli;
}

void forget()
{
    auto& store = cache();
    store.key.clear();
    store.at = {};
    auto& search = searches();
    search.key.clear();
    search.at = {};
}

// ---------------------------------------------------------------- test

Test test(const Json& settings)
{
    Test out;
    out.cli = locate(settings, true);
    if (!out.cli.ok()) {
        out.version.error = "找不到 dino 命令行";
        out.doctor.error = "找不到 dino 命令行";
        out.stats.error = "找不到 dino 命令行";
        return out;
    }
    const std::wstring exe = winshun::wide(out.cli.exe);

    {
        std::string stdoutText, stderrText, why;
        DWORD code = 1;
        std::vector<std::wstring> args = prefix(out.cli);
        args.push_back(L"--version");
        const auto t0 = std::chrono::steady_clock::now();
        const bool finished = runCapture(exe, args, 8000, stdoutText, stderrText, code, why);
        out.version.ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - t0).count();
        const std::string text = compact(trim(stdoutText));
        if (!finished) {
            out.version.error = why == "timeout" ? "8 秒没有返回" : why;
        } else if (code != 0 || text.empty()) {
            out.version.error = head(compact(trim(stderrText.empty() ? stdoutText : stderrText)), 160);
        } else {
            out.version.ok = true;
            out.version.detail = "v" + head(text, 24);
        }
    }

    {
        std::string stdoutText, stderrText, why;
        DWORD code = 1;
        std::vector<std::wstring> args = prefix(out.cli);
        for (const wchar_t* part : {L"doctor", L"--format", L"json", L"--select"})
            args.push_back(part);
        args.push_back(L"healthy,auth.status,sync.status,index.status,daemon.status,db.status,issues");
        const auto t0 = std::chrono::steady_clock::now();
        const bool finished = runCapture(exe, args, 8000, stdoutText, stderrText, code, why);
        out.doctor.ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0).count();
        const auto parsed = Json::parse(trim(stdoutText));
        if (!finished) {
            out.doctor.error = why == "timeout" ? "8 秒没有返回" : why;
        } else if (parsed && parsed->isObject() && (*parsed)["ok"].toBool()) {
            const Json& data = (*parsed)["data"];
            const bool healthy = data["healthy"].toBool();
            std::string bad;
            for (const char* check : {"auth", "sync", "index", "daemon", "db"}) {
                const std::string status = textOf(data[check]["status"]);
                if (!status.empty() && status != "ok")
                    bad += std::string(bad.empty() ? "" : " · ") + check + "=" + status;
            }
            out.doctor.ok = healthy;
            out.doctor.detail = healthy ? "healthy: yes（登录 / 同步 / 索引 / 后台服务 / 数据库）"
                                        : (bad.empty() ? "healthy: no" : "healthy: no · " + bad);
            const Json& issues = data["issues"];
            if (!healthy && issues.isArray() && !issues.toArray().empty()) {
                const Json& first = issues.toArray().front();
                const std::string message = textOf(first["message"]);
                if (!message.empty())
                    out.doctor.detail += "\n" + head(message, 200);
            }
        } else if (parsed && parsed->isObject()) {
            const std::string detail = errorText(*parsed);
            out.doctor.error = detail.empty() ? "dino doctor 没成功" : detail;
        } else {
            const std::string detail = compact(trim(stderrText.empty() ? stdoutText : stderrText));
            out.doctor.error = detail.empty() ? "退出码 " + std::to_string(code) : head(detail, 160);
        }
    }

    {
        std::string stdoutText, stderrText, why;
        DWORD code = 1;
        std::vector<std::wstring> args = prefix(out.cli);
        for (const wchar_t* part : {L"meta", L"stats", L"--format", L"json"})
            args.push_back(part);
        const auto t0 = std::chrono::steady_clock::now();
        const bool finished = runCapture(exe, args, 8000, stdoutText, stderrText, code, why);
        out.stats.ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - t0).count();
        const auto parsed = Json::parse(trim(stdoutText));
        if (!finished) {
            out.stats.error = why == "timeout" ? "8 秒没有返回" : why;
        } else if (parsed && parsed->isObject() && (*parsed)["ok"].toBool()) {
            const Json& stats = (*parsed)["data"]["stats"];
            out.stats.ok = true;
            out.stats.detail = std::to_string(stats["notes_count"].toInt(0)) + " 条笔记 · "
                + std::to_string(stats["tags_count"].toInt(0)) + " 个标签 · "
                + std::to_string(stats["boxes_count"].toInt(0)) + " 个文件夹";
        } else if (parsed && parsed->isObject()) {
            const std::string detail = errorText(*parsed);
            out.stats.error = detail.empty() ? "dino meta stats 没成功" : detail;
        } else {
            const std::string detail = compact(trim(stderrText.empty() ? stdoutText : stderrText));
            out.stats.error = detail.empty() ? "退出码 " + std::to_string(code) : head(detail, 160);
        }
    }
    return out;
}

// ---------------------------------------------------------------- search

std::optional<Result> search(const Json& settings, const std::string& keyword, int limit, Error& error)
{
    const Cli cli = locate(settings);
    if (!cli.ok()) {
        const std::string configured = trim(settingText(settings, "cliPath"));
        error = {Kind::NotFound, "找不到 dino 命令行",
                 configured.empty()
                     ? std::string("没在 PATH、%APPDATA%\\npm 或 Program Files 里找到 dinox.js / dinox.cmd")
                     : "设置里的 cliPath 不存在：" + head(configured, 120),
                 "先在终端装好：npm i -g @dinoxx/dinox-cli（再 dino auth login）；"
                 "装在别处就在插件设置里填 dinox.js 的路径"};
        return std::nullopt;
    }

    auto& store = searches();
    const std::string key = cacheKey(settings, keyword, limit);
    const auto now = std::chrono::steady_clock::now();
    if (!store.key.empty() && store.key == key && now - store.at < SEARCH_TTL)
        return store.result;

    const auto result = runSearch(settings, cli, keyword, limit, error);
    if (result) {
        store.key = key;
        store.result = *result;
        store.at = now;
    }
    return result;
}

bool previewNote(const Json& settings, const std::string& id, int lines,
                 std::string& text, std::string& extra, std::string& why)
{
    const Cli cli = locate(settings);
    if (!cli.ok()) {
        why = "找不到 dino 命令行";
        return false;
    }
    const int timeoutMs = std::max(1500, std::min(10000, settingInt(settings, "timeoutMs", 3000)));
    std::vector<std::wstring> args = prefix(cli);
    for (const wchar_t* part : {L"note", L"preview"})
        args.push_back(part);
    args.push_back(winshun::wide(id));
    args.push_back(L"--lines");
    args.push_back(std::to_wstring(std::max(1, std::min(80, lines))));
    for (const wchar_t* part : {L"--format", L"json"})
        args.push_back(part);

    std::string out, err;
    DWORD code = 0;
    std::string runWhy;
    const bool finished = runCapture(winshun::wide(cli.exe), args, timeoutMs, out, err, code, runWhy);
    if (!finished) {
        why = runWhy == "timeout" ? "预览超时" : runWhy;
        return false;
    }
    const auto parsed = Json::parse(trim(out));
    if (!parsed || !parsed->isObject() || !(*parsed)["ok"].toBool()) {
        why = parsed ? errorText(*parsed) : compact(trim(err.empty() ? out : err));
        if (why.empty())
            why = "退出码 " + std::to_string(code);
        return false;
    }
    const Json& note = (*parsed)["data"]["note"];
    text = textOf(note["preview"]);
    if (trim(text).empty()) {
        why = "这条笔记没有正文";
        return false;
    }
    if (note["truncated"].toBool()) {
        extra = "（共 " + std::to_string(note["total_lines"].toInt(0)) + " 行，Ctrl+Enter 复制全文）";
    }
    return true;
}

bool noteText(const Json& settings, const std::string& id, std::size_t maxChars,
              std::string& text, std::string& why)
{
    const Cli cli = locate(settings);
    if (!cli.ok()) {
        why = "找不到 dino 命令行";
        return false;
    }
    const int timeoutMs = std::max(1500, std::min(10000, settingInt(settings, "timeoutMs", 3000)));
    std::vector<std::wstring> args = prefix(cli);
    for (const wchar_t* part : {L"note", L"detail"})
        args.push_back(part);
    args.push_back(winshun::wide(id));
    for (const wchar_t* part : {L"--content", L"text", L"--max-chars"})
        args.push_back(part);
    args.push_back(std::to_wstring(std::max<std::size_t>(200, maxChars)));
    for (const wchar_t* part : {L"--format", L"json"})
        args.push_back(part);

    std::string out, err;
    DWORD code = 0;
    std::string runWhy;
    const bool finished = runCapture(winshun::wide(cli.exe), args, timeoutMs, out, err, code, runWhy);
    if (!finished) {
        why = runWhy == "timeout" ? "读正文超时" : runWhy;
        return false;
    }
    const auto parsed = Json::parse(trim(out));
    if (!parsed || !parsed->isObject() || !(*parsed)["ok"].toBool()) {
        why = parsed ? errorText(*parsed) : compact(trim(err.empty() ? out : err));
        if (why.empty())
            why = "退出码 " + std::to_string(code);
        return false;
    }
    const Json& notes = (*parsed)["data"]["notes"];
    text = notes.isArray() && !notes.toArray().empty() ? textOf(notes.toArray().front()["content_text"])
                                                       : std::string();
    if (trim(text).empty()) {
        why = "这条笔记没有正文";
        return false;
    }
    return true;
}

bool exportNote(const Json& settings, const std::string& id, const std::string& folder,
                std::string& path, std::string& why)
{
    const Cli cli = locate(settings);
    if (!cli.ok()) {
        why = "找不到 dino 命令行";
        return false;
    }
    const std::wstring wideFolder = winshun::wide(folder);
    ::CreateDirectoryW(wideFolder.c_str(), nullptr);

    std::vector<std::wstring> args = prefix(cli);
    for (const wchar_t* part : {L"note", L"export"})
        args.push_back(part);
    args.push_back(winshun::wide(id));
    for (const wchar_t* part : {L"--type", L"markdown", L"--output"})
        args.push_back(part);
    args.push_back(wideFolder);
    args.push_back(L"--overwrite");
    for (const wchar_t* part : {L"--format", L"json"})
        args.push_back(part);

    std::string out, err;
    DWORD code = 0;
    std::string runWhy;
    const bool finished = runCapture(winshun::wide(cli.exe), args, 8000, out, err, code, runWhy);
    if (!finished) {
        why = runWhy == "timeout" ? "导出超时" : runWhy;
        return false;
    }
    const auto parsed = Json::parse(trim(out));
    if (!parsed || !parsed->isObject() || !(*parsed)["ok"].toBool()) {
        why = parsed ? errorText(*parsed) : compact(trim(err.empty() ? out : err));
        if (why.empty())
            why = "退出码 " + std::to_string(code);
        return false;
    }
    for (const Json& file : (*parsed)["data"]["files"].toArray()) {
        const std::string written = textOf(file["path"]);
        if (!written.empty()) {
            path = written;
            return true;
        }
    }
    why = "dino 没有说导出的文件在哪";
    return false;
}

// ---------------------------------------------------------------- opening

bool appRegistered()
{
    struct Key {
        HKEY root;
        const wchar_t* path;
    };
    const Key keys[] = {
        {HKEY_CURRENT_USER, L"Software\\Classes\\dinoxapp\\shell\\open\\command"},
        {HKEY_CURRENT_USER, L"Software\\Classes\\dinox\\shell\\open\\command"},
        {HKEY_CURRENT_USER, L"Software\\Classes\\dinox-note\\shell\\open\\command"},
        {HKEY_LOCAL_MACHINE, L"Software\\Classes\\dinoxapp\\shell\\open\\command"},
        {HKEY_LOCAL_MACHINE, L"Software\\Classes\\dinox\\shell\\open\\command"},
        {HKEY_LOCAL_MACHINE, L"Software\\Classes\\dinox-note\\shell\\open\\command"},
    };
    for (const Key& key : keys) {
        HKEY handle = nullptr;
        if (::RegOpenKeyExW(key.root, key.path, 0, KEY_READ, &handle) != ERROR_SUCCESS)
            continue;
        wchar_t value[1024] = {};
        DWORD size = sizeof value;
        const LONG status = ::RegQueryValueExW(handle, L"", nullptr, nullptr,
                                               reinterpret_cast<BYTE*>(value), &size);
        ::RegCloseKey(handle);
        if (status == ERROR_SUCCESS && value[0] != L'\0')
            return true;
    }
    return false;
}

namespace {

// DisplayIcon is `C:\path\Dinox.exe,0` or `"C:\path\Dinox.exe",0`; a folder name
// can contain a comma, so only a trailing `,<digits>` is dropped.
std::wstring iconPath(const std::wstring& raw)
{
    std::wstring text = raw;
    while (!text.empty() && (text.front() == L' ' || text.front() == L'\t'))
        text.erase(text.begin());
    if (!text.empty() && text.front() == L'"') {
        const std::size_t close = text.find(L'"', 1);
        text = close == std::wstring::npos ? std::wstring() : text.substr(1, close - 1);
    } else {
        const std::size_t comma = text.rfind(L',');
        if (comma != std::wstring::npos && comma + 1 < text.size()) {
            bool digits = true;
            for (std::size_t i = comma + 1; i < text.size() && digits; ++i)
                digits = text[i] >= L'0' && text[i] <= L'9';
            if (digits)
                text.erase(comma);
        }
    }
    return text;
}

// The Dinox uninstall entry names the exe in DisplayIcon even when
// InstallLocation is empty (the NSIS installer here does exactly that).
std::wstring appFromUninstall()
{
    struct Root {
        HKEY key;
        const wchar_t* sub;
    };
    const Root roots[] = {
        {HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall"},
        {HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall"},
        {HKEY_LOCAL_MACHINE, L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall"},
    };
    for (const Root& root : roots) {
        HKEY key = nullptr;
        if (::RegOpenKeyExW(root.key, root.sub, 0, KEY_READ, &key) != ERROR_SUCCESS)
            continue;
        for (DWORD index = 0;; ++index) {
            wchar_t name[512] = {};
            DWORD length = 512;
            if (::RegEnumKeyExW(key, index, name, &length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
                break;
            HKEY entry = nullptr;
            if (::RegOpenKeyExW(key, name, 0, KEY_READ, &entry) != ERROR_SUCCESS)
                continue;
            auto value = [entry](const wchar_t* field) {
                wchar_t buffer[1024] = {};
                DWORD size = sizeof buffer;
                if (::RegQueryValueExW(entry, field, nullptr, nullptr, reinterpret_cast<BYTE*>(buffer), &size)
                    != ERROR_SUCCESS)
                    return std::wstring();
                return std::wstring(buffer);
            };
            const std::wstring display = value(L"DisplayName");
            if (display.find(L"Dinox") != std::wstring::npos) {
                const std::wstring exe = iconPath(value(L"DisplayIcon"));
                ::RegCloseKey(entry);
                if (!exe.empty() && isFile(exe)) {
                    ::RegCloseKey(key);
                    return exe;
                }
                continue;
            }
            ::RegCloseKey(entry);
        }
        ::RegCloseKey(key);
    }
    return {};
}

} // namespace

std::wstring appExe(const Json& settings)
{
    const std::string configured = trim(settingText(settings, "appPath"));
    if (!configured.empty()) {
        const std::wstring path = winshun::wide(configured);
        return isFile(path) ? path : std::wstring();
    }

    const std::wstring found = appFromUninstall();
    if (!found.empty())
        return found;

    const std::wstring programFiles = envDir(L"ProgramFiles");
    const std::wstring programFiles86 = envDir(L"ProgramFiles(x86)");
    const std::wstring local = envDir(L"LOCALAPPDATA");
    for (const std::wstring& dir : {programFiles + L"\\Dinox", programFiles86 + L"\\Dinox",
                                    local + L"\\Programs\\Dinox", local + L"\\Dinox"}) {
        const std::wstring candidate = findIn(dir, {L"Dinox.exe"});
        if (!candidate.empty())
            return candidate;
    }
    return {};
}

bool launchApp(const std::wstring& exe, const std::string& url, std::string& why)
{
    if (exe.empty() || !isFile(exe)) {
        why = "找不到 Dinox.exe";
        return false;
    }
    std::wstring command = quoteArg(exe) + L" " + quoteArg(winshun::wide(url));
    std::vector<wchar_t> writable(command.begin(), command.end());
    writable.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    // No handle inheritance: the child would otherwise keep Win顺's JSON-RPC
    // pipes open after this plugin exits. Dinox forwards the URL to the
    // instance already running and quits, so nothing is waited for.
    if (!::CreateProcessW(exe.c_str(), writable.data(), nullptr, nullptr, FALSE,
                          CREATE_UNICODE_ENVIRONMENT, nullptr, nullptr, &startup, &process)) {
        why = "CreateProcess failed " + std::to_string(::GetLastError());
        return false;
    }
    ::CloseHandle(process.hThread);
    ::CloseHandle(process.hProcess);
    return true;
}

} // namespace dx