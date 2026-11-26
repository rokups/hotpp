// Micro benchmark of the frame guard of a closure body (HOT-138). A tight loop calls a std::function.
// Build: clang++ -std=c++20 -O2 -Iinclude tools/bench/lambda_frame_guard.cpp libhot_runtime.a libhot_runtime_core.a -lpthread -ldl
#include "hot/runtime/shell.h"
#include <chrono>
#include <cstdio>
#include <functional>
template <bool G> int run(std::function<int(int)>& f, int n)
{
    int a = 0;
    for (int i = 0; i < n; ++i)
        a = f(a);
    return a;
}
int main()
{
    const int N = 200000000;
    std::function<int(int)> plain = [](int x) { return x + 1; };
    std::function<int(int)> guarded = [](int x) { hot::detail::FrameGuard g; return x + 1; };
    for (int rep = 0; rep < 3; ++rep)
    {
        auto t0 = std::chrono::steady_clock::now();
        volatile int r1 = run<false>(plain, N);
        auto t1 = std::chrono::steady_clock::now();
        volatile int r2 = run<true>(guarded, N);
        auto t2 = std::chrono::steady_clock::now();
        std::printf("plain %.3f ns/call  guarded %.3f ns/call\n", std::chrono::duration<double, std::nano>(t1 - t0).count() / N,
            std::chrono::duration<double, std::nano>(t2 - t1).count() / N);
        (void)r1; (void)r2;
    }
}
