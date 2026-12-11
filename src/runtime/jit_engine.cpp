// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The JIT engine (jit_engine.h). This file uses only LLVM, Clang and the standard library. It
// must not use the hot runtime: on MSVC this code has another C runtime than the runtime.

#include "jit_engine.h"

#include "jit_coff_check.h"
#include "jit_coff_memory.h"
#include "jit_host_allocators.h"
#include "jit_search_order.h"

#include <clang/Basic/Diagnostic.h>
#include <clang/Basic/Version.h>
#include <clang/CodeGen/CodeGenAction.h>
#include <clang/Driver/CreateInvocationFromArgs.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/CompilerInvocation.h>
#include <clang/Frontend/FrontendActions.h>
#include <clang/Frontend/TextDiagnosticPrinter.h>
#include <clang/Frontend/Utils.h>
#include <llvm/Config/llvm-config.h>
#include <llvm/ExecutionEngine/Orc/Debugging/DebuggerSupport.h>
#include <llvm/ExecutionEngine/Orc/ExecutionUtils.h>
#include <llvm/ExecutionEngine/Orc/JITTargetMachineBuilder.h>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/ExecutionEngine/Orc/ObjectFileInterface.h>
#include <llvm/ExecutionEngine/Orc/ObjectTransformLayer.h>
#include <llvm/ExecutionEngine/Orc/ThreadSafeModule.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/Object/ELFObjectFile.h>
#include <llvm/Support/DynamicLibrary.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/VirtualFileSystem.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Transforms/Utils/Cloning.h>

#include <algorithm>
#ifdef __linux__
    #include <dlfcn.h>
#endif
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// The JIT links COFF code with RuntimeDyld. On Windows x64 the engine registers the unwind data
// of the code (.pdata) with the system, so an exception can pass a JIT frame.
#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
    #define HOT_JIT_COFF_UNWIND 1
    #include <llvm/ExecutionEngine/Orc/RTDyldObjectLinkingLayer.h>

    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>

    #include <psapi.h>
#elif defined(_MSC_VER)
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>

    #include <psapi.h>
#endif

struct hot_jit_ir
{
    llvm::orc::ThreadSafeContext context;
    std::unique_ptr<llvm::Module> module;
};

struct hot_jit_engine
{
    std::unique_ptr<llvm::orc::LLJIT> jit;
    // The capture of the objects (hot_jit_capture_objects). The object transform runs when ORC
    // makes the machine code of a module, so "pending" maps the name of the object buffer of a
    // module ("<id>-jitted-objectbuffer") to its dylib until then.
    std::mutex capture_mutex;
    bool capture = false;
    std::map<std::string, hot_jit_dylib*> pending;
};

#if defined(__linux__)
namespace
{
// shortcut: Linux glibc only: macOS _tlv_atexit and Windows emutls are not handled
// JIT code registers the destructor of a thread_local object with __cxa_thread_atexit. glibc keeps
// the entry until the thread exits. The code can be gone then. The hook puts a trampoline in glibc.
// hot_jit_remove marks the entries of a removed dylib as dead. The trampoline drops a dead entry,
// so the destructor of such an object does not run.
struct TlsEntry
{
    void (*dtor)(void*);
    void* obj;
    void* dso; // the __dso_handle of the dylib
    bool dead;
};

struct TlsRegistry
{
    std::mutex mutex;
    std::multimap<void*, TlsEntry*> entries; // keyed by the dso handle
    std::map<void*, int> running; // the destructors that run now, by dso handle
    std::condition_variable idle; // notified when a running destructor ends
};

// Never destroyed: a thread can exit after the engine is gone.
TlsRegistry& tls_registry()
{
    static auto* r = new TlsRegistry;
    return *r;
}

int host_dso_anchor; // lives until the process ends

void tls_trampoline(void* p)
{
    auto* e = static_cast<TlsEntry*>(p);
    TlsRegistry& r = tls_registry();
    {
        std::lock_guard<std::mutex> lock(r.mutex);
        auto range = r.entries.equal_range(e->dso);
        for (auto it = range.first; it != range.second; ++it)
            if (it->second == e)
            {
                r.entries.erase(it);
                break;
            }
        if (e->dead)
        {
            delete e;
            return;
        }
        ++r.running[e->dso];
    }
    e->dtor(e->obj); // no lock: the destructor can call the hook
    {
        std::lock_guard<std::mutex> lock(r.mutex);
        if (--r.running[e->dso] == 0)
            r.running.erase(e->dso);
    }
    r.idle.notify_all();
    delete e;
}

extern "C" int __cxa_thread_atexit(void (*)(void*), void*, void*);

extern "C" int hot_cxa_thread_atexit(void (*dtor)(void*), void* obj, void* dso)
{
    using Impl = int (*)(void (*)(void*), void*, void*);
    static const Impl impl = reinterpret_cast<Impl>(dlsym(RTLD_DEFAULT, "__cxa_thread_atexit_impl"));
    auto* e = new TlsEntry{dtor, obj, dso, false};
    {
        TlsRegistry& r = tls_registry();
        std::lock_guard<std::mutex> lock(r.mutex);
        r.entries.emplace(dso, e);
    }
    if (impl)
        return impl(tls_trampoline, e, &host_dso_anchor);
    return __cxa_thread_atexit(tls_trampoline, e, &host_dso_anchor);
}

// Waits for the running destructors of the dylib. A destructor of a generation that removes the same
// generation waits for itself and hangs. A thread_local destructor must not release the last
// reference of its generation. It must not take a lock that the caller of the unload holds.
void tls_mark_dead(void* dso)
{
    TlsRegistry& r = tls_registry();
    std::unique_lock<std::mutex> lock(r.mutex);
    r.idle.wait(lock, [&] {
        auto range = r.entries.equal_range(dso);
        for (auto it = range.first; it != range.second; ++it) // a running destructor can add entries
            it->second->dead = true;
        return r.running.find(dso) == r.running.end();
    });
}
} // namespace
#endif

