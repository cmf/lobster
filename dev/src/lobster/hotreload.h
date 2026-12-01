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
    };
    struct Statement {
        optional<string> signature;
        string file;
        int line;
        optional<size_t> main_start;
        vector<Variable> variables;
        vector<string> promotions;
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
};

extern string BeginHotReload();
extern void HotReloadMessage(const string &message);

extern pair<string, iint> RunHotReload(NativeRegistry &nfr, string fn, const string &mainfile,
                                      bool parsedump, char *const argv[],
                                      vector<string> &&program_args, const CompileOptions &copts,
                                      const RunOptions &ropts, string &error);

}  // namespace lobster

#endif  // LOBSTER_HOTRELOAD
