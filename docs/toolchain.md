# Supported LLVM/MLIR toolchain

Gloin requires LLVM and MLIR from the same shared-library installation. The
macOS build uses **21.1.6**; the Ubuntu 24.04 Linux build uses **21.1.8**.
CMake requests the exact version for each platform, and rejects mismatches.
Do not change either requirement without rebuilding and rerunning the dialect
and package tests on that platform.

Local verification used Apple Silicon macOS, AppleClang 16.0.0, CMake 4.2.1,
Ninja, and Homebrew's LLVM/MLIR 21.1.6. The
[verified hosted run](https://github.com/kubabialy/gloinc/actions/runs/34242653935)
used macOS 15.7.9 arm64, AppleClang 17.0.0, CMake 4.4.3, Ninja 1.13.2, and the
same LLVM/MLIR release. The project requires CMake 3.28 or newer and uses C++23.
The 0.1.0 release also passed local Ubuntu 24.04 ARM64 and hosted x86_64
acceptance with LLVM/MLIR 21.1.8. See the
[release validation record](next-release-draft.md#hosted-validation).
The networking runtime additionally requires OpenSSL 3 development headers and
libraries. Install `openssl@3` with Homebrew or `openssl libssl-dev` on Ubuntu.
The compiler and TLS-enabled native executables need OpenSSL runtime libraries.
On macOS, native programs that use the packet runtime also link `libcrypto`.
When targeting an older system, check that the libraries the program uses
support the selected [deployment target](cli.md).

`bash scripts/install-llvm.sh` reuses this release or installs the historical
[Homebrew formula](https://github.com/Homebrew/homebrew-core/blob/67ebbe50b3d4f240f8c34f998edac9a2898cba86/Formula/l/llvm.rb)
in a local tap together with the matching Z3 4.15.4 dependency. Both formula
revisions and SHA-256 hashes are pinned; Homebrew verifies each bottle against
its formula's checksum. The LLVM formula's Z3 dependency is explicitly bound to
the local tap so a newer, ABI-incompatible Z3 cannot be selected. An incompatible
installed LLVM or Z3 is left untouched and causes an actionable installer error.
The CI workflow uses this installer on the
[hosted macOS 15 arm64 image](https://github.com/actions/runner-images/blob/main/images/macos/macos-15-arm64-Readme.md).

## Linux toolchain

On Ubuntu 24.04 ARM64 or x86_64, run `bash scripts/install-llvm-linux.sh`.
It installs the exact tested `llvm-21-dev`, `libmlir-21-dev`, `mlir-21-tools`,
and `clang-21` package revision from apt.llvm.org after checking that
repository's signing key fingerprint. It requires `sudo`, leaves other LLVM
releases alone, and prints the toolchain prefix `/usr/lib/llvm-21`. CMake uses:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DLLVM_DIR=/usr/lib/llvm-21/lib/cmake/llvm \
  -DMLIR_DIR=/usr/lib/llvm-21/lib/cmake/mlir
cmake --build build -j 2
```

Install CMake 3.28+, Ninja, a C++23 compiler, `openssl`, and
`libssl-dev` first. An official
LLVM 21.1.6 Linux binary archive is insufficient for this compiler's shared
`MLIR`, `LLVM`, and `MLIRExecutionEngineShared` target requirements. The Linux
package from apt.llvm.org provides those targets. A downloaded Gloin compiler
still needs the matching Linux LLVM/MLIR packages; generated executables do not.

## Configure and build

Point both package paths at the same installation. For the tested Homebrew
installation:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DLLVM_DIR=/opt/homebrew/opt/llvm/lib/cmake/llvm \
  -DMLIR_DIR=/opt/homebrew/opt/llvm/lib/cmake/mlir
cmake --build build -j 2
ctest --test-dir build -R '^MLIRSetup\.' --output-on-failure
ctest --test-dir build -j 1 --output-on-failure
```

Check that the Homebrew prefix still contains 21.1.6 before using it: an upgrade
may replace the installation. The build requires the development headers,
`mlir-tblgen`, and the shared libraries, not just LLVM command-line tools.

Tests are enabled by default through CMake's `BUILD_TESTING` option. With tests
enabled, configuration fetches the [GoogleTest 1.16.0 release](https://github.com/google/googletest/releases/tag/v1.16.0)
archive and verifies the SHA-256 recorded in `CMakeLists.txt`. GoogleMock and
GoogleTest installation rules are disabled because this project uses neither.
For an offline build with tests, extract that archive and add
`-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/absolute/path/to/googletest-src`.
This explicit source override bypasses archive verification, so use the pinned
release when reproducing test results.

To build the compiler without fetching or building any test dependencies:

```sh
cmake -S . -B build-no-tests -G Ninja -DBUILD_TESTING=OFF \
  -DLLVM_DIR=/opt/homebrew/opt/llvm/lib/cmake/llvm \
  -DMLIR_DIR=/opt/homebrew/opt/llvm/lib/cmake/mlir
cmake --build build-no-tests -j 2
```

This still compiles the frontend, code generator, dialect, and JIT implementation.
It creates no `gloinc_test` target or GoogleTest fetch steps. Use separate build
directories for the two modes so old test artifacts do not confuse inspection.
The full test suite still has known deferred-language failures. Serial and parallel
execution are supported; subprocess tests use isolated temporary directories and
checked tool invocations. See the [test inventory and harness](../tests/README.md)
for timeouts, tool-path overrides, and failure classifications.

## Compiler targets and Makefile

| Target | Sources and dependencies |
| --- | --- |
| `gloin_frontend` | Static library containing lexer, parser, and semantic analysis; links shared LLVM for APInt/APFloat numeric values, with no MLIR dependency. |
| `gloin_backend` | Static library containing codegen, the Gloin dialect, and JIT; links the frontend and shared LLVM/MLIR libraries. |
| `gloinc` | File-reading CLI linked against `gloin_backend`; emits native executables by default and supports explicit JIT run, check, object output, and verified IR inspection. See [CLI reference](cli.md). |
| `gloinc_test` | Test sources linked against the same backend and GoogleTest; present only with `BUILD_TESTING=ON`. |
| `gloin_test_process` | Controlled child-process fixture for harness tests; present only with `BUILD_TESTING=ON`. |

Each compiler source compiles once per build directory. Compiler targets require
C++23 without compiler extensions; include directories and LLVM definitions are
target usage requirements, so the frontend and GoogleTest do not inherit MLIR
settings. TableGen receives its include paths explicitly and generates `.inc`
files under the build directory's `src/dialect`, with generation dependencies
propagated through the backend target to its consumers.

The Makefile delegates to these CMake targets and CTest:

```sh
make build BUILD_DIR=build-no-tests BUILD_TESTING=OFF BUILD_ARGS='-j 2'
make test BUILD_DIR=build CTEST_ARGS='-R ^MLIRSetup'
make run BUILD_DIR=build-no-tests BUILD_TESTING=OFF
make run BUILD_DIR=build-no-tests BUILD_TESTING=OFF RUN_ARGS='--check examples/core_counter.gloin'
make check-core BUILD_DIR=build
make install BUILD_DIR=build-no-tests BUILD_TESTING=OFF INSTALL_PREFIX="$HOME/.local"
make package BUILD_DIR=build-no-tests BUILD_TESTING=OFF
make clean BUILD_DIR=build-no-tests
```

`CMAKE_ARGS` passes generator/package paths and other configure options;
`BUILD_ARGS` passes build options; `CTEST_ARGS` passes test filters/options.
`make test` explicitly enables tests and preserves CTest's failure exit status.
`make run` defaults to `examples/core_counter.gloin`; `RUN_ARGS` overrides its CLI
arguments. `check-core` requires a build with tests enabled and runs the required
language, standard-library, runtime and tooling checks. Installation, CPack
archives and external dependencies are described in the
[0.2.1 guide](release-0.2.1.md).
`make clean` invokes CMake's clean target in an already configured directory,
removing build products while retaining the configuration and downloaded sources.

## Sanitizer build

Use a separate Debug build for AddressSanitizer and UndefinedBehaviorSanitizer.
On Apple Silicon macOS:

```sh
cmake -S . -B build-sanitized -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DBUILD_TESTING=ON -DGLOIN_ENABLE_SANITIZERS=ON \
  -DLLVM_DIR=/opt/homebrew/opt/llvm/lib/cmake/llvm \
  -DMLIR_DIR=/opt/homebrew/opt/llvm/lib/cmake/mlir
cmake --build build-sanitized -j 2
ASAN_OPTIONS=halt_on_error=1:detect_leaks=0 \
  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  cmake --build build-sanitized --target check-core
```

These checks cover project C++ and native runtime code. Prebuilt LLVM/MLIR and
generated Gloin code are not instrumented. `GloinDialect.cpp` disables ASan
because generated type storage shares allocator slabs with uninstrumented MLIR;
partial poisoning would otherwise report false accesses in shared storage.
UBSan remains enabled for that file. Leak detection is not part of the local
macOS gate. Sanitizer builds cannot create distribution packages.

## Shared-library contract

Both executables link the imported `MLIR`, `LLVM`, and
`MLIRExecutionEngineShared` shared targets through `gloin_backend`. The latter's imported dependencies
are the same shared MLIR and LLVM libraries. CMake rejects installations missing
these targets or exposing them as non-shared libraries. The C++ compiler selects
its standard library; no explicit `stdc++` link entry is needed.

The previous component list linked static archives such as `MLIRIR` and
`LLVMCore`, while `MLIRExecutionEngine` imported `MLIR` and `LLVM` shared targets
transitively. That brought overlapping implementations into the executable and
caused dialect-loading crashes. Do not add component archives alongside the
shared targets or edit the imported targets to hide their dependencies.

For a custom LLVM build, use the platform's required 21.1.6 or 21.1.8 release
with the MLIR project and enable
`LLVM_BUILD_LLVM_DYLIB`, `LLVM_LINK_LLVM_DYLIB`, `MLIR_BUILD_MLIR_DYLIB`,
`MLIR_LINK_MLIR_DYLIB`, and `MLIR_ENABLE_EXECUTION_ENGINE`. Validate the resulting
installation with the build and dialect tests above; custom builds are not part
of the tested platform claim.

On macOS, inspect `otool -L build/gloinc` and `otool -L build/gloinc_test` for the
shared libraries. Inspect Ninja's link commands with
`ninja -C build -t commands gloinc gloinc_test`: they should contain no LLVM/MLIR
component `.a` files. GoogleTest's own static archives are expected.

The `MLIRSetup.AllCompilerDialects` regression test uses the actual `CodeGen`
constructor and checks that Gloin, Func, Arith, ControlFlow, MemRef, SCF, and LLVM
dialects all load into one context. This is a toolchain/linkage check. The JIT
uses SPEC-018's shared lowering and SPEC-019's validated translation/invocation;
[the JIT contract](jit.md) and maintained tests verify execution.

## Decimal runtime dependency

SPEC-030c vendors the public headers of fast_float v8.3.0 at immutable commit
`b0ab987b3dfdde13fa1915f65ef2a5c068d9208c` under MIT. See
[provenance and checksums](../third_party/fast_float/README.md). CMake includes them
privately in the LLVM-independent runtime; no build-time fetch or additional shared
library is needed. The pinned macOS C++ library lacks floating `from_chars`, so
this supplies direct-width, allocation-free parsing. Floating formatting uses its
supported `to_chars` implementation. Release packages include the dependency license.