struct hot_jit_dylib
{
    hot_jit_engine* engine = nullptr;
    llvm::orc::JITDylib* dylib = nullptr;
    llvm::orc::ResourceTrackerSP tracker;
    bool initialized = false;
    double add_ms = 0;
    double init_ms = 0;
    // The key in hot_jit_engine::pending, or empty.
    std::string pending_name;
    // A copy of the object of the module, when the engine captures the objects.
    std::vector<char> object;
    bool has_object = false;
};

namespace
{

void put(char** out, const std::string& text)
{
    if (!out)
        return;
    char* p = static_cast<char*>(std::malloc(text.size() + 1));
    if (p)
        std::memcpy(p, text.c_str(), text.size() + 1);
    *out = p;
}

std::string error_text(llvm::Error e)
{
    return llvm::toString(std::move(e));
}

#ifdef HOT_JIT_COFF_UNWIND

using hot::jit::CoffMemoryManager;
using hot::jit::jit_image_base;

// The unwind table calls of the system for CoffMemoryManager.
bool add_function_table(void* table, uint32_t count, uint64_t base, void*)
{
    return RtlAddFunctionTable(static_cast<PRUNTIME_FUNCTION>(table), count, static_cast<DWORD64>(base)) != 0;
}

void delete_function_table(void* table, void*)
{
    RtlDeleteFunctionTable(static_cast<PRUNTIME_FUNCTION>(table));
}

constexpr hot::jit::UnwindTableHooks system_unwind_tables{add_function_table, delete_function_table, nullptr};

