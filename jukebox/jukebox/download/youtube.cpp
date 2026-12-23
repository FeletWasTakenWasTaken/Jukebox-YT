#include "jukebox/download/youtube.hpp"

#include <algorithm>
#include <cctype>
#include <string>

#include <Geode/Result.hpp>
#include <Geode/loader/Log.hpp>
#include <Geode/loader/Mod.hpp>
#include <Geode/utils/file.hpp>
#include <arc/time/Sleep.hpp>
#include <fmt/format.h>

#ifdef GEODE_IS_WINDOWS
#include <filesystem>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

using namespace geode::prelude;

namespace jukebox::download {

#ifdef GEODE_IS_WINDOWS

namespace {

struct Handle {
    HANDLE h = nullptr;
    ~Handle() {
        if (h && h != INVALID_HANDLE_VALUE) { CloseHandle(h); }
    }
};

std::wstring quote(const std::filesystem::path& p) { return L"\"" + p.wstring() + L"\""; }

}  // namespace

arc::Future<Result<ByteVector>> startYoutubeDownload(const std::string& videoId) {
    const std::string id = videoId;
    const bool valid = id.size() == 11 && std::all_of(id.begin(), id.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '-' || c == '_';
    });
    if (!valid) { co_return Err("Invalid YouTube ID"); }

    const std::filesystem::path save = Mod::get()->getSaveDir();
    const std::filesystem::path tools = save / "tools";
    // Separate from the "nongs" folder, so existing songs are never touched
    const std::filesystem::path temp = save / "yt-temp";
    std::error_code ec;
    std::filesystem::create_directories(tools, ec);
    std::filesystem::create_directories(temp, ec);

    const std::filesystem::path output = temp / (id + ".mp3");
    const std::filesystem::path logPath = temp / "yt-dlp.log";
    std::filesystem::remove(output, ec);

    const bool local = std::filesystem::exists(tools / "yt-dlp.exe", ec);
    std::wstring cmd = local ? quote(tools / "yt-dlp.exe") : std::wstring(L"yt-dlp.exe");
    cmd += L" --ignore-config --no-playlist --no-progress -x --audio-format mp3 --audio-quality 0";
    if (std::filesystem::exists(tools / "ffmpeg.exe", ec)) { cmd += L" --ffmpeg-location " + quote(tools); }
    if (std::filesystem::exists(tools / "deno.exe", ec)) {
        cmd += L" --js-runtimes " + quote(L"deno:" + (tools / "deno.exe").wstring());
    }
    cmd += L" -o " + quote(temp / (id + ".%(ext)s"));
    cmd += L" https://www.youtube.com/watch?v=" + std::wstring(id.begin(), id.end());

    SECURITY_ATTRIBUTES sa {sizeof(sa), nullptr, TRUE};
    Handle logFile {CreateFileW(
        logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr
    )};

    // Closing the job also kills ffmpeg and any other child process
    Handle job {CreateJobObjectW(nullptr, nullptr)};
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job.h, JobObjectExtendedLimitInformation, &limits, sizeof(limits));

    STARTUPINFOW si {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = logFile.h;
    si.hStdError = logFile.h;
    PROCESS_INFORMATION pi {};

    if (!CreateProcessW(
            nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi
        )) {
        co_return Err(fmt::format("Couldn't start yt-dlp (error {}). Is yt-dlp.exe installed?", GetLastError()));
    }

    Handle process {pi.hProcess};
    Handle thread {pi.hThread};
    AssignProcessToJobObject(job.h, process.h);
    ResumeThread(thread.h);

    const int seconds = (std::max)(Mod::get()->getSettingValue<int>("download-timeout"), 300);
    const ULONGLONG deadline = GetTickCount64() + seconds * 1000ULL;

    while (WaitForSingleObject(process.h, 0) == WAIT_TIMEOUT) {
        if (GetTickCount64() > deadline) { co_return Err("yt-dlp took too long and was stopped"); }
        co_await arc::sleep(asp::time::Duration::fromMillis(200));
    }

    DWORD code = 1;
    GetExitCodeProcess(process.h, &code);

    if (code != 0 || !std::filesystem::exists(output, ec)) {
        log::error("yt-dlp failed with code {}. Log: {}", code, logPath);
        co_return Err("yt-dlp failed. See yt-temp/yt-dlp.log in Jukebox's save folder.");
    }

    auto data = geode::utils::file::readBinary(output);
    std::filesystem::remove(output, ec);
    if (data.isErr()) { co_return Err("Couldn't read the downloaded MP3"); }

    co_return Ok(std::move(data).unwrap());
}

#else

arc::Future<Result<ByteVector>> startYoutubeDownload(const std::string&) {
    co_return Err("YouTube downloads only work on Windows in this build");
}

#endif

}  // namespace jukebox::download
