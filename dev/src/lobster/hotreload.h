#ifndef LOBSTER_HOTRELOAD
#define LOBSTER_HOTRELOAD

#include "lobster/compiler.h"

namespace lobster {

struct HotReloadInfo {
    struct Variable {
        string name, type;
        int slot, width;
        bool predeclaration;
        vector<int> enums;
        int debug_ident = -1;
    };
    enum class DebugNameKind { Global, Local, NonSlot };
    struct DebugNames {
        // Names declared in this frame, including names with no slot or outside their scope.
        map<string, DebugNameKind, std::less<>> declarations;
        // Inherited bindings (or bindings at a top-level statement). A negative ID denotes a
        // captured local variable. Non-slot names take precedence over variable bindings.
        map<string, int, std::less<>> bindings;
        set<string, std::less<>> non_slots;
        set<string, std::less<>> namespaces;
        string current_namespace;
        bool operator==(const DebugNames &) const = default;
    };
    struct Statement {
        optional<string> signature;
        string file;
        int line;
        optional<size_t> main_start;
        vector<Variable> variables;
        vector<string> promotions;
        int debug_names = -1;
    };
    struct Field {
        string name, type;
        int slot, bits, bitoff;
        bool is_inline;
        bool operator==(const Field &) const = default;
    };
    struct ClassLayout {
        string identity, family;
        bool is_struct, is_abstract;
        vector<string> ancestors;
        int slots, family_index;
        vector<Field> fields;
        bool operator==(const ClassLayout &) const = default;
    };
    struct Class {
        string name;
        ClassLayout layout;
        type_elem_t offset, nil_offset;
        bool dispatch_complete;
        vector<int> identity_enums, field_enums, inline_structs;
    };
    struct Enumeration {
        string name, identity;
        bool flags;
        vector<pair<string, int64_t>> members;
        bool operator==(const Enumeration &) const = default;
    };
    vector<string> files;
    SourceFiles sources;
    vector<Statement> statements;
    vector<Class> classes;
    vector<Enumeration> enums;
    string static_kind;
    vector<string> duplicate_types;
    vector<type_elem_t> non_udt_offsets;
    // For collision checks only, including declarations with no live slot.
    set<string, std::less<>> debug_qualified_globals, debug_namespaces;
    vector<DebugNames> debug_names;
    vector<int> debug_function_names;
    set<pair<int, int>> debug_lines;  // File index and compiled line number.
    map<int, Line> debug_positions;   // Hook sites on lines with multiple statements.
    int debug_root = -1;
};

extern string BeginHotReload();
extern void HotReloadMessage(const string &message);

extern pair<string, iint> RunHotReload(NativeRegistry &nfr, string fn, const string &mainfile,
                                      bool parsedump, char *const argv[],
                                      vector<string> &&program_args, const CompileOptions &copts,
                                      const RunOptions &ropts, string &error);

}  // namespace lobster

#endif  // LOBSTER_HOTRELOAD
