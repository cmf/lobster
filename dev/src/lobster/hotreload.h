#ifndef LOBSTER_HOTRELOAD
#define LOBSTER_HOTRELOAD

#include "lobster/compiler.h"

namespace lobster {

extern pair<string, iint> RunHotReload(NativeRegistry &nfr, string_view fn,
                                      const string &c_codegen, vector<string> &&program_args,
                                      const CompileOptions &copts, const RunOptions &ropts,
                                      string &error);

}  // namespace lobster

#endif  // LOBSTER_HOTRELOAD
