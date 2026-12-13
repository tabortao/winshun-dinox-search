// stub-app.cpp — a stand-in for Dinox.exe in protocol-test.
//
// The plugin opens a note by starting the desktop app with the note URL as its
// argument (that is what a registered dinoxapp:// handler would run). This stub
// writes the argument it was given into `stub-app.argv.txt` next to itself, so
// the test can see exactly what would have reached Dinox — no Dinox needed, no
// window flashed during CI.
//
//     stub-app.exe "dinoxapp://note/details/<id>"

#include <cstdio>
#include <string>

#include <windows.h>

namespace {

std::wstring ownFolder()
{
    wchar_t exe[MAX_PATH] = {};
    const DWORD n = ::GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring path(exe, n > 0 ? n : 0);
    const std::size_t slash = path.find_last_of(L'\\');
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash + 1);
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc < 2)
        return 2;
    const std::wstring log = ownFolder() + L"stub-app.argv.txt";
    FILE* file = nullptr;
    if (_wfopen_s(&file, log.c_str(), L"wb") != 0 || file == nullptr)
        return 3;
    // UTF-8, one argument per line: the URL is what the plugin sends.
    for (int i = 1; i < argc; ++i) {
        const int bytes = ::WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, nullptr, 0, nullptr, nullptr);
        if (bytes <= 1)
            continue;
        std::string text(static_cast<std::size_t>(bytes - 1), '\0');
        ::WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, text.data(), bytes, nullptr, nullptr);
        std::fwrite(text.data(), 1, text.size(), file);
        std::fputc('\n', file);
    }
    std::fclose(file);
    return 0;
}
