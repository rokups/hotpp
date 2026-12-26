// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The exceptions of a script and the report of an unhandled exception.
// These types are NOT HOT_HIDDEN. The host and the script module must use the same RTTI,
// so a "catch" in the host finds an exception that the script throws.
#pragma once

#include "hot/runtime/hidden.h"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <new>
#include <stdexcept>
#include <string>

namespace hot
{

struct ShellCore;

// The base of the exceptions that the runtime checks throw.
HOT_EXPORT_STD_BEGIN // a std base and a std member (export.h)
class HOT_EXPORT ScriptError : public std::runtime_error
{
public:
    // With HOT_TRACEBACK=1 the constructor copies the script call stack (trace.h).
    explicit ScriptError(const std::string& what);
    explicit ScriptError(const char* what);
    ~ScriptError() override;

    // The script call stack of the throw point, one frame in each line, innermost first.
    // It is empty when the traceback is off.
    const std::string& traceback() const noexcept { return traceback_; }

    // The text of what(). A script reads it as "e.Message".
    std::string Message;

private:
    std::string traceback_;
};
HOT_EXPORT_STD_END

// A null pointer or a null handle was dereferenced.
class HOT_EXPORT NullReference : public ScriptError
{
public:
    using ScriptError::ScriptError;
    ~NullReference() override;
};

// A handle cast "($C)h" met an object of another class. "h as $C" gives null instead.
class HOT_EXPORT InvalidCast : public ScriptError
{
public:
    using ScriptError::ScriptError;
    ~InvalidCast() override;
};

// "m.at(k)" on a map has no element for the key. The message has the key. An index of a vector or
// an array throws IndexOutOfRange instead.
class HOT_EXPORT KeyNotFound : public ScriptError
{
public:
    using ScriptError::ScriptError;
    ~KeyNotFound() override;
};

// An integer divide or modulo had a zero divisor (arith.h).
class HOT_EXPORT ArithmeticError : public ScriptError
{
public:
    using ScriptError::ScriptError;
    ~ArithmeticError() override;
};

// A task ended without a result because of a cancellation. User code can throw it. A task whose
// body ends with it counts as cancelled: report_unhandled does not see it. The awaiter of the
// task gets the exception with its dynamic type (task.h).
class HOT_EXPORT TaskCancelled : public ScriptError
{
public:
    using ScriptError::ScriptError;
    ~TaskCancelled() override;
};

// A reload cancelled the task: the code of the task is not live (message "task cancelled by
// reload: <what>").
class HOT_EXPORT TaskReloadCancelled : public TaskCancelled
{
public:
    using TaskCancelled::TaskCancelled;
    ~TaskReloadCancelled() override;
};

// An array index was negative or not less than the size of the array.
class HOT_EXPORT IndexOutOfRange : public ScriptError
{
public:
    IndexOutOfRange(std::size_t index, std::size_t size);
    ~IndexOutOfRange() override;
    std::size_t index() const noexcept { return index_; }
    std::size_t size() const noexcept { return size_; }

private:
    std::size_t index_;
    std::size_t size_;
};

// The check of the call depth failed: a script function was called too deep (see frame_overflow).
class HOT_EXPORT StackOverflow : public ScriptError
{
public:
    using ScriptError::ScriptError;
    ~StackOverflow() override;
};

// An integer operation in a "checked" block overflowed.
class HOT_EXPORT Overflow : public ScriptError
{
public:
    using ScriptError::ScriptError;
    ~Overflow() override;
};

// A "foreach" loop or a "ref" local saw a change of the shape of its container (foreach.h).
class HOT_EXPORT ContainerChanged : public ScriptError
{
public:
    ContainerChanged(); // "container changed during foreach"; an older module imports this symbol
    explicit ContainerChanged(const char* text);
    ~ContainerChanged() override;
};

// A member is not available: "type.New<TBase>(...)" found no constructor for the arguments, the
// type is not a class, or the module of the type is unloaded.
class HOT_EXPORT MissingMethod : public ScriptError
{
public:
    using ScriptError::ScriptError;
    ~MissingMethod() override;
};

// The names of the exceptions in a script. They are the same types as the names above.
using Exception = ScriptError;
using NullReferenceException = NullReference;
using InvalidCastException = InvalidCast;
using KeyNotFoundException = KeyNotFound;
using DivideByZeroException = ArithmeticError;
using TaskCanceledException = TaskCancelled;
using TaskReloadCanceledException = TaskReloadCancelled;
using IndexOutOfRangeException = IndexOutOfRange;
using InvalidOperationException = ContainerChanged;
using OverflowException = Overflow;
using StackOverflowException = StackOverflow;
using MissingMethodException = MissingMethod;
// A failed memory allocation is the C++ exception itself.
using OutOfMemoryException = std::bad_alloc;

// The text of what() of any caught exception. A script reads it as "e.Message".
inline std::string exception_message(const std::exception& e)
{
    return e.what();
}

// The data of an unhandled exception. The pointers are valid only during the handler call.
struct ScriptErrorReport
{
    const char* type;       // for example "hot::NullReference"
    const char* message;    // the text of what()
    const ShellCore* self;  // the object that ran the entry point, or null
    const char* class_name; // the class of "self", or "?"
    const char* traceback;  // the script call stack (trace.h); empty when HOT_TRACEBACK is 0
};

// The limit of the script call depth. A script function that is called at a depth above the limit
// throws ScriptError "stack overflow". The default is HOT_MAX_CALL_DEPTH (config.h). The largest
// value is 65519 (a larger value gives 65519). Set the limit before the script code runs. The frames of the native code
// between script calls need stack too, so a large limit needs a large stack.
HOT_EXPORT void set_max_call_depth(uint32_t limit) noexcept;
HOT_EXPORT uint32_t max_call_depth() noexcept;

using ScriptErrorHandler = std::function<void(const ScriptErrorReport&)>;

// Sets the handler of an unhandled exception. An empty function selects the default:
// one line on stderr.
HOT_EXPORT void set_script_error_handler(ScriptErrorHandler handler);
HOT_EXPORT ScriptErrorHandler script_error_handler();

// Throws ScriptError "abstract method 'C.F' called". An abstract script method and a pure native
// base method use it as the body of the slot, so a call never reaches a missing function.
[[noreturn]] HOT_EXPORT void abstract_called(const char* cls, const char* fn);

namespace detail
{

// The call depth of the calling thread (shell.h). The low 16 bits count the hot::call frames:
// the report of an error is only at the outermost frame. The high 16 bits count the script
// function frames (kScriptFrame each): a script function that is too deep throws "stack overflow".
// The thread-local count is in the host runtime, so a script module of any generation shares it.
constexpr uint32_t kScriptFrame = 1u << 16;
constexpr uint32_t kHostFrameMask = kScriptFrame - 1;
// The frames that a destructor can add above the limit during an unwind.
constexpr uint32_t kUnwindHeadroom = 16;
// The largest limit. The frames of the limit and the headroom must fit in 16 bits.
constexpr uint32_t kMaxCallDepthLimit = kHostFrameMask - kUnwindHeadroom;
#if defined(__ELF__) && (defined(__clang__) || defined(__GNUC__))
    // ELF (Linux): the count is in static TLS. A script module reads it with the initial-exec
    // model: one instruction, no call. The host runtime must be in the executable, in a library
    // that loads at the program start, or in a library that dlopen loads into the surplus of the
    // static TLS (glibc.rtld.optional_static_tls, see doc/embedding-rules.md).
    #define HOT_ELF_TLS_DEPTH 1
extern __thread uint32_t g_call_depth __attribute__((visibility("default"), tls_model("initial-exec")));

// The limit of the script frames (set_max_call_depth). A script module reads it directly.
extern uint32_t g_max_call_depth __attribute__((visibility("default")));

// The offset of g_call_depth from the thread pointer. The offset of a static TLS variable is
// the same in each thread.
HOT_EXPORT intptr_t call_depth_tp_offset() noexcept;