    #ifdef _MSC_VER
// The throw of the MSVC C++ ABI. The throw record (ThrowInfo) has offsets from the image base
// of its module. The C runtime gets the base with RtlPcToFileHeader, which knows no JIT memory.
// This function gives the base of the JIT object. The parameters are those of vcruntime (x64).
void __stdcall jit_cxx_throw_exception(void* object, void* throw_info)
{
    constexpr DWORD cxx_exception_code = 0xE06D7363;
    constexpr ULONG_PTR magic = 0x19930520;
    constexpr ULONG_PTR pure_magic = 0x01994000;
    constexpr unsigned pure_attribute = 0x8;
    uintptr_t base = jit_image_base(throw_info);
    if (!base && throw_info)
    {
        void* image = nullptr;
        base = reinterpret_cast<uintptr_t>(RtlPcToFileHeader(throw_info, &image));
    }
    const unsigned attributes = throw_info ? *static_cast<const unsigned*>(throw_info) : 0;
    const ULONG_PTR parameters[4] = {(attributes & pure_attribute) ? pure_magic : magic,
        reinterpret_cast<ULONG_PTR>(object), reinterpret_cast<ULONG_PTR>(throw_info), base};
    RaiseException(cxx_exception_code, EXCEPTION_NONCONTINUABLE, 4, parameters);
}
    #endif

#endif // HOT_JIT_COFF_UNWIND

void init_llvm_once()
{
    static std::once_flag flag;
    std::call_once(flag, []
    {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
        llvm::sys::DynamicLibrary::LoadLibraryPermanently(nullptr); // the process search of use_host_weak_data
    });
}

// The invocation keeps pointers into the file system, so the two stay together.
struct CompileSetup
{
    llvm::IntrusiveRefCntPtr<llvm::vfs::OverlayFileSystem> vfs;
    std::unique_ptr<clang::CompilerInvocation> invocation;
};

// On the MSVC target clang guards each access to a thread variable with dynamic
// initialization (also an extern "__declspec(thread)" variable): it reads the TLS
// variable "__tls_guard" and calls "__dyn_tls_on_demand_init". Both belong to the native TLS
// directory of the host image, and the CRT of the host runs only the TLS initializers of
// that image. The JIT code uses emulated TLS and has no TLS directory. So the guard is a
// symbol that the JIT cannot resolve, and the init call cannot run JIT initializers. The
// JIT compile turns the guards off (-fno-ms-tls-guards), the same as before MSVC 2019 16.5.
void no_ms_tls_guards(clang::CompilerInvocation& ci)
{
    const llvm::Triple triple(ci.getTargetOpts().Triple);
    if (triple.isWindowsMSVCEnvironment())
        ci.getCodeGenOpts().TlsGuards = false;
}

// Parses the command line like the driver does. The files go into a memory file system.
CompileSetup make_invocation(const char* const* args, size_t n_args, const char* const* paths,
    const char* const* texts, size_t n_files, std::string& diagnostics)
{
    CompileSetup s;
    auto memory = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
    for (size_t i = 0; i < n_files; ++i)
        memory->addFile(paths[i], 0, llvm::MemoryBuffer::getMemBufferCopy(texts[i], paths[i]));
    s.vfs = llvm::makeIntrusiveRefCnt<llvm::vfs::OverlayFileSystem>(llvm::vfs::getRealFileSystem());
    s.vfs->pushOverlay(memory);

    std::vector<const char*> cargs(args, args + n_args);
    llvm::raw_string_ostream os(diagnostics);
    clang::DiagnosticOptions diag_opts;
    clang::TextDiagnosticPrinter printer(os, diag_opts);
    llvm::IntrusiveRefCntPtr<clang::DiagnosticsEngine> diags =
        clang::CompilerInstance::createDiagnostics(*s.vfs, diag_opts, &printer, false);
    clang::CreateInvocationOptions cio;
    cio.Diags = diags;
    cio.VFS = s.vfs;
    s.invocation = clang::createInvocation(cargs, cio);
    if (s.invocation)
        no_ms_tls_guards(*s.invocation);
    return s;
}

// Collects each file that the compile reads, also the system headers.
class AllDependencies : public clang::DependencyCollector
{
public:
    bool needSystemDependencies() override { return true; }
};

// Runs "action" on the invocation. The messages go to "diagnostics" without carets. With "deps",
// the call adds the paths of the files that the compile read.
bool run_action(CompileSetup& s, clang::FrontendAction& action, std::string& diagnostics,
    std::vector<std::string>* deps = nullptr)
{
    llvm::raw_string_ostream os(diagnostics);
    clang::DiagnosticOptions print_opts = s.invocation->getDiagnosticOpts();
    // ExecuteAction writes "N errors generated." to stderr when ShowCarets is on.
    s.invocation->getDiagnosticOpts().ShowCarets = false;
    clang::TextDiagnosticPrinter printer(os, print_opts);
    clang::CompilerInstance ci(std::shared_ptr<clang::CompilerInvocation>(std::move(s.invocation)));
    ci.setVirtualFileSystem(s.vfs);
    ci.createDiagnostics(&printer, false);
    std::shared_ptr<AllDependencies> collector;
    if (deps)
    {
        collector = std::make_shared<AllDependencies>();
        ci.addDependencyCollector(collector);
    }
    const bool ok = ci.ExecuteAction(action);
    os.flush();
    if (collector)
        for (const std::string& d : collector->getDependencies())
            deps->push_back(d);
    return ok && !ci.getDiagnostics().hasErrorOccurred();
}

// RuntimeDyld links the COFF code of the JIT. It gives each REL32 reference to an external symbol
// a jump stub, also a reference to data. The data reference then gets the stub address, not the
// address of the data. A dllimport declaration reads the address from a pointer cell
// ("__imp_" + name). RuntimeDyld makes the cell and writes the address of "name" into it. So the
// host symbols keep their names without the prefix. A function keeps its jump stub.
void import_coff_data(llvm::Module& m)
{
    if (!m.getTargetTriple().isOSBinFormatCOFF())
        return;
    std::vector<const llvm::GlobalVariable*> thread_vars;
    for (llvm::GlobalVariable& g : m.globals())
    {
        if (!g.isDeclaration() || g.getDLLStorageClass() != llvm::GlobalValue::DefaultStorageClass)
            continue;
        if (g.getName().starts_with("__imp_") || g.getName().starts_with("llvm."))
            continue;
        if (g.isThreadLocal())
        {
            thread_vars.push_back(&g);
            continue;
        }
        // A dllimport symbol must not be dso_local. Clang makes each COFF declaration dso_local.
        g.setDLLStorageClass(llvm::GlobalValue::DLLImportStorageClass);
        g.setDSOLocal(false);
    }
    // The JIT uses emulated TLS. The backend replaces a thread variable X with its control record
    // "__emutls_v.X" and keeps a declaration of the record that is already in the module. A
    // dllimport declaration here makes the record also go through the pointer cell.
    llvm::LLVMContext& c = m.getContext();
    llvm::Type* word = m.getDataLayout().getIntPtrType(c);
    llvm::Type* ptr = llvm::PointerType::getUnqual(c);
    llvm::StructType* control = llvm::StructType::get(c, {word, word, ptr, ptr});
    for (const llvm::GlobalVariable* g : thread_vars)
    {
        const std::string name = ("__emutls_v." + g->getName()).str();
        if (m.getNamedGlobal(name))
            continue;
        auto* record = new llvm::GlobalVariable(
            m, control, false, llvm::GlobalValue::ExternalLinkage, nullptr, name);
        record->setDLLStorageClass(llvm::GlobalValue::DLLImportStorageClass);
    }
}

// A mutable variable with weak linkage (an inline variable, a static local of an inline function)
// that the host exports must have one copy. The dynamic linker of a shared module uses the copy
// of the host. ORC links the weak definition of the module before it searches the process. So
// the definition becomes a declaration, and the module uses the copy of the host.
void use_host_weak_data(llvm::Module& m)
{
    if (m.getTargetTriple().isOSBinFormatCOFF())
        return;
    for (llvm::GlobalVariable& g : m.globals())
        if (!g.isDeclaration() && !g.isConstant() && g.isWeakForLinker()
            && g.hasDefaultVisibility() && !g.isThreadLocal()
            && llvm::sys::DynamicLibrary::SearchForAddressOfSymbol(g.getName().str()))
        {
            g.setInitializer(nullptr);
            g.setComdat(nullptr);
            g.setLinkage(llvm::GlobalValue::ExternalLinkage);
            g.setDSOLocal(false);
        }
}

#ifdef _MSC_VER
// The search of the process symbols for JIT code on Windows. The process search of LLVM takes
// the first loaded module with the name. That can be another C runtime: msvcrt.dll ("fflush") or
// msvcp_win.dll ("std::cout"). Their state is not the state of the host: a FILE of msvcrt.dll has
// another layout than a FILE of ucrtbase.dll. This generator searches the C runtime DLLs of the
// host first. Then it searches the other loaded modules in the load order, without another C
// runtime DLL (symbol_search_order). It gives no name of the allocator family: only the absolute
// symbols of the host (hot_jit_add) give these names.
class HostProcessGenerator : public llvm::orc::DefinitionGenerator
{
public:
    HostProcessGenerator(std::vector<HMODULE> host, char global_prefix)
        : host_(std::move(host))
        , prefix_(global_prefix)
    {
    }

