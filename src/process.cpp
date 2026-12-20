#include "process.hpp"
#include "app_state.hpp"

#include <vector>

PipeProcess start_pipe_process(const std::string& cmd, bool capture_stderr,
                               bool with_stdin, DWORD pipe_buf) {
    PipeProcess pp;
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE hWrite = nullptr;
    if (!CreatePipe(&pp.hRead, &hWrite, &sa, pipe_buf)) return pp;
    SetHandleInformation(pp.hRead, HANDLE_FLAG_INHERIT, 0);

    HANDLE hReadIn = nullptr;
    if (with_stdin) {
        if (!CreatePipe(&hReadIn, &pp.hWriteIn, &sa, 65536)) {
            CloseHandle(pp.hRead);
            CloseHandle(hWrite);
            pp.hRead = nullptr;
            return pp;
        }
        SetHandleInformation(pp.hWriteIn, HANDLE_FLAG_INHERIT, 0);
    }

    HANDLE hNull = CreateFileA("NUL", GENERIC_WRITE, FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hWrite;
    si.hStdError = capture_stderr ? hWrite : hNull;
    si.hStdInput = with_stdin ? hReadIn : nullptr;

    std::vector<char> buf(cmd.begin(), cmd.end());
    buf.push_back('\0');

    BOOL created = CreateProcessA(nullptr, buf.data(), nullptr, nullptr, TRUE,
                                  CREATE_NO_WINDOW, nullptr, nullptr, &si, &pp.pi);

    CloseHandle(hWrite);
    if (hReadIn) CloseHandle(hReadIn);
    if (hNull && hNull != INVALID_HANDLE_VALUE) CloseHandle(hNull);

    if (!created) {
        CloseHandle(pp.hRead);
        pp.hRead = nullptr;
        if (pp.hWriteIn) { CloseHandle(pp.hWriteIn); pp.hWriteIn = nullptr; }
        return pp;
    }
    pp.ok = true;
    return pp;
}

void kill_pipe_process(PipeProcess& pp) {
    if (pp.hWriteIn) {
        CloseHandle(pp.hWriteIn);
        pp.hWriteIn = nullptr;
    }
    if (pp.pi.hProcess) {
        TerminateProcess(pp.pi.hProcess, 0);
        WaitForSingleObject(pp.pi.hProcess, 300);
        CloseHandle(pp.pi.hProcess);
        CloseHandle(pp.pi.hThread);
        pp.pi.hProcess = nullptr;
        pp.pi.hThread = nullptr;
    }
    if (pp.hRead) {
        CloseHandle(pp.hRead);
        pp.hRead = nullptr;
    }
    pp.ok = false;
}

std::string run_capture_output(const std::string& cmd, bool capture_stderr, int& exit_code) {
    exit_code = -1;
    PipeProcess pp = start_pipe_process(cmd, capture_stderr);
    if (!pp.ok) return "";

    std::string output;
    char buf[4096];
    DWORD bytes_read = 0;
    while (ReadFile(pp.hRead, buf, sizeof(buf), &bytes_read, nullptr) && bytes_read > 0) {
        output.append(buf, bytes_read);
        if (!g_running) break;
    }

    if (g_running) {
        WaitForSingleObject(pp.pi.hProcess, 5000);
        DWORD code = 0;
        if (GetExitCodeProcess(pp.pi.hProcess, &code)) exit_code = static_cast<int>(code);
    }
    kill_pipe_process(pp);
    return output;
}
