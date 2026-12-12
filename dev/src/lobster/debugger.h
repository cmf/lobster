#ifndef LOBSTER_DEBUGGER
#define LOBSTER_DEBUGGER

namespace lobster {

struct VM;

enum class DebugStopKind { Breakpoint, Step, Pause, Error };
enum class DebugAction { Continue, Quit, Acknowledge };

// A window returns no action if it cannot open, and only dumps if it opens.
using DebuggerWindow = optional<DebugAction> (*)(VM &, string_view reason, DebugStopKind,
                                                bool also_flex_dump);
void SetDebuggerWindow(DebuggerWindow window);
DebugAction DebugStop(VM &vm, string_view reason, DebugStopKind kind);

// A window calls this once per frame. No action means the stop is still pending.
optional<DebugAction> DebugPoll(VM &vm, DebugStopKind kind);

// Query the first slot of a global. No result means there are no debugger records.
optional<bool> DebugGlobalReadable(const VM &vm, int slot);

// The POSIX JIT hot reload session owns the text channel and statement stops.
void DebugLineHook(VM *vm, int site);
DebugAction DebugSessionStop(VM &vm, string_view reason, DebugStopKind kind,
                             DebuggerWindow window);

}  // namespace lobster

#endif  // LOBSTER_DEBUGGER