    llvm::Error tryToGenerate(llvm::orc::LookupState&, llvm::orc::LookupKind, llvm::orc::JITDylib& jd,
        llvm::orc::JITDylibLookupFlags, const llvm::orc::SymbolLookupSet& symbols) override
    {
        const std::vector<HMODULE> order = search_order();
        llvm::orc::SymbolMap found;
        for (const auto& item : symbols)
        {
            llvm::StringRef name = *item.first;
            if (prefix_ != 0)
            {
                if (name.empty() || name.front() != prefix_)
                    continue;
                name = name.drop_front();
            }
            if (name.empty() || hot::jit::is_host_allocator_name(name.data(), name.size()))
                continue;
            const std::string text = name.str();
            HMODULE from = nullptr;
            for (HMODULE module : order)
                if (FARPROC address = GetProcAddress(module, text.c_str()))
                {
                    found[item.first] = llvm::orc::ExecutorSymbolDef(
                        llvm::orc::ExecutorAddr(reinterpret_cast<uint64_t>(address)), llvm::JITSymbolFlags::Exported);
                    from = module;
                    break;
                }
            if (trace_)
                trace(text, from);
        }
        if (found.empty())
            return llvm::Error::success();
        return jd.define(llvm::orc::absoluteSymbols(std::move(found)));
    }

private:
    // HOT_JIT_TRACE_SYMBOLS=1 writes each name and the module that gives it to stderr.
    static bool trace_on()
    {
        const char* v = std::getenv("HOT_JIT_TRACE_SYMBOLS");
        return v && *v && *v != '0';
    }

    static void trace(const std::string& name, HMODULE module)
    {
        char path[MAX_PATH] = "(not found)";
        if (module)
            GetModuleFileNameA(module, path, MAX_PATH);
        std::fprintf(stderr, "[jit-sym] %s -> %s\n", name.c_str(), path);
        std::fflush(stderr);
    }

    // The loaded modules now: a module can load after the start of the JIT.
    std::vector<HMODULE> search_order() const
    {
        std::vector<HMODULE> modules(256);
        DWORD needed = 0;
        for (;;)
        {
            const DWORD bytes = static_cast<DWORD>(modules.size() * sizeof(HMODULE));
            if (!K32EnumProcessModules(GetCurrentProcess(), modules.data(), bytes, &needed))
            {
                // Without the list of the process, only the host runtime DLLs, in the same rank order.
                modules = host_;
                needed = static_cast<DWORD>(modules.size() * sizeof(HMODULE));
                break;
            }
            if (needed <= bytes)
                break;
            modules.resize(needed / sizeof(HMODULE) + 16);
        }
        modules.resize(needed / sizeof(HMODULE));
        std::vector<std::string> paths;
        for (HMODULE module : modules)
        {
            wchar_t wide[MAX_PATH] = {};
            const DWORD n = GetModuleFileNameW(module, wide, MAX_PATH);
            std::string path(n, '?');
            for (DWORD k = 0; k < n; ++k)
                if (wide[k] < 0x80)
                    path[k] = static_cast<char>(wide[k]);
            paths.push_back(std::move(path));
        }
        std::vector<size_t> host;
        for (HMODULE h : host_)
        {
            const auto it = std::find(modules.begin(), modules.end(), h);
            if (it != modules.end())
                host.push_back(static_cast<size_t>(it - modules.begin()));
        }
        std::vector<HMODULE> out;
        for (size_t i : hot::jit::symbol_search_order(paths, host))
            out.push_back(modules[i]);
        return out;
    }

