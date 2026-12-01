#include "lobster/stdafx.h"

#if VM_JIT_MODE && !defined(_WIN32)

#include "lobster/hotreload.h"
#include "lobster/tonative.h"

namespace lobster {

pair<string, iint> RunHotReload(NativeRegistry &nfr, string_view fn,
                                const string &c_codegen, vector<string> &&program_args,
                                const CompileOptions &copts, const RunOptions &ropts,
                                string &error) {
    const char *export_names[] = { "compiled_entry_point", "vtables", "object_decs",
                                   "const_strings", "vmmeta", nullptr };
    vector<void *> exports;
    auto start_time = SecondsSinceStart();
    auto module = CompileTCC(c_codegen.c_str(), error, nfr.jit_imports.data(), export_names,
                             exports);
    pair<string, iint> ret;
    if (module) {
        LOG_INFO("time to tcc (seconds): ", SecondsSinceStart() - start_time);
        if (!ropts.compile_only) {
            auto meta = (const VMMetaData *)exports[4];
            if (!meta || meta->code_version != LOBSTER_CODE_FORMAT_VERSION)
                THROW_OR_ABORT("code is from a different version of Lobster");
            auto args = VMArgs {
                nfr, string(fn), meta, std::move(program_args),
                (fun_base_t *)exports[1], (object_dec_t *)exports[2],
                (LString **)exports[3], (fun_base_t)exports[0], ropts.dump_leaks,
                copts.runtime_checks, ropts.stack_trace_python_ordering, copts.jit_options, 1024
            };
            VMAllocator vma(std::move(args));
            vma.vm->EvalProgram();
            ret = vma.vm->evalret;
        }
    }
    if (!module || !error.empty()) {
        FILE *f = fopen((MainDir() + "compiled_lobster_jit_debug.c").c_str(), "w");
        if (f) {
            fputs(c_codegen.c_str(), f);
            fclose(f);
        }
        error = "libtcc JIT error: " + string(fn) + ":\n" + error;
    }
    return ret;
}

}  // namespace lobster

#endif
