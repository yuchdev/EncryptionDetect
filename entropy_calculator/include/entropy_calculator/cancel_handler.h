#pragma once

// Header-only Ctrl+C handling for the CLI. The library installs no handlers; the CLI
// owns the cancel flag and routes SIGINT (POSIX) / console control events (Windows) to it.

#include <atomic>

#if defined(_WIN32) || defined(_WIN64)
#include <Windows.h>
#else
#include <signal.h>
#include <cstring>
#endif

namespace entropy {

/**
 * @brief RAII installer: while alive, SIGINT / Ctrl+C sets the supplied atomic flag.
 *
 * The destructor restores the previous disposition. Signal handlers cannot capture, so a
 * single process-wide pointer (private to this class) is used: at most one instance should
 * be alive at a time. The flag is only observed and must outlive this object.
 */
class CancelHandler {
public:
    explicit CancelHandler(std::atomic<bool>& flag)
    {
        // Publish the flag before the handler can run, so it never sees a stale pointer.
        flag_ptr().store(&flag);
#if defined(_WIN32) || defined(_WIN64)
        SetConsoleCtrlHandler(&CancelHandler::ctrl_handler, TRUE);
#else
        struct sigaction action;
        std::memset(&action, 0, sizeof(action));
        action.sa_handler = &CancelHandler::on_signal;
        sigemptyset(&action.sa_mask);
        action.sa_flags = 0;   // no SA_RESTART: blocking reads are interrupted
        sigaction(SIGINT, &action, &previous_);
#endif
    }

    ~CancelHandler()
    {
        // Uninstall the handler first, then clear the pointer; a signal arriving in between
        // still sees a valid flag (the caller keeps it alive until after this destructor).
#if defined(_WIN32) || defined(_WIN64)
        SetConsoleCtrlHandler(&CancelHandler::ctrl_handler, FALSE);
#else
        sigaction(SIGINT, &previous_, nullptr);
#endif
        flag_ptr().store(nullptr);
    }

    CancelHandler(const CancelHandler&) = delete;
    CancelHandler& operator=(const CancelHandler&) = delete;

private:
    static_assert(std::atomic<bool>::is_always_lock_free, "atomic<bool> must be lock-free for signal handlers");
    static_assert(std::atomic<std::atomic<bool>*>::is_always_lock_free,
        "atomic pointer must be lock-free for signal handlers");

    static std::atomic<std::atomic<bool>*>& flag_ptr()
    {
        static std::atomic<std::atomic<bool>*> ptr{nullptr};
        return ptr;
    }

    /// Handler-side: only atomic loads/stores (lock-free, hence async-signal-safe).
    static void request_cancel()
    {
        if (std::atomic<bool>* f = flag_ptr().load()) {
            f->store(true);
        }
    }

#if defined(_WIN32) || defined(_WIN64)
    static BOOL WINAPI ctrl_handler(DWORD /*ctrl_type*/)
    {
        // https://msdn.microsoft.com/en-us/library/ms683242(v=vs.85).aspx
        request_cancel();
        return TRUE;
    }
#else
    static void on_signal(int) { request_cancel(); }

    struct sigaction previous_;
#endif
};

} // namespace entropy