    std::vector<HMODULE> host_;
    char prefix_;
    bool trace_ = trace_on();
};
#endif

// Makes the dylib "id" with the absolute symbols. Null and "*out_error" on failure.
std::unique_ptr<hot_jit_dylib> new_dylib(hot_jit_engine* engine, const char* id, const char* const* abs_names,
    const uint64_t* abs_values, size_t n_abs, char** out_error);

// Runs the static initializers of the dylib. Null and "*out_error" on failure.
hot_jit_dylib* initialize_dylib(std::unique_ptr<hot_jit_dylib> holder,
    std::chrono::steady_clock::time_point t_start, char** out_error);

} // namespace

extern "C"
{

void hot_jit_string_free(char* text)
{
    std::free(text);
}

void hot_jit_init(void)
{
    init_llvm_once();
}

int hot_jit_compile(const char* const* args, size_t n_args, const char* const* paths, const char* const* texts,
    size_t n_files, hot_jit_ir** out_ir, char** out_diagnostics, char** out_deps)
{
    init_llvm_once();
    std::string diagnostics;
    std::vector<std::string> deps;
    CompileSetup s = make_invocation(args, n_args, paths, texts, n_files, diagnostics);
    int ok = 0;
    if (!s.invocation)
        diagnostics += "cannot build the compile command\n";
    else
    {
        clang::EmitLLVMOnlyAction action;
        if (run_action(s, action, diagnostics, out_deps ? &deps : nullptr))
        {
            std::unique_ptr<llvm::Module> module = action.takeModule();
            std::unique_ptr<llvm::LLVMContext> context(action.takeLLVMContext());
            if (!module)
                diagnostics += "the compile made no module\n";
            else
            {
                auto* ir = new hot_jit_ir{llvm::orc::ThreadSafeContext(std::move(context)), std::move(module)};
                if (out_ir)
                    *out_ir = ir;
                else
                    delete ir;
                ok = 1;
            }
        }
    }
    put(out_diagnostics, diagnostics);
    if (ok && out_deps)
    {
        std::string list;
        for (const std::string& d : deps)
            list += d + "\n";
        put(out_deps, list);
    }
    return ok;
}

char* hot_jit_object_host_weak_data(const void* data, size_t size)
{
    init_llvm_once();
    auto object = llvm::object::ObjectFile::createObjectFile(
        llvm::MemoryBufferRef(llvm::StringRef(static_cast<const char*>(data), size), "object"));
    if (!object)
    {
        llvm::consumeError(object.takeError());
        return nullptr;
    }
    const auto* elf = llvm::dyn_cast<llvm::object::ELFObjectFileBase>(object->get());
    if (!elf)
        return nullptr; // shortcut: ELF only, as the object cache; add Mach-O when it caches objects
    for (const llvm::object::ELFSymbolRef sym : elf->symbols())
    {
        auto flags = sym.getFlags();
        auto section = sym.getSection();
        auto name = sym.getName();
        if (!flags || !section || !name)
        {
            llvm::consumeError(flags ? llvm::Error::success() : flags.takeError());
            llvm::consumeError(section ? llvm::Error::success() : section.takeError());
            llvm::consumeError(name ? llvm::Error::success() : name.takeError());
            continue;
        }
        if (!(*flags & llvm::object::SymbolRef::SF_Weak) || (*flags & llvm::object::SymbolRef::SF_Undefined)
            || *section == elf->section_end() || sym.getELFType() != llvm::ELF::STT_OBJECT
            || (sym.getOther() & 0x3) != llvm::ELF::STV_DEFAULT)
            continue;
        // The same variables as use_host_weak_data: mutable data, not .data.rel.ro (a constant
        // with relocations) and not thread data.
        const llvm::object::ELFSectionRef sec(**section);
        auto sec_name = sec.getName();
        if (!sec_name)
        {
            llvm::consumeError(sec_name.takeError());
            continue;
        }
        if (!(sec.getFlags() & llvm::ELF::SHF_WRITE) || (sec.getFlags() & llvm::ELF::SHF_TLS)
            || sec_name->starts_with(".data.rel.ro"))
            continue;
        if (llvm::sys::DynamicLibrary::SearchForAddressOfSymbol(name->str()))
        {
            char* out = nullptr;
            put(&out, name->str());
            return out;
        }
    }
    return nullptr;
}

char* hot_jit_target_id(void)
{
    init_llvm_once();
    // Change the format number when the engine changes the objects that it makes, for example
    // the init transform or the link preparation of hot_jit_add.
    std::string id = "hot-jit-object 2; clang " + clang::getClangFullVersion() + "; llvm " LLVM_VERSION_STRING;
    // LLJIT makes its target machine with detectHost too. It changes only the code model and the
    // relocation model, and these follow from the triple and the LLVM version.
    auto jtmb = llvm::orc::JITTargetMachineBuilder::detectHost();
    if (!jtmb)
        id += "; no host: " + error_text(jtmb.takeError());
    else
    {
        id += "; triple " + jtmb->getTargetTriple().str() + "; cpu " + jtmb->getCPU() + "; features "
            + jtmb->getFeatures().getString();
        // The builder has no getter of the code generation level. The target machine has it.
        if (auto tm = jtmb->createTargetMachine())
            id += "; opt " + std::to_string(static_cast<int>((*tm)->getOptLevel()));
        else
            id += "; no target machine: " + error_text(tm.takeError());
    }
    char* out = nullptr;
    put(&out, id);
    return out;
}

int hot_jit_make_pch(const char* const* args, size_t n_args, const char* out_pch, char** out_diagnostics)
{
    init_llvm_once();
    std::string diagnostics;
    CompileSetup s = make_invocation(args, n_args, nullptr, nullptr, 0, diagnostics);
    int ok = 0;
    if (!s.invocation)
        diagnostics += "cannot build the compile command\n";
    else
    {
        s.invocation->getFrontendOpts().OutputFile = out_pch;
        clang::GeneratePCHAction action;
        ok = run_action(s, action, diagnostics) ? 1 : 0;
    }
    put(out_diagnostics, diagnostics);
    return ok;
}

hot_jit_ir* hot_jit_ir_clone(const hot_jit_ir* ir)
{
    return new hot_jit_ir{ir->context, llvm::CloneModule(*ir->module)};
}

void hot_jit_ir_free(hot_jit_ir* ir)
{
    delete ir;
}

char* hot_jit_coff_unwind_check(const hot_jit_ir* ir)
{
    init_llvm_once();
    std::unique_ptr<llvm::Module> copy = llvm::CloneModule(*ir->module);
    char* out = nullptr;
    put(&out, hot::jit::check_coff_unwind(*copy));
    return out;
}

char* hot_jit_ir_link_text(const hot_jit_ir* ir)
{
    std::unique_ptr<llvm::Module> copy = llvm::CloneModule(*ir->module);
    import_coff_data(*copy);
    use_host_weak_data(*copy);
    std::string text;
    llvm::raw_string_ostream os(text);
    copy->print(os, nullptr);
    os.flush();
    char* out = nullptr;
    put(&out, text);
    return out;
}

hot_jit_engine* hot_jit_engine_create(int debugger_support, const void* const* host_runtime, size_t n_host_runtime,
    int* out_debugger_on, char** out_error, char** out_debugger_error)
{
    init_llvm_once();
    if (out_debugger_on)
        *out_debugger_on = 0;
    llvm::orc::LLJITBuilder builder;
#ifdef HOT_JIT_COFF_UNWIND
    // The same layer as the LLJIT default for COFF, with the memory manager of the unwind data.
    builder.setObjectLinkingLayerCreator(
        [](llvm::orc::ExecutionSession& es,
            llvm::jitlink::JITLinkMemoryManager&) -> llvm::Expected<std::unique_ptr<llvm::orc::ObjectLayer>>
        {
            auto layer = std::make_unique<llvm::orc::RTDyldObjectLinkingLayer>(
                es, [](const llvm::MemoryBuffer&) { return std::make_unique<CoffMemoryManager>(system_unwind_tables); });
            layer->setOverrideObjectFlagsWithResponsibilityFlags(true);
            layer->setAutoClaimResponsibilityForObjectSymbols(true);
            return std::unique_ptr<llvm::orc::ObjectLayer>(std::move(layer));
        });
#endif
#ifdef _MSC_VER
    // The modules of the host addresses: the C runtime DLLs of the host, in the order of the list.
    std::vector<HMODULE> host_modules;
    for (size_t i = 0; i < n_host_runtime; ++i)
    {
        HMODULE module = nullptr;
        if (host_runtime[i]
            && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                static_cast<LPCWSTR>(host_runtime[i]), &module))
            host_modules.push_back(module);
    }
    // The JITDylib of each module links to "<Platform>" and to "<Process Symbols>" (LLJIT), not to
    // the main JITDylib. So the process symbols JITDylib must have the search of the host: it has
    // only one generator (HostProcessGenerator).
    builder.setProcessSymbolsJITDylibSetup(
        [host_modules](llvm::orc::LLJIT& j) -> llvm::Expected<llvm::orc::JITDylibSP>
        {
            auto& jd = j.getExecutionSession().createBareJITDylib("<Process Symbols>");
            jd.addGenerator(std::make_unique<HostProcessGenerator>(host_modules, j.getDataLayout().getGlobalPrefix()));
            return &jd;
        });
#else
    (void)host_runtime;
    (void)n_host_runtime;
#endif
    auto jit = builder.create();
    if (!jit)
    {
        put(out_error, "cannot make the JIT: " + error_text(jit.takeError()) + "\n");
        return nullptr;
    }
    auto engine = std::make_unique<hot_jit_engine>();
    engine->jit = std::move(*jit);
    // The objects of the modules go through this transform (also the objects of
    // hot_jit_add_object). It copies the object of a pending dylib and passes each object on.
    hot_jit_engine* e = engine.get();
    engine->jit->getObjTransformLayer().setTransform(
        [e](std::unique_ptr<llvm::MemoryBuffer> object) -> llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>>
        {
            std::lock_guard<std::mutex> lock(e->capture_mutex);
            const auto it = e->pending.find(object->getBufferIdentifier().str());
            if (it != e->pending.end())
            {
                hot_jit_dylib* d = it->second;
                d->object.assign(object->getBufferStart(), object->getBufferEnd());
                d->has_object = true;
                d->pending_name.clear();
                e->pending.erase(it);
            }
            return object;
        });
    // The debugger sees the JIT code: the plugin registers each linked object through the
    // GDB JIT interface (__jit_debug_descriptor). GDB and LLDB read it. The object has the
    // line table of "-gline-tables-only", so the debugger shows the .hot files and lines.
    if (debugger_support)
    {
        if (llvm::Error e = llvm::orc::enableDebuggerSupport(*engine->jit))
            put(out_debugger_error, error_text(std::move(e)));
        else if (out_debugger_on)
            *out_debugger_on = 1;
    }
    return engine.release();
}

