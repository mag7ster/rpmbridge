#pragma once
#include <spawn.h>
#include <sysexits.h>
#include <sys/wait.h>
#include <unistd.h>
#include <stdexcept>
#include <string>
#include <vector>
#include <cerrno>
#include <cstring>

inline bool run(std::vector<std::string> args, bool skip_unavailable = false) {
    std::vector<char *> argv;
    for (auto &arg : args)
        argv.push_back(arg.data());
    argv.push_back(nullptr);
    pid_t pid;
    int rc = posix_spawn(&pid, argv[0], nullptr, nullptr, argv.data(), environ);
    if (rc)
        throw std::runtime_error(std::string(argv[0]) + ": " + strerror(rc));
    int status;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR)
            throw std::runtime_error("waitpid failed");
    if (skip_unavailable && WIFEXITED(status) && WEXITSTATUS(status) == EX_UNAVAILABLE)
        return false;
    if (!WIFEXITED(status) || WEXITSTATUS(status))
        throw std::runtime_error("failed: " + args[0]);
    return true;
}
