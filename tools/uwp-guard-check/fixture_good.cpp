// A fixture for the guard check: it must pass. Each call stands in a gate.
#ifdef HOT_WIN_DESKTOP
void a() { LoadLibraryA("x.dll"); }
#elif defined(HOT_WIN_STORE)
void b() {}
#else
void c() {}
#endif
#ifndef HOT_AOT_ONLY
void d() { CreateProcessW(nullptr); }
#endif
void e() { /* LoadLibraryA( in a comment */ }
#if defined(_WIN32) && !defined(HOT_AOT_ONLY)
void f() { auto p = &LoadLibraryA; }
#endif