void hot_jit_engine_free(hot_jit_engine* engine)
{
    delete engine;
}

hot_jit_dylib* hot_jit_add(hot_jit_engine* engine, const char* id, hot_jit_ir* ir, const char* const* abs_names,
    const uint64_t* abs_values, size_t n_abs, char** out_error)
{
    const auto t_start = std::chrono::steady_clock::now();
    std::unique_ptr<hot_jit_ir> owned(ir);
    std::unique_ptr<hot_jit_dylib> holder = new_dylib(engine, id, abs_names, abs_values, n_abs, out_error);
    if (!holder)
        return nullptr;
    llvm::orc::LLJIT& jit = *engine->jit;
    import_coff_data(*owned->module);
    use_host_weak_data(*owned->module);
    // The name of the object buffer and of the initializer function (__orc_init_func.<id>)
    // comes from the module identifier. The id of a live dylib is unique in the engine.
    owned->module->setModuleIdentifier(id);
    {
        std::lock_guard<std::mutex> lock(engine->capture_mutex);
        if (engine->capture)
        {
            holder->pending_name = std::string(id) + "-jitted-objectbuffer";
            engine->pending[holder->pending_name] = holder.get();
        }
    }
    if (llvm::Error e = jit.addIRModule(
            holder->tracker, llvm::orc::ThreadSafeModule(std::move(owned->module), owned->context)))
    {
        put(out_error, "cannot add the module: " + error_text(std::move(e)) + "\n");
        hot_jit_remove(holder.release());
        return nullptr;
    }
    return initialize_dylib(std::move(holder), t_start, out_error);
}

