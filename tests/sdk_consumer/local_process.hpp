#pragma once
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdexcept>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace ngen::test::loopback {
using namespace std::chrono_literals;

inline void check(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}

inline std::uint16_t free_port() {
    const int probe = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (probe < 0)
        throw std::runtime_error("UDP probe socket failed");
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof(addr);
    const bool found = bind(probe, reinterpret_cast<sockaddr *>(&addr), length) == 0 &&
                       getsockname(probe, reinterpret_cast<sockaddr *>(&addr), &length) == 0;
    close(probe);
    check(found && addr.sin_port != 0, "isolated loopback port probe failed");
    return ntohs(addr.sin_port);
}

template <class T> bool send_value(int fd, const T &value) {
    return send(fd, &value, sizeof(value), MSG_NOSIGNAL) == static_cast<ssize_t>(sizeof(value));
}

template <class T> T receive_value(int fd, std::chrono::milliseconds timeout = 5s) {
    pollfd ready{fd, POLLIN, 0};
    check(poll(&ready, 1, static_cast<int>(timeout.count())) == 1 &&
              (static_cast<unsigned>(ready.revents) & POLLIN),
          "fixture child failed to report");
    T value{};
    // Linux SOCK_SEQPACKET: compare the whole packet length, not just the
    // prefix copied into value. An oversized checkpoint must not look exact.
    check(recv(fd, &value, sizeof(value), MSG_TRUNC) == static_cast<ssize_t>(sizeof(value)),
          "fixture child sent an invalid report");
    return value;
}

inline bool control_ready(int fd) {
    pollfd ready{fd, POLLIN, 0};
    return poll(&ready, 1, 0) != 0;
}

struct Child {
    pid_t process{-1};
    int channel{-1};
    template <class F> explicit Child(F function) {
        std::array<int, 2> pair{};
        check(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair.data()) == 0,
              "fixture control channel failed");
        const auto parent = getpid();
        process = fork();
        if (process == 0) {
            if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0UL, 0UL, 0UL) != 0 || getppid() != parent)
                _exit(1);
            close(pair[0]);
            int status = 0;
            try {
                function(pair[1]);
            } catch (const std::exception &error) {
                std::fprintf(stderr, "Session fixture child: %s\n", error.what());
                status = 1;
            }
            close(pair[1]);
            _exit(status);
        }
        close(pair[1]);
        channel = pair[0];
        if (process < 0) {
            close(channel);
            throw std::runtime_error("fixture process creation failed");
        }
    }
    ~Child() {
        if (process != -1) {
            kill(process, SIGKILL);
            while (waitpid(process, nullptr, 0) < 0 && errno == EINTR) {
                // Do not release the workspace while a killed writer is still exiting.
            }
        }
        if (channel != -1)
            close(channel);
    }
    Child(const Child &) = delete;
    Child &operator=(const Child &) = delete;
    void finish() {
        check(send_value(channel, 'q'), "fixture child stopped unexpectedly");
        join(5s);
    }
    void join(std::chrono::seconds timeout) {
        const int status = wait_status(timeout);
        check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "fixture child failed");
    }
    [[nodiscard]] int wait_status(std::chrono::seconds timeout) {
        const auto end = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < end) {
            int status{};
            if (waitpid(process, &status, WNOHANG) == process) {
                process = -1;
                return status;
            }
            std::this_thread::sleep_for(2ms);
        }
        throw std::runtime_error("fixture child did not shut down");
    }
};
} // namespace ngen::test::loopback
