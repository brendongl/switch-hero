// Switch sockets are started once for every user (the song downloader and the
// online leaderboard) and stopped when the last one lets go.
#pragma once
#include <mutex>
#ifdef __SWITCH__
#include <switch.h>
#endif

namespace netinit {
inline std::mutex &lock() {
    static std::mutex m;
    return m;
}
inline int &users() {
    static int n = 0;
    return n;
}
inline bool acquire() {
    std::lock_guard<std::mutex> l(lock());
#ifdef __SWITCH__
    if (users() == 0 && R_FAILED(socketInitializeDefault()))
        return false;
#endif
    ++users();
    return true;
}
inline void release() {
    std::lock_guard<std::mutex> l(lock());
    if (users() > 0 && --users() == 0) {
#ifdef __SWITCH__
        socketExit();
#endif
    }
}
} // namespace netinit
