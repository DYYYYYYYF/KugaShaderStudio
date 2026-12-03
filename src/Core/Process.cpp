#include "Core/Process.hpp"

#include "Core/Log.hpp"

#include <Windows.h>
#include <vector>

namespace vk::engine
{
    ProcessResult runProcessCapture(const std::wstring& commandLine)
    {
        ProcessResult result;

        SECURITY_ATTRIBUTES attributes{};
        attributes.nLength = sizeof(SECURITY_ATTRIBUTES);
        attributes.bInheritHandle = TRUE;

        HANDLE readPipe = nullptr;
        HANDLE writePipe = nullptr;
        if (!::CreatePipe(&readPipe, &writePipe, &attributes, 0))
        {
            logError("CreatePipe 失败（错误码 %lu）", ::GetLastError());
            return result;
        }

        ::SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

        STARTUPINFOW startupInfo{};
        startupInfo.cb = sizeof(startupInfo);
        startupInfo.dwFlags = STARTF_USESTDHANDLES;
        startupInfo.hStdOutput = writePipe;
        startupInfo.hStdError = writePipe;
        startupInfo.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);

        PROCESS_INFORMATION processInfo{};

        std::vector<wchar_t> mutableCommandLine(commandLine.begin(), commandLine.end());
        mutableCommandLine.push_back(L'\0');

        const BOOL created = ::CreateProcessW(
            nullptr,
            mutableCommandLine.data(),
            nullptr,
            nullptr,
            TRUE,
            CREATE_NO_WINDOW,
            nullptr,
            nullptr,
            &startupInfo,
            &processInfo);

        ::CloseHandle(writePipe);

        if (!created)
        {
            const DWORD errorCode = ::GetLastError();
            logError("CreateProcessW 失败（错误码 %lu）：%ls", errorCode, commandLine.c_str());
            ::CloseHandle(readPipe);
            return result;
        }

        result.started = true;

        char buffer[4096];
        DWORD bytesRead = 0;
        while (::ReadFile(readPipe, buffer, sizeof(buffer), &bytesRead, nullptr) && bytesRead > 0)
        {
            result.output.append(buffer, buffer + bytesRead);
        }

        ::WaitForSingleObject(processInfo.hProcess, INFINITE);

        DWORD exitCode = 0;
        ::GetExitCodeProcess(processInfo.hProcess, &exitCode);
        result.exitCode = static_cast<int>(exitCode);

        ::CloseHandle(processInfo.hThread);
        ::CloseHandle(processInfo.hProcess);
        ::CloseHandle(readPipe);

        return result;
    }
}