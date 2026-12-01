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

struct ReloadRequests {
    static constexpr auto waiting_env = "LOBSTER_HOT_RELOAD_WAITING";
    static constexpr auto requested_env = "LOBSTER_HOT_RELOAD_REQUESTED";
    static constexpr auto line_env = "LOBSTER_HOT_RELOAD_LINE";
    static constexpr string_view reload = ":reload", restart = ":restart";

    char *const *argv;
    bool waiting = getenv(waiting_env) != nullptr;
    bool requested = getenv(requested_env) != nullptr;
    string line = getenv(line_env) ? getenv(line_env) : "";
    optional<string> evaluation;
    int input = STDIN_FILENO;
    const bool terminal_input = isatty(STDIN_FILENO);

    [[noreturn]] void Restart(bool wait) const {
        if (!(wait ? setenv(waiting_env, "1", 1) : unsetenv(waiting_env)) &&
            !(requested ? setenv(requested_env, "1", 1) : unsetenv(requested_env)) &&
            !(!line.empty() ? setenv(line_env, line.c_str(), 1) : unsetenv(line_env))) {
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

    void Collect(int timeout, bool collect_signal) {
        if (collect_signal && TakeReloadSignal()) requested = true;
        if (evaluation) return;
        for (;;) {
            pollfd fd { input, POLLIN, 0 };
            if (poll(&fd, 1, requested ? 0 : timeout) <= 0) return;
            if (terminal_input && tcgetpgrp(input) != getpgrp()) {
                // Leave the terminal to the foreground job, without spinning in Wait.
                if (!requested && timeout) poll(nullptr, 0, timeout);
                return;
            }
            timeout = 0;
            // Do not read past :restart. Later commands must stay in the OS input queue.
            char c;
            auto n = read(input, &c, 1);
            if (n != 1) {
                // Ctrl-D on an empty terminal line does not close the input.
                if (n == 0 ? !terminal_input : (errno != EINTR && errno != EAGAIN)) input = -1;
                return;
            }
            if (c == '\n') {
                auto complete = std::exchange(line, {});
                if (complete == reload) requested = true;
                else if (complete == restart) Restart(waiting);
                else if (!waiting) {
                    evaluation = std::move(complete);
                    return;
                }
            } else if (line != "#" || !waiting) {
                line += c;
                if (waiting && !reload.starts_with(line) && !restart.starts_with(line))
                    line = "#";
            }
        }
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

template<typename T, typename F>
static bool SameItems(const VMSpan<T> &a, const VMSpan<T> &b, F equal) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), equal);
}

static bool SameTypeTable(const ReloadProgram &a, const ReloadProgram &b) {
    auto &old = a.meta->type_table;
    auto &next = b.meta->type_table;
    auto &mask = a.info.code_positions;
    if (old.size() != next.size() || old.size() != mask.size() || mask != b.info.code_positions)
        return false;
    for (size_t i = 0; i < old.size(); i++) {
        if (!mask[i] && old[i] != next[i]) return false;
    }
    return true;
}

static string ChangedTypes(const ReloadProgram &a, const ReloadProgram &b) {
    auto &old = a.info;
    auto &next = b.info;
    for (size_t i = 0; i < max(old.classes.size(), next.classes.size()); i++) {
        if (i == old.classes.size()) return cat("type changed: ", next.classes[i].name);
        if (i == next.classes.size() || old.classes[i].name != next.classes[i].name ||
            old.classes[i].layout != next.classes[i].layout)
            return cat("type changed: ", old.classes[i].name);
    }
    for (size_t i = 0; i < max(old.enums.size(), next.enums.size()); i++) {
        if (i == old.enums.size()) return cat("enum changed: ", next.enums[i].name);
        if (i == next.enums.size() || old.enums[i] != next.enums[i])
            return cat("enum changed: ", old.enums[i].name);
    }
    auto udts_equal = SameItems(a.meta->udts, b.meta->udts, [](auto &u, auto &v) {
        return string_view(u.name) == v.name && u.idx == v.idx && u.size == v.size &&
               u.super_idx == v.super_idx && u.typeidx == v.typeidx &&
               SameItems(u.fields, v.fields, [](auto &f, auto &g) {
                   return string_view(f.name) == g.name && f.offset == g.offset &&
                          f.bitoff == g.bitoff && f.bits == g.bits;
               });
    });
    auto enums_equal = SameItems(a.meta->enums, b.meta->enums, [](auto &e, auto &f) {
        return string_view(e.name) == f.name && e.flags == f.flags &&
               SameItems(e.vals, f.vals, [](auto &v, auto &w) {
                   return string_view(v.name) == w.name && v.val == w.val;
               });
    });
    if (old.classes != next.classes || !udts_equal || !enums_equal || !SameTypeTable(a, b))
        return "the program's set of types changed";
    return {};
}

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
        return ChangedTypes(old, next);
    }

    string CheckState(VM &vm) const {
        if (vm.workers_started) return "worker threads have started";
        auto &old = programs[active];
        for (size_t i = 0; i < Resume(vm); i++) {
            for (auto &v : old.Statement(i).variables) {
                // A pre-declaration writes no value. Its initializer has its own statement.
                if (!v.width || v.predeclaration) continue;
                if (auto value = UnmappedValue(vm, vm.GetVarTypeInfo(v.slot), vm.fvars_ptr + v.slot))
                    return cat(value, " value in variable ", v.name);
            }
        }
        for (auto allocation : vm.pool.findleaks()) {
            auto obj = (DynAlloc *)allocation;
            auto &type = obj->ti(vm);
            if (type.t == RTT_CLASS) {
                if (auto value = UnmappedField(vm, type, ((LObject *)obj)->FieldSlots()))
                    return cat(value, " value in object of type ", vm.StructName(type));
            }
            if (type.t == RTT_VECTOR) {
                auto elem = &vm.GetTypeInfo(type.subt);
                auto leaf = elem;
                while (leaf->t == RTT_VECTOR) leaf = &vm.GetTypeInfo(leaf->subt);
                // Keep the function check through nested vectors. An inner vector's
                // typeids are checked at its own allocation, not through a reference.
                if (auto value = UnmappedValue(vm, *leaf, nullptr, leaf == elem))
                    return cat("live vector of ", value, "s: ", vm.ProperTypeName(type));
            }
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
        return {};
    }

    bool Poll(VM &vm) {
        requests.Collect(0, evaluating || !vm.hot_reload_pending);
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
        if (cause.empty()) cause = CheckState(vm);
        if (!cause.empty()) {
            Refuse(cause);
            return false;
        }
        candidate = std::move(next);
        vm.hot_reload_pending = true;
        return true;
    }

    void Swap(VM &vm, size_t index, bool evaluate) {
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
        vm.hot_reload_resume = (int)(evaluate ? *next.evaluation : next.CodeOrdinal(ordinal));
    }

    void Apply(VM &vm) {
        assert(vm.hot_reload_left && vm.hot_reload_pending);
        if (evaluating) {
            fflush(stdout);
            auto cause = CheckCode(vm, programs[plain]);
            if (cause.empty()) cause = CheckState(vm);
            if (cause.empty()) Swap(vm, plain, false);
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
        if (auto cause = CheckState(vm); !cause.empty()) {
            Refuse(cause);
            candidate.reset();
            return;
        }
        evaluating = candidate->evaluation.has_value();
        programs.push_back(std::move(*candidate));
        candidate.reset();
        Swap(vm, programs.size() - 1, evaluating);
        if (!evaluating) {
            programs[plain].info.sources.clear();
            plain = active;
            HotReloadMessage("hot reload: reloaded");
        }
    }
};

pair<string, iint> RunHotReload(NativeRegistry &nfr, string fn, const string &mainfile,
                                bool parsedump, char *const argv[], vector<string> &&program_args,
                                const CompileOptions &copts, const RunOptions &ropts,
                                string &error) {
    ReloadRequests requests { argv };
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
        copts.runtime_checks, ropts.stack_trace_python_ordering, copts.jit_options, 1024
    };
    // The VM goes away before its modules do, because objects may hold old JIT strings.
    HotReloadSession session { fn, copts, args.meta->specidents.size() + args.spare_globals,
                               requests, {}, {} };
    session.programs.push_back(std::move(program));
    VMAllocator vma(std::move(args));
    auto &vm = *vma.vm;
    vm.hot_reload_session = &session;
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