    #ifdef HOT_JIT_TLS_OFFSET
// The JIT links its code without TLS relocations. The jit backend defines this absolute symbol:
// its address is call_depth_tp_offset(). The compiler makes the same instruction as for
// the initial-exec model: incl %fs:(offset).
extern "C" char hot_call_depth_tp_offset[];
    #endif
#else
    // Other targets: the count is a native thread_local variable of the runtime. A module
    // reads it through an exported function, because a module cannot import TLS data on each
    // target.
    #define HOT_ELF_TLS_DEPTH 0
HOT_EXPORT uint32_t& call_depth_slot() noexcept;
HOT_EXPORT uint32_t max_call_depth_slot() noexcept;
#endif

// The limit of the script frames.
HOT_HIDDEN uint32_t max_call_depth_value() noexcept
{
#if HOT_ELF_TLS_DEPTH
    return g_max_call_depth;
#else
    return max_call_depth_slot();
#endif
}

// The count of the calling thread.
HOT_HIDDEN uint32_t& call_depth() noexcept
{
#if HOT_ELF_TLS_DEPTH && defined(HOT_JIT_TLS_OFFSET)
    return *reinterpret_cast<uint32_t*>(static_cast<char*>(__builtin_thread_pointer()) +
                                        reinterpret_cast<intptr_t>(hot_call_depth_tp_offset));
#elif HOT_ELF_TLS_DEPTH
    return g_call_depth;
#else
    return call_depth_slot();
#endif
}

// Called when a script frame starts at the limit. It throws ScriptError "stack overflow". While an
// exception unwinds the stack, a destructor can call a script function, and an exception from there
// ends the program. So during an unwind it returns, and the frame goes up to kUnwindHeadroom above
// the limit.
HOT_EXPORT void frame_overflow(uint32_t frames);
[[noreturn]] HOT_EXPORT void throw_null_reference(const char* what);
[[noreturn]] HOT_EXPORT void throw_invalid_cast(const char* from, const char* to);
[[noreturn]] HOT_EXPORT void throw_index_out_of_range(std::size_t index, std::size_t size);

// Reports the exception "ep" that no script code handled. "self" can be null.
HOT_EXPORT void report_unhandled(const ShellCore* self, std::exception_ptr ep);

} // namespace detail

} // namespace hot
