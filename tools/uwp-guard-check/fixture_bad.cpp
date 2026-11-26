// A fixture for the guard check: it must fail. The calls stand outside a gate.
#ifdef _WIN32
void bad()
{
    LoadLibraryA("x.dll");
}
#endif
// A store macro on a true branch of "||" is not a gate.
#if !defined(HOT_AOT_ONLY) || defined(HOT_WIN_STORE)
void bad2() { CreateProcessW(nullptr); }
#endif
// A function address is a use too.
#ifdef _WIN32
void* bad3() { return reinterpret_cast<void*>(&LoadLibraryA); }
#endif
// The negation of a compound condition is not a gate.
#if defined(HOT_WIN_DESKTOP) && defined(_WIN32)
#else
void bad4() { CreateFileW(nullptr); }
#endif
