#pragma once

// Darwin 上的 epoll 兼容层：用 kqueue 模拟项目 native reactor 用到的那部分
// epoll API。仅 __APPLE__ 生效；Linux 走系统 <sys/epoll.h>，Windows 走 IOCP。
//
// 设计要点：
//  1. 无状态：epoll_ctl 的 ADD/MOD/DEL 都映射为对 EVFILT_READ/EVFILT_WRITE
//     的 EV_ADD/EV_DELETE。kevent 本身线程安全，无需维护 fd→掩码映射，
//     也就没有 epfd 关闭/复用或 fd 复用导致的残留状态问题。
//  2. 语义差异：epoll 用「一个 fd + 组合掩码」，kqueue 用「(fd, filter) 对」。
//     读类事件（EPOLLIN/EPOLLRDHUP/EPOLLHUP/EPOLLERR）共用 EVFILT_READ；
//     写类事件（EPOLLOUT）用 EVFILT_WRITE。
//  3. EV_EOF（对端 FIN）映射为 EPOLLRDHUP | EPOLLHUP，并在读 filter 上
//     附加 EPOLLIN，使现有 handle_readable/drain_frames 无需改动。
//  4. 水平触发：kqueue 默认不加 EV_CLEAR，与 epoll 默认水平触发一致。
//  5. 唤醒自管道保持不变（pipe + EVFILT_READ）。

#ifdef __APPLE__

#include <sys/event.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdint>
#include <ctime>
#include <vector>

// epoll 常量：数值取自 Linux <sys/epoll.h>，仅用于本项目内部判断。
#define EPOLLIN     0x001u
#define EPOLLPRI    0x002u
#define EPOLLOUT    0x004u
#define EPOLLERR    0x008u
#define EPOLLHUP    0x010u
#define EPOLLRDHUP  0x2000u

#define EPOLL_CTL_ADD 1
#define EPOLL_CTL_DEL 2
#define EPOLL_CTL_MOD 3

struct epoll_event {
    std::uint32_t events;
    union {
        int fd;
        void* ptr;
    } data;
};

namespace fw::detail::epoll_shim {

inline int epoll_create1(int flags) {
    (void)flags;
    return ::kqueue();
}

inline int epoll_ctl(int epfd, int op, int fd, epoll_event* ev) {
    const std::uint32_t mask = (ev == nullptr) ? 0u : ev->events;
    const bool want_read =
        (mask & (EPOLLIN | EPOLLPRI | EPOLLRDHUP | EPOLLHUP | EPOLLERR)) != 0u;
    const bool want_write = (mask & EPOLLOUT) != 0u;

    auto apply = [epfd, fd](short filter, unsigned short flags) -> int {
        struct kevent change;
        EV_SET(&change, fd, filter, flags, 0, 0, nullptr);
        int rc = 0;
        do {
            rc = ::kevent(epfd, &change, 1, nullptr, 0, nullptr);
        } while (rc < 0 && errno == EINTR);
        // 删除一个未注册的 filter 在 Darwin 上返回 ENOENT；epoll 的
        // EPOLL_CTL_DEL 对未注册事件亦视为可容忍，故此处幂等化。
        if (rc < 0 && errno == ENOENT && (flags & EV_DELETE) != 0u) return 0;
        return rc;
    };

    if (op == EPOLL_CTL_DEL) {
        if (apply(EVFILT_READ, EV_DELETE) != 0) return -1;
        if (apply(EVFILT_WRITE, EV_DELETE) != 0) return -1;
        return 0;
    }
    if (op != EPOLL_CTL_ADD && op != EPOLL_CTL_MOD) {
        errno = EINVAL;
        return -1;
    }

    if (want_read) {
        if (apply(EVFILT_READ, EV_ADD) != 0) return -1;
    } else if (op == EPOLL_CTL_MOD) {
        if (apply(EVFILT_READ, EV_DELETE) != 0) return -1;
    }
    if (want_write) {
        if (apply(EVFILT_WRITE, EV_ADD) != 0) return -1;
    } else if (op == EPOLL_CTL_MOD) {
        if (apply(EVFILT_WRITE, EV_DELETE) != 0) return -1;
    }
    return 0;
}

inline int epoll_wait(int epfd, epoll_event* events, int maxevents, int timeout) {
    struct timespec ts;
    struct timespec* pts = nullptr;
    if (timeout >= 0) {
        ts.tv_sec = timeout / 1000;
        ts.tv_nsec = static_cast<long>(timeout % 1000) * 1000000L;
        pts = &ts;
    }

    std::vector<struct kevent> kbuf(static_cast<std::size_t>(maxevents));
    int n = 0;
    do {
        n = ::kevent(epfd, nullptr, 0, kbuf.data(), maxevents, pts);
    } while (n < 0 && errno == EINTR);
    if (n <= 0) return n;

    for (int i = 0; i < n; ++i) {
        const struct kevent& k = kbuf[i];
        std::uint32_t out = 0;
        if (k.filter == EVFILT_READ) {
            out |= EPOLLIN;
            if ((k.flags & EV_EOF) != 0u) out |= EPOLLRDHUP | EPOLLHUP;
        } else if (k.filter == EVFILT_WRITE) {
            out |= EPOLLOUT;
            // 写方向 EOF：对端已关闭，写将得到 EPIPE，映射为 EPOLLERR
            // 让现有事件循环走失败路径。
            if ((k.flags & EV_EOF) != 0u) out |= EPOLLERR;
        }
        if ((k.flags & EV_ERROR) != 0u) out |= EPOLLERR;

        events[i].events = out;
        events[i].data.fd = static_cast<int>(k.ident);
    }
    return n;
}

}  // namespace fw::detail::epoll_shim

using fw::detail::epoll_shim::epoll_create1;
using fw::detail::epoll_shim::epoll_ctl;
using fw::detail::epoll_shim::epoll_wait;

#endif  // __APPLE__
