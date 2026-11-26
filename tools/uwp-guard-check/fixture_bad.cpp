// A fixture for the guard check: it must fail. The calls stand outside a gate.
#ifdef _WIN32
void bad()
{
    LoadLibraryA("x.dll");
}
#endif
