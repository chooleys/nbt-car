#include "carlink_ipc.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace carlink {

class IpcServer {
public:
    IpcServer() : listen_fd_(-1) {}
    ~IpcServer() { close(); }

    bool start(const char* sock_path) {
        ::unlink(sock_path);

        listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (listen_fd_ < 0) {
            std::fprintf(stderr, "[IPC] socket() failed: %s\n", std::strerror(errno));
            return false;
        }

        struct sockaddr_un addr;
        std::memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1);

        if (::bind(listen_fd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
            std::fprintf(stderr, "[IPC] bind(%s) failed: %s\n", sock_path, std::strerror(errno));
            close();
            return false;
        }

        // Allow HmiMain3D process to connect regardless of uid/gid on QNX
        ::chmod(sock_path, 0666);

        if (::listen(listen_fd_, 4) < 0) {
            std::fprintf(stderr, "[IPC] listen() failed: %s\n", std::strerror(errno));
            close();
            return false;
        }

        std::printf("[IPC] Listening on %s\n", sock_path);
        return true;
    }

    int fd() const { return listen_fd_; }

    void close() {
        if (listen_fd_ >= 0) {
            ::close(listen_fd_);
            listen_fd_ = -1;
        }
    }

private:
    int listen_fd_;
};

// Factory helper exported for main.cpp
int create_ipc_listen_fd(const char* sock_path) {
    ::unlink(sock_path);
    int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_un addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1);

    if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        ::close(fd);
        return -1;
    }
    ::chmod(sock_path, 0666);

    if (::listen(fd, 4) < 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

} // namespace carlink
