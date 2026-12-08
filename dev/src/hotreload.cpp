#include "lobster/stdafx.h"

#if VM_JIT_MODE && !defined(_WIN32)

#include <cerrno>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#ifdef __APPLE__
    #include <libproc.h>
#endif

#include "lobster/debugger.h"
#include "lobster/hotreload.h"
#include "lobster/tonative.h"

namespace lobster {

void HotReloadMessage(const string &message) {
    fputs(message.c_str(), stderr);
    if (message.empty() || message.back() != '\n') fputc('\n', stderr);
    fflush(stderr);
}

static sigset_t ReloadSignal() {
    sigset_t signal;
    sigemptyset(&signal);
    sigaddset(&signal, SIGUSR1);
    return signal;
}

string BeginHotReload() {
    // An ignored disposition can survive exec and discard requests even while blocked.
    struct sigaction action = {};
    action.sa_handler = SIG_DFL;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGUSR1, &action, nullptr)) return "hot reload: cannot reset SIGUSR1";
    auto signal = ReloadSignal();
    if (pthread_sigmask(SIG_BLOCK, &signal, nullptr)) return "hot reload: cannot block SIGUSR1";
    HotReloadMessage(cat("hot reload: pid ", getpid()));
    return {};
}

static bool TakeReloadSignal() {
    sigset_t pending;
    if (sigpending(&pending) || sigismember(&pending, SIGUSR1) != 1) return false;
    auto signal = ReloadSignal();
    int received;
    return sigwait(&signal, &received) == 0;
}