hot_jit_dylib* hot_jit_add_object(hot_jit_engine* engine, const char* id, const void* data, size_t size,
    const char* const* abs_names, const uint64_t* abs_values, size_t n_abs, char** out_error)
{
    const auto t_start = std::chrono::steady_clock::now();
    std::unique_ptr<hot_jit_dylib> holder = new_dylib(engine, id, abs_names, abs_values, n_abs, out_error);
    if (!holder)
        return nullptr;
    // The copy has the alignment that the object reader needs. The input can go after the call.
    std::unique_ptr<llvm::MemoryBuffer> buffer = llvm::MemoryBuffer::getMemBufferCopy(
        llvm::StringRef(static_cast<const char*>(data), size), std::string(id) + "-cached-objectbuffer");
    // The generic platform of LLJIT finds the initializer function (__orc_init_func.) of the
    // object by its name prefix, and the static destructors go through its __cxa_atexit.
    // With a global prefix (Mach-O), LLVM mangles the name of the function two times. Its search
    // uses the prefix with one mangle, so it does not find the function. This code runs it.
    llvm::orc::LLJIT& jit = *engine->jit;
    std::vector<llvm::orc::SymbolStringPtr> missed_inits;
    const std::string init_prefix = jit.mangle(jit.mangle("__orc_init_func."));
    if (init_prefix != jit.mangle("__orc_init_func."))
    {
        auto info = llvm::orc::getObjectFileInterface(jit.getExecutionSession(), buffer->getMemBufferRef());
        if (!info)
        {
            put(out_error, "cannot read the object: " + error_text(info.takeError()) + "\n");
            hot_jit_remove(holder.release());
            return nullptr;
        }
        for (const auto& kv : info->SymbolFlags)
            if ((*kv.first).starts_with(init_prefix))
                missed_inits.push_back(kv.first);
    }
    if (llvm::Error e = jit.addObjectFile(holder->tracker, std::move(buffer)))
    {
        put(out_error, "cannot add the object: " + error_text(std::move(e)) + "\n");
        hot_jit_remove(holder.release());
        return nullptr;
    }
    hot_jit_dylib* dylib = initialize_dylib(std::move(holder), t_start, out_error);
    for (const llvm::orc::SymbolStringPtr& name : missed_inits)
    {
        if (!dylib)
            break;
        auto address = jit.lookupLinkerMangled(*dylib->dylib, name);
        if (!address)
        {
            put(out_error, "cannot run the static initializers: " + error_text(address.takeError()) + "\n");
            hot_jit_remove(dylib);
            return nullptr;
        }
        address->toPtr<void (*)()>()();
    }
    return dylib;
}

void hot_jit_capture_objects(hot_jit_engine* engine, int on)
{
    std::lock_guard<std::mutex> lock(engine->capture_mutex);
    engine->capture = on != 0;
}

int hot_jit_dylib_object(const hot_jit_dylib* dylib, const void** out_data, size_t* out_size)
{
    if (!dylib)
        return 0;
    std::lock_guard<std::mutex> lock(dylib->engine->capture_mutex);
    if (!dylib->has_object)
        return 0;
    if (out_data)
        *out_data = dylib->object.data();
    if (out_size)
        *out_size = dylib->object.size();
    return 1;
}

