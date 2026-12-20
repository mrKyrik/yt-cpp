#pragma once

#include "platform.hpp"
#include <string>

struct PipeProcess {
    HANDLE hRead = nullptr;
    HANDLE hWriteIn = nullptr;
    PROCESS_INFORMATION pi{};
    bool ok = false;
};

PipeProcess start_pipe_process(const std::string& cmd, bool capture_stderr = false,
                               bool with_stdin = false, DWORD pipe_buf = 65536);
void kill_pipe_process(PipeProcess& pp);
std::string run_capture_output(const std::string& cmd, bool capture_stderr, int& exit_code);