static string_view DebugTrim(string_view text) {
    auto first = text.find_first_not_of(" \t\r");
    if (first == string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}

static string_view DebugCommandName(string_view line) {
    return line.substr(0, line.find_first_of(" \t\r"));
}

static bool DebugStoppedCommand(string_view command) {
    return command == ":bt" || command == ":frame" || command == ":locals" || command == ":c" ||
           command == ":p" || command == ":set" || command == ":step" ||
           command == ":next" || command == ":finish";
}

static void DebugReply(string output = {}) {
    if (!output.empty() && output.back() != '\n') output += '\n';
    HotReloadMessage(output + "(debug)");
}

struct DebugBreakpoint {
    size_t number;
    string file;
    int line;
    string condition;
    bool reported = false;
};

struct ReloadRequests;
struct ReloadProgram;
static bool DebugRunningCommand(string_view line, ReloadRequests &requests,
                                const ReloadProgram *program, VM *vm);

struct ReloadRequests {
    static constexpr auto waiting_env = "LOBSTER_HOT_RELOAD_WAITING";
    static constexpr auto requested_env = "LOBSTER_HOT_RELOAD_REQUESTED";
    static constexpr auto line_env = "LOBSTER_HOT_RELOAD_LINE";
    static constexpr auto breaks_env = "LOBSTER_HOT_RELOAD_BREAKPOINTS";
    static constexpr string_view reload = ":reload", restart = ":restart";

    char *const *argv;
    const bool debug_session;
    bool waiting = getenv(waiting_env) != nullptr;
    bool requested = getenv(requested_env) != nullptr;
    string line = getenv(line_env) ? getenv(line_env) : "";
    optional<string> evaluation;
    int input = STDIN_FILENO;
    const bool terminal_input = isatty(STDIN_FILENO);
    vector<DebugBreakpoint> breaks = {};
    size_t next_break = 1;

    string SaveBreaks() const {
        if (next_break == 1) return {};
        auto text = cat(next_break, "\n");
        for (auto &bp : breaks) {
            append(text, bp.number, "\n", bp.line, "\n", int(bp.reported), "\n",
                   bp.file.size(), "\n", bp.condition.size(), "\n", bp.file, bp.condition);
        }
        return text;
    }

    void LoadBreaks(string_view text) {
        auto number = [&](auto &out) {
            auto end = text.find('\n');
            if (!end || end == text.npos) return false;
            std::errc ec;
            out = parse_int<std::decay_t<decltype(out)>>(text.substr(0, end), 10, &ec);
            text.remove_prefix(end + 1);
            return ec == std::errc();
        };
        size_t next;
        if (!number(next) || !next) return;
        vector<DebugBreakpoint> loaded;
        while (!text.empty()) {
            DebugBreakpoint bp{};
            size_t file_size, condition_size;
            int reported;
            if (!number(bp.number) || !bp.number || bp.number >= next || !number(bp.line) ||
                bp.line <= 0 || !number(reported) || !number(file_size) || !file_size ||
                !number(condition_size) || file_size > text.size() ||
                condition_size > text.size() - file_size) return;
            bp.file = text.substr(0, file_size);
            bp.condition = text.substr(file_size, condition_size);
            bp.reported = reported != 0;
            text.remove_prefix(file_size + condition_size);
            loaded.push_back(std::move(bp));
        }
        next_break = next;
        breaks = std::move(loaded);
    }

    [[noreturn]] void Restart(bool wait) const {
        auto saved_breaks = debug_session ? SaveBreaks() : string();
        if (!(wait ? setenv(waiting_env, "1", 1) : unsetenv(waiting_env)) &&
            !(requested ? setenv(requested_env, "1", 1) : unsetenv(requested_env)) &&
            !(!line.empty() ? setenv(line_env, line.c_str(), 1) : unsetenv(line_env)) &&
            (!debug_session || !(saved_breaks.empty() ? unsetenv(breaks_env) :
                                  setenv(breaks_env, saved_breaks.c_str(), 1)))) {
            const char *path = argv[0];
            #ifdef __APPLE__
                char executable[PROC_PIDPATHINFO_MAXSIZE];
                if (proc_pidpath(getpid(), executable, sizeof(executable)) > 0) path = executable;
            #elif defined(__linux__)
                path = "/proc/self/exe";
            #endif
            fflush(stdout);
            fflush(stderr);
            execv(path, argv);
        }
        HotReloadMessage(cat("hot reload: cannot restart: ", string_view(strerror(errno))));
        _exit(1);  // Do not return to the old VM or throw through JIT frames.
    }

    // A handler returns true to stop reading. In particular, never take bytes belonging to
    // the next command past :restart, :c, or a line queued for evaluation.
    void ReadLines(int timeout, const auto &handle) {
        for (;;) {
            pollfd fd { input, POLLIN, 0 };
            if (poll(&fd, 1, timeout) <= 0) return;
            if (terminal_input && tcgetpgrp(input) != getpgrp()) {
                // Leave the terminal to the foreground job, without spinning while waiting.
                if (timeout) poll(nullptr, 0, timeout);
                return;
            }
            timeout = 0;
            char c;
            auto n = read(input, &c, 1);
            if (n != 1) {
                // Ctrl-D on an empty terminal line does not close the input.
                if (n == 0 ? !terminal_input : (errno != EINTR && errno != EAGAIN)) input = -1;
                return;
            }
            if (c == '\n') {
                auto complete = std::exchange(line, {});
                if (handle(std::move(complete))) return;
            } else if (line != "#" || !waiting) {
                line += c;
                if (waiting && !debug_session && !reload.starts_with(line) &&
                    !restart.starts_with(line))
                    line = "#";
            }
        }
    }

    void Collect(int timeout, bool collect_signal, const ReloadProgram *program = nullptr,
                 VM *vm = nullptr) {
        if (collect_signal && TakeReloadSignal()) requested = true;
        if (evaluation) return;
        ReadLines(requested ? 0 : timeout, [&](string complete) {
            if (complete == reload) requested = true;
            else if (complete == restart) {
                if (vm && vm->debug_step_depth)
                    DebugReply("debug: pending step or pause cancelled by restart");
                Restart(waiting);
            } else if (debug_session && DebugRunningCommand(complete, *this, program, vm))
                return false;
            else if (!waiting) {
                evaluation = std::move(complete);
                return true;
            }
            return false;
        });
    }

    void Wait() {
        // SIGUSR1 stays blocked, so it does not interrupt poll.
        do { Collect(50, true); } while (!requested);
        requested = false;
    }
};

static void Refuse(const string &cause) {
    HotReloadMessage(cat("hot reload refused: ", cause, "; restart the program to apply changes"));
}

struct ReloadProgram {
    HotReloadInfo info;
    TCCModule module;
    const VMMetaData *meta = nullptr;
    const fun_base_t *vtables = nullptr;
    const object_dec_t *object_decs = nullptr;
    LString **constant_strings = nullptr;
    fun_base_t entry = nullptr;
    optional<size_t> evaluation;
    // The main file line the evaluated line was compiled at.
    int evaluation_line = 0;

    // The inserted statement is not part of the program's own statement sequence.
    size_t CodeOrdinal(size_t ordinal) const {
        return ordinal + (evaluation && ordinal >= *evaluation);
    }
    size_t ProgramOrdinal(size_t ordinal) const {
        return ordinal - (evaluation && ordinal > *evaluation);
    }
    size_t StatementCount() const { return info.statements.size() - evaluation.has_value(); }
    const HotReloadInfo::Statement &Statement(size_t ordinal) const {
        return info.statements[CodeOrdinal(ordinal)];
    }

    string CompileCode(NativeRegistry &nfr, string_view filename, CompileOptions options,
                       string &code, string *dump = nullptr, string_view source = {}) {
        options.hot_reload_info = &info;
        #ifdef USE_EXCEPTION_HANDLING
        try {
        #endif
            return Compile(nfr, filename, source, options, code, dump);
        #ifdef USE_EXCEPTION_HANDLING
        } catch (const string &s) {
            return s;
        }
        #endif
    }

    string Link(NativeRegistry &nfr, const string &code) {
        const char *names[] = { "compiled_entry_point", "vtables", "object_decs",
                                "const_strings", "vmmeta", nullptr };
        vector<void *> exports;
        string error;
        auto start = SecondsSinceStart();
        module = CompileTCC(code.c_str(), error, nfr.jit_imports.data(), names, exports);
        if (!module || !error.empty()) return "libtcc JIT error: " + error;
        LOG_INFO("time to tcc (seconds): ", SecondsSinceStart() - start);
        entry = (fun_base_t)exports[0];
        vtables = (fun_base_t *)exports[1];
        object_decs = (object_dec_t *)exports[2];
        constant_strings = (LString **)exports[3];
        meta = (const VMMetaData *)exports[4];
        if (!meta || meta->code_version != LOBSTER_CODE_FORMAT_VERSION)
            return "code is from a different version of Lobster";
        return {};
    }
};

static const TypeInfo &ReloadType(const ReloadProgram &program, type_elem_t offset) {
    return *(const TypeInfo *)(program.meta->type_table.data() + offset);
}

static string RepresentationKey(const ReloadProgram &program, const TypeInfo &type) {
    string key;
    auto t = &type;
    for (;;) {
        // A struct is named by its identity. Its inline layout is checked separately.
        append(key, t->is_nil ? "?" : "!", (int)(RTIsStruct(t->t) ? RTT_STRUCT_S : t->t), ";");
        if (t->t != RTT_VECTOR) break;
        t = &ReloadType(program, t->subt);
    }
    if (t->t == RTT_FUNCTION) return {};
    // A typeid has an integer slot, but its vector type must not match an int vector.
    if (t->IsTypeId()) key += "typeid";
    if (RTIsUDT(t->t)) {
        auto &identity = program.info.classes[t->structidx].layout.identity;
        if (identity.empty()) return {};
        key += identity;
    }
    if (t->t == RTT_INT && t->enumidx >= 0) key += program.info.enums[t->enumidx].identity;
    return key;
}

// Index the new types by identity, and check each needed layout only once per pass.
struct StateTypes {
    using Class = HotReloadInfo::Class;
    using Enum = HotReloadInfo::Enumeration;
    const ReloadProgram &old, &next;
    map<string_view, const Class *> next_classes;
    map<string_view, const Enum *> next_enums;
    map<string, type_elem_t> representations;
    set<int> checked_classes, checked_enums;
    set<string_view> checked_families;
    map<type_elem_t, type_elem_t> offsets;

    StateTypes(const ReloadProgram &old, const ReloadProgram &next) : old(old), next(next) {
        // CheckCode already rejects duplicate class and enum identities.
        for (auto &c : next.info.classes) {
            if (!c.layout.identity.empty()) next_classes.emplace(c.layout.identity, &c);
        }
        for (auto &e : next.info.enums) next_enums.emplace(e.identity, &e);
        for (auto offset : next.info.non_udt_offsets) {
            auto key = RepresentationKey(next, ReloadType(next, offset));
            if (key.empty()) continue;
            auto [it, added] = representations.emplace(std::move(key), offset);
            if (!added) it->second = TYPE_ELEM_UNDEFINED;
        }
    }

    string CheckEnum(int index) {
        if (!checked_enums.insert(index).second) return {};
        auto &e = old.info.enums[index];
        auto it = next_enums.find(e.identity);
        if (it == next_enums.end() || e != *it->second) return cat("enum changed: ", e.name);
        return {};
    }

    string CheckEnums(const vector<int> &enums) {
        for (auto index : enums) {
            if (auto cause = CheckEnum(index); !cause.empty()) return cause;
        }
        return {};
    }

    string CheckClass(int index) {
        if (!checked_classes.insert(index).second) return {};
        auto &c = old.info.classes[index];
        auto &layout = c.layout;
        auto it = next_classes.find(layout.identity);
        if (it == next_classes.end() || layout != it->second->layout ||
            !it->second->dispatch_complete || (layout.family_index >= 0 && layout.family.empty()) ||
            std::any_of(layout.ancestors.begin(), layout.ancestors.end(),
                        [](auto &id) { return id.empty(); }) ||
            std::any_of(layout.fields.begin(), layout.fields.end(),
                        [](auto &f) { return f.type.empty(); }))
            return cat("type changed: ", c.name);
        if (auto cause = CheckEnums(c.identity_enums); !cause.empty()) return cause;
        if (auto cause = CheckEnums(c.field_enums); !cause.empty()) return cause;
        for (auto child : c.inline_structs) {
            if (auto cause = CheckClass(child); !cause.empty()) return cause;
        }
        auto &family = c.layout.family;
        if (!family.empty() && checked_families.insert(family).second) {
            // The stored family index can name any member, even one not in use now.
            auto count = [&](const Class &member) { return member.layout.family == family; };
            auto &members = old.info.classes;
            auto &new_members = next.info.classes;
            if (std::count_if(members.begin(), members.end(), count) !=
                std::count_if(new_members.begin(), new_members.end(), count))
                return cat("type changed: ", c.name);
            for (auto [i, member] : enumerate(members)) {
                if (count(member)) {
                    if (auto cause = CheckClass((int)i); !cause.empty()) return cause;
                }
            }
        }
        return {};
    }

    string MapObject(VM &vm, const DynAlloc &obj, type_elem_t &mapped) {
        if (auto it = offsets.find(obj.tti); it != offsets.end()) {
            mapped = it->second;
            return {};
        }
        auto &type = obj.ti(vm);
        if (type.t == RTT_CLASS) {
            if (auto cause = CheckClass(type.structidx); !cause.empty()) return cause;
            auto &c = old.info.classes[type.structidx];
            auto target = next_classes.find(c.layout.identity)->second;
            mapped = type.is_nil ? target->nil_offset : target->offset;
        } else {
            if (type.t == RTT_VECTOR) {
                auto elem = &vm.GetTypeInfo(type.subt);
                if (RTIsStruct(elem->t)) {
                    if (auto cause = CheckClass(elem->structidx); !cause.empty()) return cause;
                }
                while (elem->t == RTT_VECTOR) elem = &vm.GetTypeInfo(elem->subt);
                if (elem->t == RTT_INT && elem->enumidx >= 0) {
                    if (auto cause = CheckEnum(elem->enumidx); !cause.empty()) return cause;
                } else if (RTIsUDT(elem->t)) {
                    if (auto cause = CheckEnums(old.info.classes[elem->structidx].identity_enums);
                        !cause.empty()) return cause;
                }
            }
            // Codegen places the fixed entries first, ending with the second string entry.
            if (obj.tti <= TYPE_ELEM_STRING_CONST) mapped = obj.tti;
            else {
                auto it = representations.find(RepresentationKey(old, type));
                mapped = it == representations.end() ? TYPE_ELEM_UNDEFINED : it->second;
            }
        }
        if (mapped < 0) return cat("type changed: ", vm.ProperTypeName(type));
        offsets.emplace(obj.tti, mapped);
        return {};
    }
};

// Functions store code addresses, and typeids store offsets into one compile's type table.
// With slots, inspect a value. Without slots, inspect the type of a vector element.
static const char *UnmappedValue(VM &vm, const TypeInfo &type, const void *slots,
                                 bool check_typeids = true);

static const char *UnmappedField(VM &vm, const TypeInfo &type, const void *slots,
                                 bool check_typeids = true) {
    const char *found = nullptr;
    vm.ForEachField(type, [&](const FieldInfo &f) {
        if (!found && !f.bits)
            found = UnmappedValue(vm, vm.GetTypeInfo(f.type),
                                  slots ? SubSlots(slots, f.slot) : nullptr, check_typeids);
    });
    return found;
}

static const char *UnmappedValue(VM &vm, const TypeInfo &type, const void *slots,
                                 bool check_typeids) {
    if (check_typeids && type.IsTypeId()) return "typeid";
    if (type.t == RTT_FUNCTION && (!slots || LoadSlot(slots, 0).True())) return "function";
    if (!RTIsStruct(type.t)) return nullptr;
    if (type.IsFamilyStruct()) {
        if (slots) return UnmappedField(vm, vm.FamilyDynType(type, slots), slots, check_typeids);
        auto &root = vm.GetTypeInfo(type.family_root);
        for (auto offset : span(root.FamilyMembers(), (size_t)root.family_size)) {
            auto &member = vm.GetTypeInfo(offset);
            // Keep checking functions across the whole family. Check typeids only in
            // concrete members that can inhabit the vector element or inline field.
            bool can_hold_member = false;
            if (check_typeids && !member.IsAbstractFamilyStruct()) {
                auto base = &member;
                while (base != &type && base != &root) base = &vm.GetTypeInfo(base->superclass);
                can_hold_member = base == &type;
            }
            if (auto value = UnmappedField(vm, member, nullptr, can_hold_member)) return value;
        }
        return nullptr;
    }
    return UnmappedField(vm, type, slots, check_typeids);
}

struct HotReloadSession {
    string_view filename;
    const CompileOptions &options;
    const size_t global_capacity;
    ReloadRequests &requests;
    vector<ReloadProgram> programs;
    optional<ReloadProgram> candidate;
    size_t active = 0, plain = 0;
    bool evaluating = false;
    optional<size_t> debug_frame = std::nullopt;
    bool debug_pause = false;

    void DebugArm(VM &vm) const {
        if (!vm.debug_armed && !requests.breaks.empty()) {
            auto &positions = programs[active].info.debug_positions;
            for (auto [i, frame] : enumerate(vm.fun_id_stack)) {
                auto caller = i + 1 < vm.fun_id_stack.size();
                auto loc = caller ? Line{ vm.fun_id_stack[i + 1].line,
                                          vm.fun_id_stack[i + 1].fileidx } : vm.last;
                auto site = caller ? frame.debug_position : vm.debug_position;
                auto it = positions.find(site);
                if (it != positions.end() && it->second == loc) {
                    frame.debug_line = loc;
                    frame.debug_site = site;
                }
            }
        }
        vm.debug_armed = !requests.breaks.empty() || vm.debug_step_depth != 0;
    }

    size_t Resume(const VM &vm) const {
        return programs[active].ProgramOrdinal(vm.hot_reload_resume);
    }

    string CheckCode(VM &vm, const ReloadProgram &next) const {
        auto &old = programs[active];
        for (auto info : { &old.info, &next.info }) {
            if (!info->static_kind.empty()) return cat("program uses ", info->static_kind);
            if (!info->duplicate_types.empty())
                return cat("duplicate type identity: ", info->duplicate_types.front());
        }
        auto ordinal = Resume(vm);
        for (size_t i = 0; i < ordinal; i++) {
            auto &s = old.Statement(i);
            if (i >= next.StatementCount() || !s.signature || s.signature != next.Statement(i).signature)
                return cat("completed statement changed at ", s.file, ":", s.line);
            auto &vars = next.Statement(i).variables;
            if (s.variables.size() != vars.size())
                return cat("definitions changed at ", s.file, ":", s.line);
            for (auto [j, v] : enumerate(s.variables)) {
                auto &w = vars[j];
                if (v.name != w.name || v.type != w.type || v.width != w.width)
                    return cat("type or definition changed for variable ", v.name);
            }
        }
        if (ordinal >= next.StatementCount()) return "the running statement is missing";
        for (auto stmt : { &old.Statement(ordinal), &next.Statement(ordinal) }) {
            if (!stmt->promotions.empty())
                return cat("live promotion of ", stmt->promotions.front());
        }
        if (next.evaluation) {
            auto &promotions = next.info.statements[*next.evaluation].promotions;
            if (!promotions.empty()) return cat("live promotion of ", promotions.front());
        }
        if (next.meta->specidents.size() > global_capacity) return "not enough global slots";
        return {};
    }

    using Fixups = vector<pair<DynAlloc *, type_elem_t>>;

    string CheckState(VM &vm, const ReloadProgram &next, Fixups *fixups = nullptr) const {
        if (vm.workers_started) return "worker threads have started";
        auto &old = programs[active];
        StateTypes types(old, next);
        for (size_t i = 0; i < Resume(vm); i++) {
            auto &new_vars = next.Statement(i).variables;
            for (auto [j, v] : enumerate(old.Statement(i).variables)) {
                if (v.type.empty()) {
                    if (!v.width) continue;
                    // No stable identity. Only nil can transfer, and both types must allow it.
                    auto &type = vm.GetVarTypeInfo(v.slot);
                    auto next_offset = next.meta->specidents[new_vars[j].slot].typeidx;
                    if (!type.is_nil || vm.fvars_ptr[v.slot].refnil() ||
                        !ReloadType(next, (type_elem_t)next_offset).is_nil)
                        return cat("type changed: ", vm.ProperTypeName(type));
                    continue;
                }
                if (auto cause = types.CheckEnums(v.enums); !cause.empty()) return cause;
                if (!v.width) continue;
                auto &type = vm.GetVarTypeInfo(v.slot);
                // A pre-declaration writes no value. Its initializer has its own statement.
                if (!v.predeclaration) {
                    if (auto value = UnmappedValue(vm, type, vm.fvars_ptr + v.slot))
                        return cat(value, " value in variable ", v.name);
                }
                if (RTIsStruct(type.t)) {
                    if (auto cause = types.CheckClass(type.structidx); !cause.empty()) return cause;
                }
            }
        }
        for (auto allocation : vm.pool.findleaks()) {
            auto obj = (DynAlloc *)allocation;
            auto &type = obj->ti(vm);
            if (type.t == RTT_VECTOR) {
                auto elem = &vm.GetTypeInfo(type.subt);
                auto leaf = elem;
                while (leaf->t == RTT_VECTOR) leaf = &vm.GetTypeInfo(leaf->subt);
                // Keep the function check through nested vectors. An inner vector's
                // typeids are checked at its own allocation, not through a reference.
                if (auto value = UnmappedValue(vm, *leaf, nullptr, leaf == elem))
                    return cat("live vector of ", value, "s: ", vm.ProperTypeName(type));
            }
            type_elem_t mapped;
            if (auto cause = types.MapObject(vm, *obj, mapped); !cause.empty()) return cause;
            if (type.t == RTT_CLASS) {
                if (auto value = UnmappedField(vm, type, ((LObject *)obj)->FieldSlots()))
                    return cat(value, " value in object of type ", vm.StructName(type));
            }
            if (fixups && obj->tti != mapped) fixups->emplace_back(obj, mapped);
        }
        return {};
    }

    string CompileEvaluation(VM &vm, string_view line, ReloadProgram &next,
                             CompileOptions opts, string &code) {
        auto &base = programs[plain];
        auto ordinal = Resume(vm);
        auto start = base.Statement(ordinal).main_start;
        if (!start) return "the running statement does not start in the main file";
        if (line.find('\0') != string_view::npos) return "a line cannot contain a NUL byte";
        auto first = line.find_first_not_of(" \t\r");
        if (first == string_view::npos) return "nothing to evaluate";
        line.remove_prefix(first);
        opts.hot_reload_sources = &base.info.sources;
        opts.hot_reload_eval_start = *start;
        auto &source = *base.info.sources.find(filename)->second.second;
        auto compile = [&](const string &inserted, size_t comment_end = 0) {
            auto text = source;
            text.insert(*start, inserted);
            opts.hot_reload_eval_end = *start + inserted.size();
            opts.hot_reload_eval_comment_end = comment_end ? *start + comment_end : 0;
            code.clear();
            return next.CompileCode(vm.vma.nfr, filename, opts, code, nullptr, text);
        };
        // End line comments before the closing parenthesis without adding a source line.
        auto wrapped = cat("print(", line);
        auto error = compile(wrapped + ")\n", wrapped.size());
        if (!error.empty()) error = compile(cat(line, "\n"));
        if (!error.empty()) return error;
        auto &statements = next.info.statements;
        if (statements.size() != base.StatementCount() + 1 ||
            !statements[ordinal].main_start || *statements[ordinal].main_start < *start ||
            *statements[ordinal].main_start >= opts.hot_reload_eval_end ||
            !statements[ordinal].variables.empty() ||
            statements[ordinal + 1].main_start != opts.hot_reload_eval_end)
            return "a line must add exactly one statement before the running statement";
        next.evaluation = ordinal;
        next.evaluation_line = 1 + (int)std::count(source.begin(), source.begin() + *start, '\n');
        return {};
    }

    bool Poll(VM &vm) {
        requests.Collect(0, evaluating || !vm.hot_reload_pending, &programs[plain], &vm);
        // Let a nested loop return on a new request. Apply it only after evaluation ends.
        if (evaluating) return requests.requested || requests.evaluation.has_value();
        if (vm.hot_reload_pending) return true;
        auto reload = std::exchange(requests.requested, false);
        if (!reload && !requests.evaluation) return false;
        auto line = reload ? std::nullopt : std::exchange(requests.evaluation, std::nullopt);
        if (vm.workers_started) {
            Refuse("worker threads have started");
            return false;
        }
        ReloadProgram next;
        auto compile_options = options;
        // The requested program can fail to compile; never rewrite an editor's index here.
        compile_options.index_file.clear();
        string code;
        auto error = line ? CompileEvaluation(vm, *line, next, compile_options, code)
                          : next.CompileCode(vm.vma.nfr, filename, compile_options, code);
        if (error.empty()) error = next.Link(vm.vma.nfr, code);
        if (!error.empty()) {
            HotReloadMessage(cat(line ? "hot reload evaluation: " : "hot reload compile error: ",
                                 error));
            return false;
        }
        auto cause = CheckCode(vm, next);
        if (cause.empty()) cause = CheckState(vm, next);
        if (!cause.empty()) {
            Refuse(cause);
            return false;
        }
        candidate = std::move(next);
        vm.hot_reload_pending = true;
        return true;
    }

    void Swap(VM &vm, size_t index, bool evaluate, const Fixups &fixups) {
        assert(vm.fvar_def_backup.empty() && vm.fun_id_stack.empty());
        auto ordinal = Resume(vm);
        auto &old = programs[active];
        auto &next = programs[index];
        vector<Value> slots(global_capacity, NilVal());
        for (size_t i = 0; i < ordinal; i++) {
            auto &vars = old.Statement(i).variables;
            auto &new_vars = next.Statement(i).variables;
            for (auto [j, v] : enumerate(vars)) {
                std::copy_n(vm.fvars_ptr + v.slot, v.width, slots.begin() + new_vars[j].slot);
            }
        }
        // All checks and allocations are complete. No VM code runs during the swap.
        for (auto [obj, mapped] : fixups) obj->tti = mapped;
        active = index;
        std::copy(slots.begin(), slots.end(), vm.fvars_ptr);
        vm.vma.meta = next.meta;
        vm.typetable = next.meta->type_table.data();
        vm.vma.native_vtables = next.vtables;
        vm.vma.object_decs = next.object_decs;
        vm.vma.constant_strings = next.constant_strings;
        vm.vma.jit_entry = next.entry;
        vm.udt_lookup.clear();
        vm.last = { -1, -1 };
        if (requests.debug_session) DebugArm(vm);
        vm.hot_reload_resume = (int)(evaluate ? *next.evaluation : next.CodeOrdinal(ordinal));
    }

    void Apply(VM &vm) {
        assert(vm.hot_reload_left && vm.hot_reload_pending);
        Fixups fixups;
        if (evaluating) {
            fflush(stdout);
            auto cause = CheckCode(vm, programs[plain]);
            if (cause.empty()) cause = CheckState(vm, programs[plain], &fixups);
            if (cause.empty()) Swap(vm, plain, false, fixups);
            else {
                // Skip the evaluated line even when its module must stay active.
                vm.hot_reload_resume = (int)programs[active].CodeOrdinal(Resume(vm));
                HotReloadMessage(cat("hot reload: cannot restore program after evaluation: ", cause,
                                     "; line numbers are shifted until the next reload"));
            }
            evaluating = false;
            return;
        }
        assert(candidate);
        if (auto cause = CheckState(vm, *candidate, &fixups); !cause.empty()) {
            Refuse(cause);
            candidate.reset();
            return;
        }
        evaluating = candidate->evaluation.has_value();
        programs.push_back(std::move(*candidate));
        candidate.reset();
        Swap(vm, programs.size() - 1, evaluating, fixups);
        if (!evaluating) {
            programs[plain].info.sources.clear();
            plain = active;
            HotReloadMessage("hot reload: reloaded");
        }
    }
};

static const VM::FunStack &DebugFrame(const VM &vm, size_t index) {
    return vm.fun_id_stack[vm.fun_id_stack.size() - 1 - index];
}

// The frame's current statement: for a caller, the statement of its call.
static Line DebugLine(const VM &vm, size_t index) {
    if (!index) return vm.last;
    auto &callee = DebugFrame(vm, index - 1);
    return { callee.line, callee.fileidx };
}

static Line DebugSourceLocation(const ReloadProgram &program, Line loc) {
    if (program.evaluation && loc.fileidx == 0 && loc.line > program.evaluation_line) loc.line--;
    return loc;
}

static string DebugLocation(const VM &vm, size_t index) {
    auto &meta = *vm.vma.meta;
    Line loc = DebugLine(vm, index);
    // The evaluated line was compiled into the main file before the running statement.
    // The evaluated line itself reports the running statement's line.
    auto &session = *vm.hot_reload_session;
    if (session.evaluating) loc = DebugSourceLocation(session.programs[session.active], loc);
    string_view file = vm.vma.programname;
    if (loc.fileidx >= 0 && (size_t)loc.fileidx < meta.file_names.size()) {
        file = meta.file_names[loc.fileidx];
    }
    return cat(file, ":", loc.line);
}

static string_view DebugFunction(const VM &vm, size_t index) {
    auto &meta = *vm.vma.meta;
    if (vm.fun_id_stack.empty()) return "program";
    auto sf_idx = *DebugFrame(vm, index).funstartinfo;
    return meta.function_names[meta.subfunctions_to_function[sf_idx]];
}

// Visit only initialized, in-scope slots. A visitor can refuse a slot without reading it.
static void DebugVisibleVars(VM &vm, size_t index, const auto &visit) {
    // A newer activation can replace the VM-wide slots of captured variables.
    set<const Value *> newer_slots;
    for (size_t i = 0; i < index; i++) {
        auto &frame = DebugFrame(vm, i);
        vm.DumpStackFrame(frame.funstartinfo + 1, frame.locals,
            [&](VM &, string_view_nt, const TypeInfo &, Value *x) { newer_slots.insert(x); });
    }
    auto &frame = DebugFrame(vm, index);
    auto fip = frame.funstartinfo + 1;
    auto nargs = *fip++;
    auto args = fip;
    fip += nargs;
    auto ndef = *fip++;
    auto defs = fip;
    auto scopes = defs + ndef;
    auto borrowed = scopes + ndef * 3;
    auto dump = [&](Value *locals, int slot, int &j, int &jl, bool visible, bool borrow) {
        vm.DumpVar(locals, slot, j, jl, [&](VM &, string_view_nt name, const TypeInfo &type,
                                           Value *x) {
            if (visible) visit(name.sv, type, x, borrow, newer_slots.count(x) != 0,
                               vm.vma.meta->specidents[slot].global != 0);
        });
    };
    // Parameters are always set.
    int jl = 0;
    for (int j = 0; j < nargs;) dump(frame.locals, args[j], j, jl, true, borrowed[j]);
    // This slot can still hold a value from an earlier activation of the scope.
    auto loc = DebugLine(vm, index);
    for (int j = 0, jd = 0; j < ndef;) {
        auto scope = scopes + j * 3;
        bool visible = scope[1] >= 0 && scope[0] == loc.fileidx && scope[1] < loc.line &&
                       loc.line <= scope[2];
        dump(jl ? frame.locals + jl : frame.locals, defs[j], j, jd, visible, borrowed[nargs + j]);
    }
}

static void DebugPrintValue(VM &vm, string &out, const TypeInfo &type, const void *slots,
                            PrintPrefs prefs) {
    if (RTIsStruct(type.t)) vm.StructToString(out, prefs, type, slots);
    else LoadSlot(slots, 0).ToString(vm, out, type, prefs);
}

static string DebugLocals(VM &vm, size_t index) {
    string output, error;
    DebugVisibleVars(vm, index, [&](string_view name, const TypeInfo &type, Value *x,
                                    bool borrowed, bool shadowed, bool) {
        if (!error.empty()) return;
        if (shadowed && !borrowed) {
            error = cat("debug error: local ", name, " is shadowed in a newer frame");
            return;
        }
        append(output, name, " = ");
        if (borrowed) output += "<borrowed>";
        else DebugPrintValue(vm, output, type, x, { 1, 20, true, -1 });
        output += '\n';
    });
    return error.empty() ? output : error;
}

static string_view DebugIdentifier(string_view &path) {
    auto letter = [](unsigned char c) { return isalpha(c) || c == '_' || c >= 0x80; };
    if (path.empty() || !letter(path.front())) return {};
    size_t n = 1;
    while (n < path.size() && (letter(path[n]) || isdigit((unsigned char)path[n]))) n++;
    auto name = path.substr(0, n);
    path.remove_prefix(n);
    return name;
}

static string_view DebugIndex(string_view &path, iint &index) {
    auto end = path.find(']');
    if (end == path.npos) return "expected a closing bracket";
    auto text = DebugTrim(path.substr(1, end - 1));
    if (text.empty()) return "expected an integer index";
    std::errc ec;
    index = parse_int<iint>(text, 10, &ec);
    if (ec != std::errc()) return "expected an integer index";
    path.remove_prefix(end + 1);
    return {};
}

static string_view DebugPathSyntax(string_view path) {
    if (DebugIdentifier(path).empty()) return "expected a path";
    while (!path.empty()) {
        if (path.front() == '.') {
            path.remove_prefix(1);
            if (DebugIdentifier(path).empty()) return "expected a field name";
        } else if (path.front() == '[') {
            iint index;
            if (auto error = DebugIndex(path, index); !error.empty()) return error;
        } else {
            return "invalid path";
        }
    }
    return {};
}

// The lexer can join a namespace and the next identifier while walking fields.
// The path starts after the resolved name. Use the full namespace set for its fields.
static string_view DebugPathNamespace(string_view path, const HotReloadInfo &info) {
    string_view run;
    while (!path.empty()) {
        if (path.starts_with('[')) {
            auto end = path.find(']');
            if (end == path.npos) break;
            path.remove_prefix(end + 1);
            run = {};
        } else if (path.starts_with('.')) {
            path.remove_prefix(1);
            if (run.empty()) run = path;
            auto segment = DebugIdentifier(path);
            if (segment.empty()) break;
            if (!path.starts_with('.')) continue;
            if (info.debug_namespaces.count(segment)) return segment;
            auto prefix = run.substr(0, run.size() - path.size());
            if (prefix != segment && info.debug_namespaces.count(prefix)) return prefix;
        } else {
            break;
        }
    }
    return {};
}

struct DebugSlot {
    void *slots = nullptr;
    const TypeInfo *type = nullptr;  // The declared type of this path, not the backing type.
    optional<FieldInfo> packed;
    const TypeInfo *storage_type = nullptr;  // Set when a step gives the backing type separately.
};

static string DebugResolvePathStart(VM &vm, size_t index, string_view &path, DebugSlot &slot) {
    auto full_path = path;
    auto name = DebugIdentifier(path);
    if (name.empty()) return "expected a path";
    auto &session = *vm.hot_reload_session;
    auto &info = session.programs[session.active].info;
    const HotReloadInfo::DebugNames *function = nullptr, *scope = nullptr;
    if (!vm.fun_id_stack.empty()) {
        auto sf = *DebugFrame(vm, index).funstartinfo;
        if (sf >= 0 && (size_t)sf < info.debug_function_names.size()) {
            auto fn_names = info.debug_function_names[sf];
            if (fn_names >= 0) function = &info.debug_names[fn_names];
            auto stmt_names = fn_names;
            if (sf == info.debug_root) {
                stmt_names = (size_t)vm.hot_reload_resume < info.statements.size()
                                 ? info.statements[vm.hot_reload_resume].debug_names : -1;
            }
            if (stmt_names >= 0) scope = &info.debug_names[stmt_names];
        }
    }
    if (!function || !scope) return "name is not available in this frame";
    using Kind = HotReloadInfo::DebugNameKind;
    auto &declarations = function->declarations;
    auto declared = [&](string_view token) {
        auto it = declarations.find(token);
        if (!scope->current_namespace.empty() && token.find('.') == token.npos) {
            // The parser can resolve a bare token to an explicitly qualified local.
            auto qualified = declarations.find(cat(scope->current_namespace, ".", token));
            if (qualified != declarations.end() &&
                (it == declarations.end() || qualified->second >= it->second)) return qualified;
        }
        return it;
    };
    auto non_slot = [&](string_view token) {
        auto it = declared(token);
        return scope->non_slots.count(token) ||
               (it != declarations.end() && it->second == Kind::NonSlot);
    };
    auto non_slot_error = [&](string_view token) {
        return cat("name ", token, " can refer to a value without a variable slot");
    };
    // Refuse a declaration prefix followed by a qualified global or namespace prefix.
    // This check includes the entire program, independent of what the lexer would join here.
    string_view declaration_prefix, declaration_kind;
    auto prefix = name, token = name;
    for (auto rest = path; rest.starts_with('.');) {
        if (declaration_prefix.empty()) {
            auto decl = declared(prefix);
            auto bound = scope->bindings.find(prefix);
            if (non_slot(prefix)) declaration_kind = "non-slot";
            else if ((decl != declarations.end() && decl->second == Kind::Local) ||
                     (bound != scope->bindings.end() && bound->second < 0))
                declaration_kind = "local";
            else if (decl != declarations.end()) declaration_kind = "global";
            if (!declaration_kind.empty()) declaration_prefix = prefix;
        }
        // As in Lex, consume another segment only when the token is a known namespace here.
        bool join = token.size() == prefix.size() && scope->namespaces.count(token);
        rest.remove_prefix(1);
        if (DebugIdentifier(rest).empty()) break;
        prefix = full_path.substr(0, full_path.size() - rest.size());
        if (!declaration_prefix.empty()) {
            if (info.debug_qualified_globals.count(prefix))
                return cat(declaration_kind, " name ", declaration_prefix,
                           " collides with global ", prefix);
            if (info.debug_namespaces.count(prefix))
                return cat(declaration_kind, " name ", declaration_prefix,
                           " collides with namespace ", prefix);
        }
        if (join) token = prefix;
    }

    auto binding = scope->bindings.find(name);
    if (token == name) {
        if (non_slot(name)) return non_slot_error(name);
        auto declaration = declared(name);
        auto kind = declaration == declarations.end() ? optional<Kind>{} : declaration->second;
        bool local = kind == Kind::Local || (binding != scope->bindings.end() && binding->second < 0);
        if (local) {
            string_view local_error;
            auto local_name = kind == Kind::Local ? string_view(declaration->first) : name;
            DebugVisibleVars(vm, index, [&](string_view spelling, const TypeInfo &type, Value *x,
                                            bool borrowed, bool shadowed, bool global) {
                if (global || spelling != local_name) return;
                if (borrowed) local_error = "borrowed local";
                else if (shadowed) local_error = "local is shadowed in a newer frame";
                else slot = { x, &type, {} };
            });
            if (!local_error.empty()) return string(local_error);
            if (!slot.type) return cat("local ", name, " is not available here");
            return {};
        }
        if (binding == scope->bindings.end()) {
            if (kind == Kind::Global) return cat("global ", name, " is not available here");
            return "unknown name";
        }
    } else {
        if (non_slot(token)) return non_slot_error(token);
        binding = scope->bindings.find(token);
        if (binding == scope->bindings.end() || binding->second < 0)
            return cat("qualified name ", token, " is not available here");
        path = full_path.substr(token.size());
    }

    // Only completed definitions of the declaration the parser selected own live global slots.
    for (int i = 0; i < vm.hot_reload_resume; i++) {
        for (auto &var : info.statements[i].variables) {
            if (!var.predeclaration && var.debug_ident == binding->second) {
                slot = { vm.fvars_ptr + var.slot, &vm.GetVarTypeInfo(var.slot), {} };
                return {};
            }
        }
    }
    return cat("global ", token, " is not available here");
}

// A vector view can change an element's static type without changing its slots.
// Require the type checker's representation-preserving conversions before using the view.
static bool DebugTypeFits(VM &vm, const TypeInfo *type, const TypeInfo *storage) {
    while (type != storage) {
        if (type->t != storage->t) return false;
        if (type->t == RTT_VECTOR) {
            type = &vm.GetTypeInfo(type->subt);
            storage = &vm.GetTypeInfo(storage->subt);
        } else if (RTIsUDT(type->t)) {
            if (RTIsStruct(type->t)) {
                if (type->len != storage->len || type->family_root != storage->family_root)
                    return false;
                if (!type->IsFamilyStruct()) {
                    // An ordinary struct view must have the same inline layout.
                    for (int i = 0; i < type->len; i++) {
                        auto &a = type->elemtypes[i];
                        auto &b = storage->elemtypes[i];
                        if (a.type != b.type || a.parent != b.parent || a.packed != b.packed)
                            return false;
                    }
                }
            }
            for (auto base = storage;; base = &vm.GetTypeInfo(base->superclass)) {
                if (base->structidx == type->structidx) return true;
                if (base->superclass < 0) return false;
            }
        } else if (type->t == RTT_INT) {
            return storage->enumidx == type->enumidx || (type->enumidx == -1 && !storage->IsTypeId());
        } else {
            // These reference types have the same representation when nilable.
            return type->t == RTT_STRING || type->t == RTT_RESOURCE;
        }
    }
    return true;
}

static optional<FieldInfo> DebugField(VM &vm, const TypeInfo &type, string_view name) {
    optional<FieldInfo> member;
    iint i = 0;
    vm.ForEachField(type, [&](const FieldInfo &f) {
        if (vm.LookupField(type.structidx, i++) == name) member = f;
    });
    return member;
}

static string DebugResolvePath(VM &vm, size_t index, string_view path, DebugSlot &slot) {
    if (auto error = DebugResolvePathStart(vm, index, path, slot); !error.empty()) return error;
    auto &session = *vm.hot_reload_session;
    auto &info = session.programs[session.active].info;
    if (auto ns = DebugPathNamespace(path, info); !ns.empty())
        return cat("path is ambiguous with namespace ", ns);
    while (!path.empty()) {
        if (path.front() == '.') {
            path.remove_prefix(1);
            auto field = DebugIdentifier(path);
            if (field.empty()) return "expected a field name";
            auto type = slot.type;
            if (!RTIsUDT(type->t)) return "expected a class or struct";
            auto storage = slot.storage_type ? slot.storage_type : type;
            void *fields = slot.slots;
            if (type->t == RTT_CLASS) {
                auto object = LoadSlot(fields, 0).ovalnil();
                if (!object) return "nil reference";
                storage = &object->ti(vm);
                fields = object->FieldSlots();
            } else if (type->IsFamilyStruct()) {
                storage = &vm.FamilyDynType(*storage, fields);
            }
            auto member = DebugField(vm, *type, field);
            if (!member) return "unknown field";
            if (!DebugTypeFits(vm, type, storage)) return "field type does not match storage";
            auto actual = type == storage ? member : DebugField(vm, *storage, field);
            auto &ft = vm.GetTypeInfo(member->type);
            if (!actual || member->slot != actual->slot || member->bits != actual->bits ||
                member->bitoff != actual->bitoff || member->isfloat != actual->isfloat ||
                !DebugTypeFits(vm, &ft, &vm.GetTypeInfo(actual->type)))
                return "field type does not match storage";
            slot = member->bits ? DebugSlot{ fields, &ft, member }
                                : DebugSlot{ const_cast<void *>(SubSlots(fields, member->slot)),
                                             &ft, {}, &vm.GetTypeInfo(actual->type) };
        } else if (path.front() == '[') {
            iint i;
            if (auto error = DebugIndex(path, i); !error.empty()) return string(error);
            if (slot.type->t != RTT_VECTOR) return "expected a vector";
            auto vector = LoadSlot(slot.slots, 0).vvalnil();
            if (!vector) return "nil reference";
            auto &et = vm.GetTypeInfo(slot.type->subt);
            if (!DebugTypeFits(vm, slot.type, &vector->ti(vm)) ||
                vector->width != (RTIsStruct(et.t) ? et.len : 1))
                return "element type does not match storage";
            if (i < 0 || i >= vector->len) return "index out of range";
            slot = { vector->AtSt(i), &et, {}, &vector->ElemType(vm) };
        } else {
            return "invalid path";
        }
    }
    return {};
}

static string DebugPath(VM &vm, size_t index, string_view path, bool write) {
    string_view literal;
    if (write) {
        auto equal = path.find('=');
        if (equal == string_view::npos) return "debug error: expected PATH = VALUE";
        literal = DebugTrim(path.substr(equal + 1));
        path = DebugTrim(path.substr(0, equal));
        if (literal.empty()) return "debug error: expected a value";
    }
    DebugSlot slot;
    if (auto error = DebugResolvePath(vm, index, path, slot); !error.empty())
        return cat("debug error: ", error);
    auto &type = *slot.type;
    if (write) {
        if (slot.packed || type.IsTypeId() || (type.t != RTT_INT && type.t != RTT_FLOAT))
            return "debug error: expected a scalar slot";
        if (type.t == RTT_INT) {
            std::errc ec;
            auto n = parse_int<iint>(literal, 10, &ec);
            if (type.enumidx >= 0) {
                if (ec != std::errc()) {
                    auto value = vm.LookupEnum(literal, type.enumidx);
                    if (!value) return "debug error: expected an enum value";
                    n = *value;
                } else if (!vm.vma.meta->enums[type.enumidx].flags &&
                           !vm.EnumValueValid(n, type.enumidx)) {
                    return "debug error: expected an enum value";
                }
            } else if (ec != std::errc()) {
                return "debug error: expected an int";
            }
            StoreSlot(slot.slots, 0, Value(n));
        } else {
            if (literal.find_first_of(".eE") == string_view::npos ||
                literal.find_first_not_of("+-0123456789.eE") != string_view::npos)
                return "debug error: expected a float";
            string text(literal);
            char *end;
            auto n = strtod(text.c_str(), &end);
            if (end != text.c_str() + text.size() || !std::isfinite(n))
                return "debug error: expected a float";
            StoreSlot(slot.slots, 0, Value(n));
        }
        return {};
    }
    string output;
    auto prefs = vm.programprintprefs;
    if (prefs.depth < 0 || prefs.depth > 10 || prefs.budget < 0 || prefs.budget > 100000)
        return "debug error: print settings exceed debugger limits";
    auto field = slot.packed ? LoadField(slot.slots, *slot.packed) : Value(0);
    auto slots = slot.packed ? &field : slot.slots;
    if (type.is_nil && !LoadSlot(slots, 0).refnil()) return "nil\n";
    // ToString already uses the live reference's type. Only non-string values need
    // the same second conversion that print applies to their string representation.
    DebugPrintValue(vm, output, type, slots, prefs);
    if (type.t != RTT_STRING) {
        auto text = std::move(output);
        output.clear();
        auto truncated = text.size() > (size_t)prefs.budget;
        auto view = string_view(text).substr(0, (size_t)prefs.budget);
        if (prefs.quoted) EscapeAndQuote(view, output);
        else output = view;
        if (truncated) output += "..";
    }
    if (output.find('\0') != string::npos) return "debug error: value contains a null byte";
    output += '\n';
    return output;
}

static string DebugBreakDescription(const DebugBreakpoint &bp, const ReloadProgram *program) {
    string disk_source;
    string_view source;
    if (program) {
        auto &files = program->info.files;
        auto file = std::find(files.begin(), files.end(), bp.file);
        if (file != files.end()) {
            auto name = program->meta->file_names[file - files.begin()];
            auto it = program->info.sources.find(name);
            if (it != program->info.sources.end()) source = *it->second.second;
        }
    }
    if (!source.data() && LoadFile(bp.file, &disk_source) >= 0) source = disk_source;
    for (int i = 1; i < bp.line && source.data(); i++) {
        auto end = source.find('\n');
        source = end == source.npos ? string_view() : source.substr(end + 1);
    }
    if (source.data()) source = source.substr(0, source.find_first_of("\r\n"));
    else source = "<source unavailable>";
    return cat("debug: breakpoint ", bp.number, " ", bp.file, ":", bp.line,
               bp.condition.empty() ? "" : " if ", bp.condition, ": ", source, "\n");
}

static optional<string> DebugBreakCommand(string_view command, string_view argument,
                                          ReloadRequests &requests, const ReloadProgram *program) {
    if (command == ":breaks") {
        if (!argument.empty()) return "debug error: expected :breaks";
        if (requests.breaks.empty()) return "debug: no breakpoints\n";
        string output;
        for (auto &bp : requests.breaks) output += DebugBreakDescription(bp, program);
        return output;
    }
    if (command == ":clear") {
        if (argument == "all") {
            requests.breaks.clear();
        } else {
            if (argument.empty()) return "debug error: unknown breakpoint number";
            std::errc ec;
            auto n = parse_int<size_t>(argument, 10, &ec);
            auto &breaks = requests.breaks;
            auto bp = std::find_if(breaks.begin(), breaks.end(),
                                   [n](const auto &b) { return b.number == n; });
            if (ec != std::errc() || bp == breaks.end())
                return "debug error: unknown breakpoint number";
            breaks.erase(bp);
        }
        return string();
    }
    if (command != ":break") return std::nullopt;
    auto colon = argument.rfind(':');
    if (!colon || colon == argument.npos) return "debug error: expected FILE:LINE [if PATH]";
    auto file = DebugTrim(argument.substr(0, colon));
    auto rest = DebugTrim(argument.substr(colon + 1));
    auto line_text = DebugCommandName(rest);
    if (file.empty() || line_text.empty()) return "debug error: expected FILE:LINE [if PATH]";
    std::errc ec;
    auto line = parse_int<int>(line_text, 10, &ec);
    if (ec != std::errc() || line <= 0)
        return "debug error: expected FILE:LINE [if PATH]";
    string_view condition;
    rest = DebugTrim(rest.substr(line_text.size()));
    if (!rest.empty()) {
        if (DebugCommandName(rest) != "if") return "debug error: expected if PATH";
        condition = DebugTrim(rest.substr(2));
        if (auto error = DebugPathSyntax(condition); !error.empty())
            return cat("debug error: breakpoint condition: ", error);
    }
    if (!program) return "debug error: no compiled program";
    auto path = std::filesystem::path(file).lexically_normal().string();
    auto suffix = cat("/", path);
    int fileidx = -1;
    auto &info = program->info;
    for (auto [i, candidate] : enumerate(info.files)) {
        auto normalized = std::filesystem::path(candidate).lexically_normal().string();
        if (normalized != path && !normalized.ends_with(suffix)) continue;
        if (fileidx >= 0) return cat("debug error: ambiguous file ", file);
        fileidx = (int)i;
    }
    if (fileidx < 0) return cat("debug error: unknown file ", file);
    if (!info.debug_lines.count({ fileidx, line })) return "debug error: line has no statement";
    requests.breaks.push_back({ requests.next_break++, info.files[fileidx], line, string(condition) });
    return DebugBreakDescription(requests.breaks.back(), program);
}

static bool DebugRunningCommand(string_view line, ReloadRequests &requests,
                                const ReloadProgram *program, VM *vm) {
    line = DebugTrim(line);
    auto command = DebugCommandName(line);
    auto argument = DebugTrim(line.substr(command.size()));
    auto result = DebugBreakCommand(command, argument, requests, program);
    if (result) {
        if (vm) vm->hot_reload_session->DebugArm(*vm);
    } else if (command == ":pause") {
        if (!argument.empty()) {
            result = "debug error: expected :pause";
        } else if (vm) {
            auto &session = *vm->hot_reload_session;
            session.debug_pause = true;
            vm->debug_step_depth = std::numeric_limits<size_t>::max();
            session.DebugArm(*vm);
            result = "debug: pause requested";
        } else {
            result = "debug error: not running";
        }
    } else if (DebugStoppedCommand(command)) {
        result = "debug error: not stopped";
    }
    if (!result) return false;
    DebugReply(std::move(*result));
    return true;
}

static bool DebugBreakCondition(VM &vm, DebugBreakpoint &bp) {
    if (bp.condition.empty()) return true;
    DebugSlot slot;
    auto error = DebugResolvePath(vm, 0, bp.condition, slot);
    if (error.empty()) {
        auto t = slot.type->t;
        // A source if accepts single values, not structs. Nilable references have the
        // runtime type of their contents. Enums (including bool) and typeids are ints.
        switch (t) {
            case RTT_INT: case RTT_FLOAT: case RTT_FUNCTION: case RTT_NIL:
            case RTT_RESOURCE: case RTT_STRING: case RTT_CLASS: case RTT_VECTOR: {
                auto value = slot.packed ? LoadField(slot.slots, *slot.packed)
                                         : LoadSlot(slot.slots, 0);
                // TruthOperand emits this same truth test, including for float payload bits.
                return value.True();
            }
            default: error = "condition has no truth value";
        }
    }
    if (!bp.reported) {
        bp.reported = true;
        DebugReply(cat("debug error: breakpoint ", bp.number, " condition: ", error));
    }
    return false;
}

void DebugLineHook(VM *vm, int site) {
    if (vm->fun_id_stack.empty()) return;
    auto &session = *vm->hot_reload_session;
    auto &frame = vm->fun_id_stack.back();
    auto loc = vm->last;
    // Within one activation, forward sites on the same line are one visit. A backedge
    // repeats the line even if the loop never visits a different source line.
    bool first = loc != frame.debug_line || site <= frame.debug_site;
    frame.debug_line = loc;
    frame.debug_site = site;
    auto &program = session.programs[session.active];
    string reason;
    auto kind = session.debug_pause ? DebugStopKind::Pause : DebugStopKind::Step;
    if (first && !(program.evaluation && loc.fileidx == 0 && loc.line == program.evaluation_line)) {
        auto &file = program.info.files[loc.fileidx];
        auto line = DebugSourceLocation(program, loc).line;
        for (auto &bp : session.requests.breaks) {
            if (bp.line == line && bp.file == file && DebugBreakCondition(*vm, bp)) {
                reason = cat("breakpoint ", bp.number);
                kind = DebugStopKind::Breakpoint;
                break;
            }
        }
    }
    if (reason.empty()) {
        if (vm->fun_id_stack.size() > vm->debug_step_depth) return;
        reason = session.debug_pause ? "pause" : "step";
    }
    if (DebugStop(*vm, reason, kind) == DebugAction::Quit)
        vm->NormalExit("Program terminated by debugger");
}

enum class DebugCommandAction { Continue, Quit, Reload, Restart };

struct DebugCommandResult {
    string output;
    optional<DebugCommandAction> action = std::nullopt;
};

// Command handling does not read or write the channel or perform a session action.
static DebugCommandResult HandleDebugCommand(string_view line, VM &vm, size_t &selected,
                                             DebugStopKind kind) {
    line = DebugTrim(line);
    auto command = DebugCommandName(line);
    auto argument = DebugTrim(line.substr(command.size()));
    auto &session = *vm.hot_reload_session;
    if (auto result = DebugBreakCommand(command, argument, session.requests,
                                        &session.programs[session.plain])) {
        session.DebugArm(vm);
        return { std::move(*result) };
    }
    if (command == ":frame") {
        if (argument.empty()) return { "debug error: expected a frame number" };
        std::errc error;
        auto index = parse_int<size_t>(argument, 10, &error);
        if (error != std::errc() || index >= vm.fun_id_stack.size()) {
            return { "debug error: frame out of range" };
        }
        selected = index;
        return {};
    }
    if (command == ":p" || command == ":set")
        return { DebugPath(vm, selected, argument, command == ":set") };
    if (argument.empty()) {
        if (command == ":pause") return { "debug error: not running" };
        if (command == ":step" || command == ":next" || command == ":finish") {
            if (kind == DebugStopKind::Error) return { "debug error: cannot step after an error" };
            auto depth = vm.fun_id_stack.size();
            if (command == ":finish" && depth <= 1) return { "debug error: no caller" };
            vm.debug_step_depth = command == ":step" ? std::numeric_limits<size_t>::max()
                                : depth - (command == ":finish");
            session.DebugArm(vm);
            return { {}, DebugCommandAction::Continue };
        }
        if (command == ":bt") {
            string output;
            for (size_t i = 0; i < vm.fun_id_stack.size(); i++) {
                append(output, "#", i, " ", DebugFunction(vm, i), " ", DebugLocation(vm, i), "\n");
            }
            return { std::move(output) };
        }
        if (command == ":locals") {
            if (vm.fun_id_stack.empty()) return { "debug error: no frame" };
            return { DebugLocals(vm, selected) };
        }
        if (command == ":c") return { {}, DebugCommandAction::Continue };
        if (command == ":quit") return { {}, DebugCommandAction::Quit };
        if (command == ReloadRequests::reload) return { "debug: reload requested",
                                                         DebugCommandAction::Reload };
        if (command == ReloadRequests::restart) return { {}, DebugCommandAction::Restart };
    }
    return { "debug error: not a debugger command" };
}

static DebugAction DebugContinue(DebugStopKind kind) {
    return kind == DebugStopKind::Error ? DebugAction::Acknowledge : DebugAction::Continue;
}

static optional<DebugAction> ReadDebugInput(VM &vm, DebugStopKind kind, int timeout) {
    auto &session = *vm.hot_reload_session;
    auto &requests = session.requests;
    optional<DebugAction> action;
    if (requests.input >= 0) {
        requests.ReadLines(timeout, [&](string line) {
            auto result = HandleDebugCommand(line, vm, *session.debug_frame, kind);
            DebugReply(std::move(result.output));
            if (result.action == DebugCommandAction::Reload) requests.requested = true;
            if (result.action == DebugCommandAction::Restart) requests.Restart(requests.waiting);
            if (result.action == DebugCommandAction::Continue) action = DebugContinue(kind);
            if (result.action == DebugCommandAction::Quit) action = DebugAction::Quit;
            return true;  // At most one response per window frame.
        });
    }
    if (requests.input < 0) return DebugContinue(kind);
    return action;
}

optional<DebugAction> DebugPoll(VM &vm, DebugStopKind kind) {
    if (!vm.vma.debug_session || !vm.hot_reload_session || !vm.hot_reload_session->debug_frame) {
        return std::nullopt;
    }
    return ReadDebugInput(vm, kind, 0);
}

DebugAction DebugSessionStop(VM &vm, string_view reason, DebugStopKind kind,
                             DebuggerWindow window) {
    DebugReply(cat("debug: stopped at ", DebugLocation(vm, 0), " in ", DebugFunction(vm, 0),
                   " (", kind == DebugStopKind::Error ? "error: " : "",
                   reason.substr(0, reason.find_first_of(string_view("\r\n\0", 3))), ")"));
    auto &session = *vm.hot_reload_session;
    vm.debug_step_depth = 0;
    session.debug_pause = false;
    session.DebugArm(vm);
    if (session.requests.input < 0) return DebugContinue(kind);
    session.debug_frame = 0;
    auto action = window ? window(vm, reason, kind, false) : std::nullopt;
    // Use the same timed foreground check as the hot reload wait loop.
    while (!action) action = ReadDebugInput(vm, kind, 50);
    session.debug_frame.reset();
    return *action;
}

pair<string, iint> RunHotReload(NativeRegistry &nfr, string fn, const string &mainfile,
                                bool parsedump, char *const argv[], vector<string> &&program_args,
                                const CompileOptions &copts, const RunOptions &ropts,
                                string &error) {
    ReloadRequests requests { argv, copts.runtime_checks >= RUNTIME_DEBUGGER };
    if (requests.debug_session) {
        if (auto breaks = getenv(ReloadRequests::breaks_env)) requests.LoadBreaks(breaks);
        unsetenv(ReloadRequests::breaks_env);
    }
    // The environment is a hand-off, not part of the program's environment.
    unsetenv(ReloadRequests::waiting_env);
    unsetenv(ReloadRequests::requested_env);
    unsetenv(ReloadRequests::line_env);
    ReloadProgram program;
    for (;;) {
        if (requests.waiting) {
            HotReloadMessage("hot reload: waiting for a reload request");
            requests.Wait();
        }
        LOG_INFO("compiling...");
        auto start = SecondsSinceStart();
        string code, dump;
        auto filename = fn;
        error = program.CompileCode(nfr, filename, copts, code, parsedump ? &dump : nullptr);
        if (error.empty() && !mainfile.empty() && FileExists(mainfile, true)) {
            filename = StripDirPart(mainfile);
            code.clear();
            error = program.CompileCode(nfr, filename, copts, code, parsedump ? &dump : nullptr);
        }
        if (error.empty()) {
            LOG_INFO("time to compile (seconds): ", SecondsSinceStart() - start);
            if (parsedump) WriteFile("parsedump.txt", false, dump, false);
            error = program.Link(nfr, code);
        }
        if (ropts.compile_only) return {};
        if (error.empty()) {
            fn = std::move(filename);
            requests.waiting = false;
            break;
        }
        HotReloadMessage(cat("hot reload compile error: ", error));
        requests.waiting = true;
    }
    auto args = VMArgs {
        nfr, string(fn), program.meta, std::move(program_args), program.vtables,
        program.object_decs, program.constant_strings, program.entry, ropts.dump_leaks,
        copts.runtime_checks, ropts.stack_trace_python_ordering, copts.jit_options, 1024,
        copts.runtime_checks >= RUNTIME_DEBUGGER
    };
    // The VM goes away before its modules do, because objects may hold old JIT strings.
    HotReloadSession session { fn, copts, args.meta->specidents.size() + args.spare_globals,
                               requests, {}, {} };
    session.programs.push_back(std::move(program));
    VMAllocator vma(std::move(args));
    auto &vm = *vma.vm;
    vm.hot_reload_session = &session;
    if (requests.debug_session) session.DebugArm(vm);
    vm.hot_reload_hook = [](VM &v) { return v.hot_reload_session->Poll(v); };
    #ifdef USE_EXCEPTION_HANDLING
    try {
    #endif
        for (;;) {
            vm.EvalProgram();
            if (!vm.hot_reload_left) break;
            session.Apply(vm);
            vm.hot_reload_left = false;
            vm.hot_reload_pending = session.evaluating;
        }
    #ifdef USE_EXCEPTION_HANDLING
    } catch (const string &s) {
        if (vm.hot_reload_quit) {
            error = s;
            return {};
        }
        HotReloadMessage(s);
        // The old VM accepted this request but did not apply the reload.
        if (session.candidate && !session.candidate->evaluation) requests.requested = true;
        requests.Restart(true);
    }
    #endif
    // EndEval checked the current module's constants. Check those still in old modules too.
    auto current = vm.vma.constant_strings;
    for (size_t i = 0; i < session.programs.size(); i++) {
        if (i == session.active) continue;
        vm.vma.constant_strings = session.programs[i].constant_strings;
        vm.CheckStringConstants();
    }
    vm.vma.constant_strings = current;
    return vm.evalret;
}

}  // namespace lobster

#endif
