#pragma once

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <thread>

#include <pthread.h>
#include <sched.h>
#include <unistd.h>

#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#define IO_BENCH_PAUSE() _mm_pause ()
#elif defined(__aarch64__)
#define IO_BENCH_PAUSE() asm volatile ("yield")
#else
#define IO_BENCH_PAUSE()
#endif

/// abort the benchmark: a failed syscall or an unexpected short transfer makes every number meaningless.
[[noreturn]] inline void fatal (const char* what, int err = errno)
{
    std::fprintf (stderr, "fatal: %s: %s\n", what, std::strerror (err));
    std::abort ();
}

/// CPU read from an environment variable, fallback if unset, negative to disable pinning.
inline int env_cpu (const char* name, int fallback)
{
    const char* value = std::getenv (name);
    return value ? std::atoi (value) : fallback;
}

/// CPU the event loop thread is pinned to (LOOP_CPU, default 2).
inline int loop_cpu ()
{
    return env_cpu ("LOOP_CPU", 2);
}

/// CPU the benchmark thread is pinned to (BENCH_CPU, default 4: not an SMT sibling of CPU 2 on most machines).
inline int bench_cpu ()
{
    return env_cpu ("BENCH_CPU", 4);
}

/// pin the calling thread to a CPU, ignored if cpu is negative.
inline void pin_self (int cpu)
{
    if (cpu < 0)
    {
        return;
    }
    cpu_set_t set;
    CPU_ZERO (&set);
    CPU_SET (cpu, &set);
    if (int err = pthread_setaffinity_np (pthread_self (), sizeof (set), &set))
    {
        fatal ("pthread_setaffinity_np", err);
    }
}

/// one-shot completion flag set by the loop thread and awaited by the benchmark thread.
/// The waiter spins briefly before sleeping on the futex, so that a short batch is not dominated by the wakeup.
class Done
{
public:
    void reset () noexcept
    {
        _flag.store (0, std::memory_order_relaxed);
    }

    void set () noexcept
    {
        _flag.store (1, std::memory_order_release);
        _flag.notify_one ();
    }

    void wait () noexcept
    {
        // spin on the benchmark's own core for longer than any timed wait, so that no library pays a futex sleep.
        const auto deadline = std::chrono::steady_clock::now () + std::chrono::milliseconds (1);
        do
        {
            for (int i = 0; i < 64; ++i)
            {
                if (_flag.load (std::memory_order_acquire))
                {
                    return;
                }
                IO_BENCH_PAUSE ();
            }
        }
        while (std::chrono::steady_clock::now () < deadline);
        while (!_flag.load (std::memory_order_acquire))
        {
            _flag.wait (0, std::memory_order_acquire);
        }
    }

private:
    std::atomic<uint32_t> _flag{0};
};

/// owns the thread running an event loop, pinned to loop_cpu ().
class LoopThread
{
public:
    LoopThread () = default;
    LoopThread (const LoopThread&) = delete;
    LoopThread& operator= (const LoopThread&) = delete;

    ~LoopThread ()
    {
        join ();
    }

    /// start fn on the loop thread, returning once the thread is up.
    template <typename Fn>
    void start (Fn&& fn)
    {
        pin_self (bench_cpu ());
        std::atomic<bool> ready{false};
        _thread = std::thread ([this, &ready, fn = std::forward<Fn> (fn)] () mutable {
            pin_self (loop_cpu ());
            _tid = gettid ();
            if (int err = pthread_getcpuclockid (pthread_self (), &_clock))
            {
                fatal ("pthread_getcpuclockid", err);
            }
            ready.store (true, std::memory_order_release);
            fn ();
        });
        while (!ready.load (std::memory_order_acquire))
        {
            std::this_thread::yield ();
        }
    }

    void join ()
    {
        if (_thread.joinable ())
        {
            _thread.join ();
        }
    }

    /// CPU time consumed by the loop thread, in seconds.
    double cpu_seconds () const noexcept
    {
        timespec ts{};
        clock_gettime (_clock, &ts);
        return static_cast<double> (ts.tv_sec) + static_cast<double> (ts.tv_nsec) * 1e-9;
    }

    /// kernel thread id of the loop thread.
    pid_t tid () const noexcept
    {
        return _tid;
    }

private:
    std::thread _thread;
    clockid_t _clock{};
    pid_t _tid{};
};