void hot_jit_dylib_release_object(hot_jit_dylib* dylib)
{
    if (!dylib)
        return;
    std::lock_guard<std::mutex> lock(dylib->engine->capture_mutex);
    dylib->has_object = false;
    std::vector<char>().swap(dylib->object);
}

void hot_jit_add_timing(const hot_jit_dylib* dylib, double* add_ms, double* init_ms)
{
    *add_ms = dylib ? dylib->add_ms : 0;
    *init_ms = dylib ? dylib->init_ms : 0;
}

void* hot_jit_lookup(hot_jit_dylib* dylib, const char* name, char** out_error)
{
    auto addr = dylib->engine->jit->lookup(*dylib->dylib, name);
    if (!addr)
    {
        put(out_error, error_text(addr.takeError()));
        return nullptr;
    }
    return addr->toPtr<void*>();
}

void hot_jit_remove(hot_jit_dylib* dylib)
{
    if (!dylib)
        return;
    llvm::orc::LLJIT& jit = *dylib->engine->jit;
    if (!dylib->pending_name.empty())
    {
        std::lock_guard<std::mutex> lock(dylib->engine->capture_mutex);
        dylib->engine->pending.erase(dylib->pending_name);
    }
#if defined(__linux__)
    void* dso = nullptr;
    if (dylib->dylib)
    {
        if (auto sym = jit.lookup(*dylib->dylib, "__dso_handle"))
            dso = sym->toPtr<void*>();
        else
            llvm::consumeError(sym.takeError());
    }
#endif
    if (dylib->initialized)
        llvm::consumeError(jit.deinitialize(*dylib->dylib));
#if defined(__linux__)
    // Before the code is freed: the destructors of the thread_local objects are dropped.
    if (dso)
        tls_mark_dead(dso);
#endif
    if (dylib->tracker)
        llvm::consumeError(dylib->tracker->remove());
    if (dylib->dylib)
        llvm::consumeError(jit.getExecutionSession().removeJITDylib(*dylib->dylib));
    delete dylib;
}

} // extern "C"

namespace
{

std::unique_ptr<hot_jit_dylib> new_dylib(hot_jit_engine* engine, const char* id, const char* const* abs_names,
    const uint64_t* abs_values, size_t n_abs, char** out_error)
{
    auto holder = std::make_unique<hot_jit_dylib>();
    holder->engine = engine;
    llvm::orc::LLJIT& jit = *engine->jit;
    auto dylib = jit.createJITDylib(id);
    if (!dylib)
    {
        put(out_error, "cannot make a JITDylib: " + error_text(dylib.takeError()) + "\n");
        return nullptr;
    }
    holder->dylib = &*dylib;
    llvm::orc::SymbolMap symbols;
    for (size_t i = 0; i < n_abs; ++i)
        symbols[jit.mangleAndIntern(abs_names[i])] =
            llvm::orc::ExecutorSymbolDef(llvm::orc::ExecutorAddr(abs_values[i]),
                llvm::JITSymbolFlags::Exported | llvm::JITSymbolFlags::Absolute);
#if defined(__linux__)
    symbols.try_emplace(jit.mangleAndIntern("__cxa_thread_atexit"),
        llvm::orc::ExecutorAddr(reinterpret_cast<uint64_t>(&hot_cxa_thread_atexit)),
        llvm::JITSymbolFlags::Exported | llvm::JITSymbolFlags::Absolute);
#endif
#if defined(HOT_JIT_COFF_UNWIND) && defined(_MSC_VER)
    // A throw in the JIT code gives the image base of the JIT object (jit_cxx_throw_exception).
    symbols.try_emplace(jit.mangleAndIntern("_CxxThrowException"),
        llvm::orc::ExecutorAddr(reinterpret_cast<uint64_t>(&jit_cxx_throw_exception)),
        llvm::JITSymbolFlags::Exported | llvm::JITSymbolFlags::Absolute);
#endif
    if (!symbols.empty())
    {
        if (llvm::Error e = holder->dylib->define(llvm::orc::absoluteSymbols(std::move(symbols))))
        {
            put(out_error, "cannot define the absolute symbols: " + error_text(std::move(e)) + "\n");
            hot_jit_remove(holder.release());
            return nullptr;
        }
    }
    holder->tracker = holder->dylib->createResourceTracker();
    return holder;
}

hot_jit_dylib* initialize_dylib(std::unique_ptr<hot_jit_dylib> holder,
    std::chrono::steady_clock::time_point t_start, char** out_error)
{
    llvm::orc::LLJIT& jit = *holder->engine->jit;
    const auto t_added = std::chrono::steady_clock::now();
    holder->add_ms = std::chrono::duration<double, std::milli>(t_added - t_start).count();
    // Static initializers run here: for example the dynamic initializer of the class record.
    if (llvm::Error e = jit.initialize(*holder->dylib))
    {
        put(out_error, "cannot run the static initializers: " + error_text(std::move(e)) + "\n");
        hot_jit_remove(holder.release());
        return nullptr;
    }
    holder->initialized = true;
    holder->init_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_added).count();
    return holder.release();
}

} // namespace
