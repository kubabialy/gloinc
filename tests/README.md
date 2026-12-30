# Test inventory and harness

The maintained suite is the `TEST`/`TEST_F` definitions in `tests/*_test.cpp`,
registered through `gloinc_test` and CTest. CMake checks that every file matching
that pattern is in the explicit target source list and fails configuration if a
suite is omitted. Support programs under `tests/support` are harness fixtures,
not additional test cases. `tests/runtime/arena_test.cpp` is a separate native
`gloin_arena_test` target, registered with CTest and independent of LLVM. `tests/runtime/standard_test.cpp`
`tests/runtime/numeric_test.cpp`, `tests/runtime/io_test.cpp`, `tests/runtime/net_test.cpp`, `tests/runtime/tls_test.cpp`, `tests/runtime/context_test.cpp`, `tests/runtime/math_test.cpp`, `tests/runtime/time_random_test.cpp`, `tests/runtime/worker_test.cpp`, and `tests/runtime/executor_test.cpp` comprise the independent `gloin_standard_test` target.

CTest discovers **1343 tests on Linux** and **1344 on Apple Silicon macOS**.

| Suite | Tests |
| --- | ---: |
| LexerTest | 34 |
| DiagnosticsTest | 21 |
| CheckedProgramTest | 13 |
| ParserTest | 54 |
| ScopeTest | 11 |
| VariablesTest | 17 |
| NumericTest | 12 |
| EndianTest | 7 |
| PackedTest | 36 |
| FunctionsTest | 12 |
| OperatorsTest | 17 |
| ControlFlowTest | 12 |
| ForUnlessTest | 15 |
| ContinueTest | 8 |
| BreakTest | 9 |
| SelectionTest | 7 |
| LoweringTest | 90 |
| SemaTest | 9 |
| SemaAsyncTest | 4 |
| MLIRSetup | 4 |
| CodeGenTest | 5 |
| CodeGenStructTest | 2 |
| CodeGenSpecTest | 2 |
| CodeGenGenericsTest | 4 |
| CheckedGenericsTest | 13 |
| ResultTest | 11 |
| BasicCodeGenTest | 6 |
| SpecTest | 8 |
| ArenaTest | 28 |
| ArenaRuntimeTest | 14 |
| AsyncTest | 2 |
| ArrayStringTest | 4 |
| UnlessTest | 1 |
| JitRunnerTest | 18 |
| CliTest | 35 on Linux, 36 on Apple Silicon (includes Mach-O deployment target coverage) |
| StandardModuleTest | 17 |
| StandardLibraryTest | 26 |
| StringLibraryTest | 22 |
| TextLibraryTest | 23 |
| NumericLibraryTest | 19 |
| NumericRuntimeTest | 16 |
| IoLibraryTest | 20 |
| IoRuntimeTest | 14 |
| NetworkLibraryTest | 29 |
| NetRuntimeTest | 7 |
| TlsRuntimeTest | 8 |
| TlsClientSmoke | 1 |
| HttpClientSmoke | 1 |
| HttpStreamSmoke | 1 |
| JsonSmoke | 1 |
| GloinFormatterSmoke | 1 |
| GloinToolingSmoke | 2 |
| GloinIntegratedStress | 1 |
| GloinFloatProofSmoke | 4 |
| GloinFloatChainSmoke | 4 |
| GloinFloatBatchSmoke | 8 |
| GloinFloatScheduleSmoke | 4 |
| GloinFloatArraySmoke | 2 |
| ContextLibraryTest | 30 |
| ContextRuntimeTest | 40 |
| MathLibraryTest | 14 |
| MathRuntimeTest | 12 |
| TimeRandomLibraryTest | 19 |
| HashmapLibraryTest | 15 |
| VectorLibraryTest | 10 |
| IntegratedExamplesTest | 17 |
| TimeRandomRuntimeTest | 13 |
| StandardRuntimeTest | 17 |
| WorkerRuntimeTest | 1 |
| ExecutorRuntimeTest | 25 |
| DeferredExecutionTest | 11 |
| ModuleTest | 29 |
| OrdinaryStructTest | 14 |
| EnumTest | 3 |
| PointerTest | 20 |
| MethodTest | 19 |
| DeferTest | 24 |
| CoreAcceptanceTest | 195 |
| E2ETest | 31 |
| ExternalRunnerTest | 8 |

The four older generic tests still check unchecked IR strings. Thirteen checked
generic tests cover JIT/native execution, specialized structs, functions, and
methods with their own type arguments, plus diagnostics. The orphaned `tests/lit/spawn.mlir` has been replaced by structured assertions in
`CodeGenTest.GenerateSpawn`: worker/main functions and returns, the constant i32
argument, spawn callee, operand, and handle type. No lit/FileCheck installation
is required. This test now exposes the missing spawn operation instead of
passing on a non-null module.

Maintained tests cover loops (SPEC-017), standard modules (SPEC-023), and local
modules (SPEC-029). The CLI also exercises `core_counter.gloin`, `hello_world.gloin`,
`arena_lab.gloin`, `module_lab.gloin`, `standard_library.gloin`, and
`strings_lab.gloin`, `text_lab.gloin`, `numbers_lab.gloin`, `io_copy.gloin`, `io_filter.gloin`, `file_tool.gloin`, `math_lab.gloin`, `simulation_lab.gloin`, `config_reader.gloin`, `statistics_tool.gloin`, `network_http.gloin`, `http_client.gloin`, `http_stream.gloin`, `json.gloin`, and `module_discovery.gloin`. The `.gloin` files under `examples/` pass `gloinc --check` on macOS and Ubuntu ARM64.

The [executor runtime tests](runtime/executor_test.cpp) fill a socket's send
buffer, complete a read on that same socket, then drain the peer to resume
the writer. They also cover duplicate writers, cancellation, close, expiry,
empty writes, oversized requests and peer shutdown.
Admission tests count frame allocations and check aligned captures. They
disable fresh allocations to verify zeroed reuse across different layouts,
including shrinking and growing in a single slot, and reuse after
cancellation with a read still pending. Under memory
pressure, idle frames yield space while uncollected results survive a
failed allocation and retry. Invalid ranges, overflow and insufficient
remaining capacity leave the queue and byte budget unchanged.
Frame I/O tests reject overflow, alignment padding and empty read ranges,
check guards and untouched bytes after short reads and EOF, and resume
a 1 KiB write at a nonzero offset after the peer drains its buffer.
The native readiness tests check independent read and write interest, data
before EOF, repeated level-triggered notifications, removal of a queued event
and re-registration with a new key on kqueue and epoll.
Driver tests keep another task runnable during a wakeup, drain more than one
batch of ready sockets and check deadline ordering after cancellation and
close. An injected clock exercises expiry with queued bytes, clock failure,
backward time and re-registration.

The [two-connection executor fixture](fixtures/executor/two_connections.gloin) runs from
a Gloin entry point in JIT and native O0/O2. It opens two loopback connections,
parks both readers and verifies that B completes before A receives its byte.
The reader echoes its first byte before the peer sends a second fragment or
cancels a subsequent read. This handshake makes the test independent of TCP
delivery timing. The fixture checks preservation of a previous reply,
cancellation at the second read, connection reuse and independent resume
positions for two tasks taking
different paths through three read sites. Zero-duration deadlines exercise
timeouts without sleeps. The [write cases](fixtures/executor/writes.gloin)
echo a byte, check empty and expired writes, and verify all 257 payload bytes
across a loop of short writes. Rejection cases cover operand types and order,
the deferred context, unchecked results and a slice reused across suspension.
The trace verifies reverse-order cleanup after a write and a second read,
including repeated cancellation. The [cleanup fixture](fixtures/executor/cleanup.gloin)
checks admission cost, capture timing, success, error details, cancellation
before entry, implicit return and reuse of a single frame in JIT and native O0/O2.
Loop registrations span multiple reads and writes. Exhaustion partway through
a loop drains the earlier copies and preserves capacity for the next task.
Runtime tests also inject an allocation failure and check idle-frame eviction.

## Running and inspecting tests

`GloinFloatProofSmoke` is written in Gloin. Its semantic driver runs 90 cases
under native O0, native O2, and JIT: signed zero, subnormal rounding, separate
rounding, scaling/division chains, branches, shrinking and growing loops, late
backedge inputs, mutable aliases, discarded overflow, and observable trap order.
JIT groups the 33 successful f32 and 40 successful f64 cases by width.
Each of the 17 expected traps keeps a separate process, for 19 JIT launches.
The structural driver checks 24 named f32/f64 kernels in LLVM-dialect output,
requiring redundant finite checks to disappear and necessary checks to remain.
See [floating SSA bounds](../docs/lowering.md#floating-ssa-bounds-2026-10-19).

Adjacent GIR floating-check regressions cover f32/f64 multiplication followed by
addition, both operand positions, discarded sums and separate rounding. Lowering
tests reject intervening operations, escaping products and conditional consumers;
mixed GIR/LLVM poison or undef cannot suppress the product trap after LLVM O2.
CLI cases check successful values and observable failure order in JIT, native
`-O0` and `-O2`. The [lowering guide](../docs/lowering.md#adjacent-floating-checks-2026-10-19)
documents the proof and its limits.

Local floating reductions have separate structural and execution tests. Both
widths retain a mandatory exit check and the original checked fallback; source
cases cover fixed arrays, borrowed views, empty loops, overlapping subranges,
separate rounding, discarded overflow and observable effect order. Refusal cases
cover unknown/escaped storage, missing/late/conditional initialization, escaping
SSA values, other failures and conditional exits. Optimized mixed GIR/LLVM
regressions require an unconditional trap after early overflow even when later
elements are poison or undef. See the
[local reduction proof](../docs/lowering.md#local-floating-reductions-2026-10-19).

Strided GIR loop versioning has lowering checks for the guarded fast/fallback
copies, checked floating arithmetic and SSA joins for counters used by the tail.
Rejected patterns include nonzero/escaped counters, variable or signed strides,
mismatched backedges, offsets outside a group and loaded descriptors. CLI cases
run in JIT, native `-O0` and `-O2`: zero through twenty input bytes, exact/spare
capacity, sentinels, overlapping slices, every short capacity across two groups,
unrelated overflow, a final header addition that overflows and huge strides or
limits. Observable traces verify that a failed entry predicate selects the
original sequence of writes and traps.

Child-process checks cover literal/empty arguments, normal and signaled exits,
poll/wait caching, alias invalidation, cleanup, inherited cwd/environment/streams,
nonstandard descriptor closure and signal-policy handling. The Gloin lifecycle
fixture runs in JIT, native `-O0` and native `-O2`; IR assertions require the
`gloin.abi_call` boundary. Native runtime checks also cover failed launches and
invalid process IDs. The pipe fixture runs a Gloin peer that writes 256 KiB to
each output before reading stdin; capture verifies binary bytes, exact and
overflow limits, early stdin closure, deadlines, closed-output/live-child waits,
and alias invalidation. Native tests cover descriptor leaks, closed host
standard streams, readiness/EOF, and SIGPIPE policy in a multithreaded host.
Launch-option tests cover relative executables inside a child cwd, inherited,
empty and supplied environments, invalid/duplicate entries, unchanged parent
state, grouped and ungrouped signals, retained exit status, descendant-held
pipes, unrelated-child survival, external reaping and failed-cwd descriptor
cleanup. The options fixture runs in JIT, `-O0` and `-O2` with GloinIR assertions.
It repeats both the default launch path and the 2 MiB child soft stack path.
An independent native probe verifies the actual soft/hard limits in all three
Gloin modes. Native cases check unchanged parent limits/signals, hard ceilings,
descriptors above a lowered limit, closed standard descriptors, failed setup
without leaked children/pipes, normal exit 127 and platform thread restrictions.
See [child processes](../docs/child-processes.md).

After a tests-enabled build (see [toolchain.md](../docs/toolchain.md)):

```sh
ctest --test-dir build --show-only=json-v1
ctest --test-dir build -j 1 --output-on-failure
ctest --test-dir build -j 4 --output-on-failure
ctest --test-dir build -R '^(E2ETest|ExternalRunnerTest)' -j 4 --output-on-failure
```

`GloinFormatterSmoke.LayoutAndTraversal` uses the Gloin test program in
[`formatter/main.gloin`](formatter/main.gloin), compiled to a native executable
and also run through JIT. It checks exact layout against `.input`/`.expected`
pairs in `fixtures/formatter/`, recursive traversal, symlink exclusions, CRLF,
CLI output and exit codes, and repeat formatting. Its independent Gloin token
scanner checks source preservation across `examples/`, `stdlib/`, `tests/`, and
`tools/`, including rejection fixtures. Installed/extracted copies in CI report
directories do not expand this corpus.

The [Gloin runner](formatter/runner.gloin) also creates its exclusive work
directory, launches/captures children, checks exit codes, and removes successful
fixtures. CTest only invokes the native harness; the temporary CMake script is
gone. Pipes and new process groups are enabled together. Each child has a
30-second communication deadline and 256 KiB input/output/error limits. Failures
retain the evidence directory and print its path. Cleanup is bounded to 64
levels and 64 KiB paths, assumes a stable owned tree, and tests broken/cyclic
links plus a link to a separate sentinel directory. Native and JIT assertion
passes, independent expected fixture bytes and token scanning are preserved.
This test does not require Python.
Build and run it with:

```sh
cmake --build build --target gloin_formatter gloin_formatter_tests
ctest --test-dir build -R '^GloinFormatterSmoke\.' --output-on-failure
```

Its aggregate limit remains 90 seconds. The repository style gate is
`build/gloinfmt --check .`.

The 1,296-pair integer-constructor matrix compiles one large program in three
modes. Its child deadlines are six times the ordinary CLI limit, and its CTest
limit is 120 seconds on macOS or 480 seconds on Linux/sanitizer builds.

The 52-layout packed-array construction oracle uses four times the usual child
and aggregate budgets: an isolated instrumented JIT compilation took 20.8 seconds.
It retains every encoding, byte assertion, and execution mode. The packed constant
conversion matrix constructs signed `APInt` inputs for negative values, so LLVM
debug assertions validate the fixture as well as the conversion helper.

Compiler CTest cases have a 30-second timeout on ordinary macOS builds and
120 seconds on Linux or sanitizer builds. Linux trap cases take longer under
VM/CI load; instrumented Debug cases can perform many compiler invocations
within one test. The filesystem/process signature matrix launches 143 compiler
processes and has a 300-second aggregate limit in sanitizer builds only. Its
isolated instrumented run took 119.9 seconds during release validation.
The 1,752-program native arithmetic matrix includes native, big-endian, and
little-endian integer types and has a 1,080-second aggregate limit. On Linux,
only the native children expected to trap load a test helper through
`LD_PRELOAD`. It disables core dumps for that process after exec, avoiding a
crash report per intentional signal. The helper installs no signal handlers.
Each trap still requires SIGILL or SIGTRAP within ten seconds. An ordinary
exit, timeout or launch error fails the check. The compiler, successful cases
and installed packages do not include the helper. The
integer-simplification trap matrix also covers all three orders and has three
times the ordinary compiler-test timeout. The arithmetic matrix runs alone on
all platforms; on Linux, the integer-simplification trap matrix and the GIR CLI
matrices also run alone because concurrent crash-report collection can exceed
their deadlines. Hosted 0.3.0 runs also exhausted child or aggregate deadlines
in the repeated-array, packed-bounds, integer conversion, TCP server framing and
buffered TLS matrices. CTest schedules those cases individually, plus the two
native float-array drivers in sanitizer builds. Child and test time limits still apply.
Individual compiler invocations allow ten seconds normally or 30 seconds under
sanitizers. On Linux ARM64, the repeated-array JIT invocation has a 20-second
minimum budget because it has timed out even in serial runs. The ordinary
30-second CTest limit still covers the full release-build case. The HTTP compiler/API
fixtures allow 60 seconds per compiler invocation and 150 seconds per CTest
case on both platforms. JIT compilation of the complete module can exceed the
ordinary ten-second harness budget under parallel load, including cold relocated
packages. HTTP integration fixtures allow 360 seconds for the entire matrix on both
systems. Each JIT invocation runs a complete scenario matrix to avoid repeated
compilation; request-level deadlines (including deliberate 500 ms expiry cases)
remain unchanged. No known failures are disabled or marked as expected
successes. The completed tooling candidate at `3ce4e81` passed the **987/987**
required gate and both **501/501** package gates on hosted macOS ARM64 and
Ubuntu x86_64. Serial and parallel audits each passed **1,030/1,034**, with
exactly the four unsupported async/spawn failures and no skips. The macOS
ASan/UBSan core passed **987/987**. All 48 example sources passed `--check`
locally on macOS and Ubuntu ARM64.

The [validation record](../docs/next-release-draft.md#current-local-validation)
distinguishes complete local audits, subsequent focused checks and the complete
hosted matrix. It preserves initial timeouts, the macOS exiting-process cleanup
race, the early-413 peer correction and laptop sleep interruptions. All checks
still run. The expanded 0.2.0 workflows have a 90-minute overall budget for
fresh builds, package matrices and full-suite audits; individual test and
child-process deadlines are unchanged.

Those counts describe 0.1.0. Current release validation is recorded in the
[release guide](../docs/release-0.2.1.md#verification-boundary).

The [HTTP acceptance runner](http/README.md) verifies the streaming example
against a concurrent Gloin peer in JIT, native `-O0` and `-O2`, over HTTP and
HTTPS. It checks response bytes, rejected requests and connection cleanup.

## Development features after 0.0.4

Eleven `ResultTest` cases check success and failure returns, explicit forwarding,
required `.erroneous` proofs including early returns, invalid construction and
storage, `result<void>`, static error messages, immutable i32 diagnostic codes,
code preservation through copying/forwarding/matching, constructor evaluation
order, source-typed struct/array/string
payloads, numeric literal context at every scalar width, JIT and native output,
and checked `@std`/`@strings` APIs. GloinIR verification rejects malformed error
layouts and premature storage access. Filesystem mutation tests preserve errno
and library categories, reject invalid paths before mutation, and verify close
alias invalidation. Raw memory
and custom arena acceptance cases check allocation, alignment, typed placement,
release, and rejected unsafe arguments. Direct byte-slice I/O and vector live
views/collection methods run through compiler, runtime, and packaged examples.
Twenty-nine `NetworkLibraryTest` cases exercise local HTTP over JIT and native
executables, exact request-head limits and injection rejection, every response
split point, one-byte chunk decoding, malformed/truncated framing, metadata/body
limits, built-in results, address construction, and socket alias close state.
Streaming decoder cases vary every split with 1–3-byte reusable output buffers,
stop at final-head/output boundaries, preserve following bytes, and enforce
cumulative body limits. Independent TCP packet oracles and 24 seeded loss,
reordering and duplication simulations run for both IPv4 and IPv6, covering
sequence wrap, simultaneous open,
flow/congestion control and close timers. Additional JIT/O0/O2 fixtures cover
fragment ambiguity, UDP/ICMP dispatch, validated path-MTU quotes and
resegmentation, generation handles, TIME_WAIT retirement, HTTP server framing,
and verified HTTPS over lossy Gloin TCP for both families. IPv6 cases add
independent header/checksum vectors, all alignments modulo 16, bounded extension
chains, atomic fragments, overlap poisoning, maximum UDP size, endpoint fragment
dispatch, ICMP suppression/rate limits and checked full-address ISN calls. Native tests check raw packet framing,
secret-dependent ISNs, bounded TLS BIOs, hostname rejection and truncated EOF.
[The raw-packet acceptance harness](tcpip/README.md) adds independent Linux
kernel TCP and Python TLS peers, plus repeatable complete-server measurements.
`HttpClientSmoke.LocalPeers` checks HTTP and verified HTTPS against local peers
in JIT/native modes, including multi-buffer binary POSTs/responses, certificate
rejection, deadlines despite progress, and connection cleanup. It also runs the
packaged example with an ephemeral port. The zeroed-array acceptance case now
checks a 64 KiB byte buffer in JIT and default native output. Seven `NetRuntimeTest` cases check nonblocking and
close-on-exec flags, readiness, partial-I/O statuses, TLS client validation, and invalid arguments.
Eight `TlsRuntimeTest` cases add independent direct-OpenSSL interoperability,
TLS 1.2/1.3 and old-protocol rejection, reusable configuration lifetime,
encrypted/mismatched key rejection, binary backpressure, graceful shutdown,
truncation and SIGPIPE policy. Two compiler cases check the new source-typed
GloinIR ABI calls, public setup failures and private primitive access.
`TlsClientSmoke.LocalPeers` now uses the [Gloin TLS driver](tls/README.md);
trusted, wrong-host, untrusted, aliases and shutdown run in JIT/`-O0`/`-O2`.
`HttpStreamSmoke.LocalPeers` runs known-length uploads, early rejection,
producer/consumer pauses, deadline expiry during both pauses, partial output
consumption, alias cancellation, short/excess input, and truncation after body
delivery. It also runs 32 simultaneous exchanges over HTTP and HTTPS in JIT and
native modes; 31 bodies exceed reusable buffers and one peer remains stalled
until cancelled. Package gates run the installed streaming example too.
The [network guide](../docs/networking.md) and [client guide](../docs/http-client.md)
state the supported HTTP subset.

Four request-decoder cases execute in JIT,
`-O0`, and `-O2`: every wire split, binary bodies, head boundaries, zero/tiny
output windows, pipelined suffixes, exact size budgets, malformed/truncated
framing, and permanent failure after a delivered prefix. The loopback example
receives a chunked binary POST in three-byte socket reads in all three modes.

`JsonSmoke.CodecAndState` checks `@json` in JIT, native `-O0`, and native `-O2`
modes. The deterministic corpus contains 142 accepted documents, 53 rejection
cases, and 54 Unicode cases checked against fixed independently verified input,
decoded-byte and encoded-output data. The corpus was frozen from the earlier
independent codecs; [provenance and update rules](fixtures/json/README.md) keep
the oracle separate from the production codec. The Gloin driver handles child
execution, capture, deadlines and fixture cleanup. The fixture additionally checks buffer/depth limits, grammar
states, failure latching, duplicate-key order, reader copies, offsets, and
numeric conversion boundaries. Package verification runs the same checks with
installed and relocated compilers and their packaged JSON example. See the
[JSON contract](../docs/json.md).
The [repository-tool guide](../docs/repository-tools.md) covers the Gloin
documentation/report checkers and their native/JIT rejection tests.
The JSON matrix passed JIT/`-O0`/`-O2` with source-tree, installed, and relocated
compilers on macOS and Ubuntu ARM64 as part of the complete local release gates.
See the [development HTML guide](../docs/site/development/index.html) for the
implemented language boundary and the linked API guides for exact rules.

## Integrated examples (SPEC-030h)

Seventeen `IntegratedExamplesTest` cases run the configuration reader, selected-column
statistics tool, and simulation. They cover file/CLI success, exact grammar/size/numeric
bounds, independent integer-sum and seeded simulation references, retained string
copies, module composition, existing destination preservation, and external LLVM
execution. Real examples/data are installed and relocated with the runtime.

In-process runs use a scoped backing allocator to count actual native arena blocks,
enforce a 512 KiB budget, inject block-allocation failures, and require no live
allocations on return. 100,000-line/record streams use two blocks each; repeated
failures preserve descriptor counts. Source-library substitutions inject write,
flush, and close failures; controlled clocks test simulation failures. Two additional
`ArenaRuntimeTest` cases verify nested allocator scopes, retained allocator contexts,
failure restoration, and thread isolation. These checks participate in required
and sanitizer gates. The larger [Gloin stress driver](integrated/README.md)
checks all three programs at one million records/samples with a 2 MiB soft stack
limit, including rejection of one-over-limit inputs. It is required by `check-core`
and installed/relocated package checks. See [the guide](../docs/integrated-examples.md).

## Overlap-safe slice copying (0.3.0 development)

Three `CoreAcceptanceTest.SliceCopy*` cases cover all 1,296 pairs of ranges in a
seven-element array against an independent immutable snapshot, including both
overlap directions, identical/empty ranges and short destinations. Separate
buffers and destination tails, overlapping placements with different element
boundaries, packed bytes with spare bits and endian fields, shallow pointer copies
and zero-sized elements run in JIT and native `-O0`/`-O2`.
Read-only destinations, mismatched endian element types and direct calls to the
private direction primitive remain rejected. A `LoweringTest` case executes the
typed copy-direction operation through exported LLVM and rejects forged operands.

## Recoverable arena vectors (0.3.0 development)

Ten `VectorLibraryTest` cases cover result-returning construction, reservation,
push, insertion, append and cloning. JIT and native `-O0`/`-O2` check captured arguments,
live elements, overlapping appends in both directions (including typed placements
with different element boundaries), packed spare bytes,
zero-sized elements and signed/byte-extent limits. Per-arena allocation injection
checks failure before publication, unchanged counters/pointers/aliases, retries,
and that invalid/no-op requests do not allocate. Result handling, mutability and
private reservations remain checked. Clone checks cover independent buffers and
counters, shallow pointer elements, same/different arenas, source arena reset,
empty clones, allocation failure and retry. The suite participates in core and package
validation; older vector regressions remain in `CoreAcceptanceTest`.
The same placement-overlap regression exercises fallible arena append and both
older boolean append methods. Additional checks preserve geometric capacities,
fixed-capacity rejection without writes, empty appends, full-width length limits,
packed spare bytes, one allocation per arena append, and the older allocation
failure trap in JIT and native `-O0`/`-O2`.

## Hash maps (0.2.1 API, 0.3.0 allocation)

Fifteen `HashmapLibraryTest` cases cover growth, colliding probe chains and wraparound,
backward-shift deletion, shared aliases, mutable lookup, clear, and iteration.
Every integer width, boolean keys, counted-byte string keys, aggregate values,
and stored null pointers run through JIT and native `-O0`/`-O2` execution.
External LLVM execution verifies the shared runtime ABI. Allocation injection
checks constructor/growth rollback and retry. Repeated replacement and churn
through distinct keys within capacity must never allocate. Deletion tests skip
entries at their home buckets while repairing wrapped chains; a 12,000-operation
mixed workload checks every lookup against an independent array model. Bucket
masking is checked against remainder across power-of-two capacities. The private
owned-storage bridge checks typed capacity, alignment, overflow, untouched empty
slots, cleanup and GloinIR ABI calls in JIT/O0/O2.
Native allocator accounting checks that growth releases obsolete tables while
another map and ordinary allocations share the arena. Repeated state-allocation
failures must release unpublished tables before arena cleanup. These checks
bound requested backing bytes, not process RSS or elapsed time.
Rejection cases cover unsupported keys, private storage/primitives, receiver
mutability, and discarded results. The suite also checks canonical module identity,
replaceable library source, malformed native signatures, and the packaged example.

## Timing and seeded randomness (SPEC-030g)

Nineteen `TimeRandomLibraryTest` cases cover duration overflow/units, backwards
ticks, exact PRNG vectors, independent copies, invalid bounds without advancement,
forced rejection, both unit-float endpoints, and the one-word float mapping.
Deadline tests exercise the full tick range, expiry, backwards readings,
poll rounding and the maximum poll wait in JIT and native `-O0` and `-O2`.
They verify JIT clock binding/restoration, failure normalization, module privacy,
replaceable source modules, malformed native ABIs, and external LLVM execution.
Both guide programs and the packaged simulation execute verbatim; an injected
clock checks the complete simulation's elapsed report exactly.
Bounded sampling's built-in result rejects ignored and unproven access, retains
GloinIR result operations, and executes success/error matches in JIT and native
`-O0`/`-O2` modes without changing the versioned draw sequence.
Timing results additionally reject discarded/unproven/inactive payload access
and old wrapper names. Boundary arithmetic, zero/full-range instants, matches
and forwarding run through GloinIR, JIT and native output. Injected clocks check
exact error messages, category/errno preservation through copies and forwarding,
EIO fallback, invalid callback normalization, repeated invocation isolation and
backwards/equal ticks; the checks use no sleeps or timing thresholds.

Thirteen independent `TimeRandomRuntimeTest` cases cover four reference seeds,
counter wrap, both word endpoints, timespec overflow, errno preservation,
callback status normalization, copied descriptors and borrowed userdata,
nested scopes, invalid/out-of-order/foreign-thread pops, exception restoration,
and concurrent thread isolation. Both suites are required and run under native
sanitizers; compiler cases also run against installed and relocated packages.

## Numerical utilities (SPEC-030f)

Fourteen `MathLibraryTest` cases execute all 47 public functions, typed constants,
signed-minimum absolute overflow, signed-zero selections, clamp bounds, floating
rounding, domains, finite subnormals, independent numerical references, and the
explicit `def foo: int = -some_val;` initializer. Canonical module privacy, wrong
signatures, invalid private selectors, replaceable source policy, native symbol
collisions, malformed MLIR ABIs, and all four external LLVM math ABIs are covered.
Both guide programs and the streaming geometry/statistics example run verbatim,
including invalid/empty input and installed/relocated package execution.
The migrated built-in results reject discarded calls and unproven payload access;
GloinIR emission and native `-O0`/`-O2` execution preserve distinct error messages.

Twelve independent `MathRuntimeTest` cases verify both widths against exact cases,
decimal constants (4 scaled machine epsilons), trigonometric/logarithmic identities
(16 scaled epsilons), halfway neighbors, large integral rounding, domains and
nonfinite native inputs, zero signs, representable subnormals versus underflow,
overflow, stable hypot, and errno/floating-environment restoration on success and
failure. Concurrent host threads retain independent rounding environments. These
suites participate in required and sanitizer validation; compiler cases also
participate in installed/relocated validation.

## Filesystem and process context (SPEC-030e)

The filesystem/context `ContextLibraryTest` cases cover the lexical path matrix, exact/overflow
bounds, both join allocation failures, metadata/mutations, CLI forwarding and
filename escaping, missing/empty/copied environment values, process allocation
failures, host cwd, invocation argument restoration and rejected NUL, type/privacy
checks, native collisions/ABIs, directory iteration, external execution, and the packaged tool/guide.
Filesystem result checks cover mandatory handling, proven payload access, exact
missing-path errno, empty and repeated directory end, retained entry names,
allocation failures before opening and after consuming an entry, and JIT/native
`-O0`/`-O2` execution through typed GloinIR. End-of-directory succeeds without
allocating; failures expose diagnostics without a success payload.
The tool runs from another directory with spaced paths, missing/empty/nonempty
labels, and malformed options that leave the filesystem untouched.

The native filesystem/context `ContextRuntimeTest` cases cover regular files/directories/broken
symlinks/FIFOs, counted paths and invalid-input preservation, mkdir/unlink/rename
semantics, directory cursors, permission errors, deep-copied C argument scopes, invalid/LIFO cleanup,
thread isolation, raw environment bytes, exact cwd bounds, and deleted cwd.
Symlink tests cover creation without replacement, immediate target reads for
normal/broken/cyclic links, exact/overflow/zero bounds, allocation failure,
counted non-UTF-8 bytes, intermediate-component cycles and unlink ownership.
The Gloin symlink and workspace fixtures run through JIT and native `-O0`/`-O2`, with GloinIR ABI
assertions and public-signature/result-handling checks. Workspace tests cover
canonical exact/overflow/zero limits, broken/cyclic paths, exclusive private
temporary directories, rejection of nonempty directories/final symlinks/special
leaves, and every arena allocation failure before creation. Further native
cases cover child processes as described above. The inventory table gives the
current totals for both suites.
Both suites belong to required and sanitizer validation; compiler cases also run
against installed and relocated packages.

## Streams and files (SPEC-030d)

Twenty `IoLibraryTest` cases exercise borrowed stdin/stdout/stderr, compatible
stdio buffering, each file mode and I/O method, alias close state, bounded binary
reads and EOF, partial read_all prefixes, wrong directions, malformed paths,
OS errors/messages, metadata allocation before destructive opens, read allocation
failure without consumption, scratch reuse, failed-close invalidation, write_line
suffix failure, receiver mutability/privacy, native signatures and collisions,
external LLVM execution, and packaged copier/filter/guide programs.
Buffered reads mix single bytes and bulk transfers across refills, including
NUL, 255, short EOF, invalid buffers, failed refills and close with unread data.
Line reads cover capacities 1–8, split CRLF, standalone CR, empty records,
exact fits, overflow recovery and the final unterminated line.
The migrated APIs use built-in results and caller-owned transfer state. Tests
perform real text/direct reads and writes before injecting deterministic failures,
verify exact retained bytes/counts and native codes, then check that closed calls
reset state without touching the destination. JIT and native `-O0`/`-O2` executions
agree; IR assertions retain nominal result types and GloinIR error/ABI operations.
Discarded I/O calls and unproven File/message payloads are rejected. Process-context
queries similarly enforce handling and payload proofs while retaining missing,
empty, allocation-failure and native cwd-error distinctions.

Fourteen independent `IoRuntimeTest` cases cover real binary/empty files,
exclusive create/append/truncate, actual and injected permission errors, chunk/line/
read_all boundaries, partial read errors, deterministic short/failing/zero-progress
writes, injected flush/close failures, broken pipes with preserved signal state,
bounded diagnostic messages, and 2,000 open/close cycles with descriptor checks.
Injection is per-call or per-stream; no process-global test hooks change runtime
behavior. Both suites are required by `check-core` and ASan/UBSan; compiler tests
also run against installed and relocated packages.

## Numeric text and conversion (SPEC-030c)

Nineteen `NumericLibraryTest` cases execute the public numeric APIs, recoverable failures,
exact/rounded/truncated conversion choices, signed zero, arena allocation failure,
and fallible integer constructors across 1,296 native/endian type pairs in JIT,
`-O0`, and `-O2`, including all widths 1–64, dynamic boundary inputs, error
diagnostics, literal failures, generic targets, and single evaluation,
invalid-precision preflight, source type/privacy checks, reserved runtime-name
collisions, malformed native ABIs, and external LLVM execution. The statistics
example and all three complete [guide](../docs/numbers.md) programs run verbatim against
normal, installed, and relocated compilers.

Sixteen LLVM-independent `NumericRuntimeTest` cases check integer limits, counted
strict grammar, long inputs, direct-width midpoint rounding, finite float extremes,
subnormals, signed zero, boolean spelling, 20,000 sampled float bit patterns,
locale independence, formatting buffer guards, fixed rounding and precision,
safe conversion boundaries, and cleared payloads on every native failure class.
Both suites are required by `check-core` and ASan/UBSan validation. A separate
million-iteration composition of parsing, formatting, conversion, cursor traversal,
and arena reset passes with a 2 MiB stack.

## Text traversal and construction (SPEC-030b)

Twenty-three `TextLibraryTest` cases cover split/line boundary semantics, independent
cursor positions and borrowed views, invalid delimiters, bounded concat/repeat/
replacement/case conversion, overflow and empty-output paths, independent result
lifetimes, all 256 byte values, shared builder state, atomic failed appends,
zero capacity, read-only queries, snapshots, and source reset/free.
Byte-slice appends exercise mutable/read-only sources, all byte values, source
mutation after copying, empty/full builders, capacity failure and retry, shared
aliases, independent snapshots, no allocation, and checked API restrictions.

Per-handle allocation injection exercises combined builder allocation failure
and snapshot failure through the actual arena bridge. JIT and native `-O0`/`-O2`
check one allocation for zero/nonzero capacities, alignment after prior byte
storage, all byte values, shared aliases, retained snapshots, retry, and size
validation before allocation. 10,000 append/clear iterations followed by an
injected second-allocation failure verify that mutation and cursor traversal
allocate nothing. Private primitive
range/null/type guards, public mutability/privacy, and external LLVM execution
are checked. The packaged report and both guide programs run verbatim against
normal, installed, and relocated compilers. The suite is part of `check-core`
and sanitizer validation. A separate million-iteration composition of splitting,
case conversion, building, snapshotting, replacement, and scratch reset passes
with a 2 MiB stack.

Development regressions reject discarded append results, inactive payloads,
private cursor construction and zeroed cursor arrays. They exercise repeated
cursor end, empty items, exact error codes, aliases and atomic failed appends
through GloinIR, JIT and native `-O0`/`-O2`.

## Byte strings (SPEC-030a)

Twenty-two `StringLibraryTest` cases cover the byte-string functions, including
canonical built-in results and their checked aliases, shared status
compatibility, unsigned ordering, NUL/arbitrary bytes, UTF-8 byte slicing,
extreme/empty bounds, first/absent/empty search, exact ASCII trimming, and a
64-case independent search/order oracle. They exercise copy lifetime independence,
source reset/free and overwrite, injected allocation failure, allocation-free
queries, cleared handles, type/arity/privacy diagnostics, native-name collisions,
reserved struct names, primitive bounds traps, null empty descriptors, JIT ABI
validation, external LLVM execution, and the packaged configuration example.
Both Gloin code blocks in [the API guide](../docs/strings.md) compile and execute
verbatim in the maintained suite. The suite is required by `check-core` and
installed/relocated package validation.

Development regressions also reject unchecked, discarded and inactive results,
verify exact messages/codes and alias behavior, and preserve codes through
forwarding and match in GloinIR, JIT and native `-O0`/`-O2`.

Direct `strings.byte` access preserves NUL, high bytes and UTF-8 byte positions,
evaluates arguments once in order, and traps on empty/end/maximum-index reads
even when discarded. JIT and native `-O0`/`-O2` verify the trap precedes later
side effects and distinguish signal termination from child timeouts.

Two additional `StandardRuntimeTest` cases verify all 256 byte values, exact-sized
copy destinations and guard bytes, no implicit terminator, and null-pointer
zero-length copies. The native runtime is instrumented by the sanitizer build.
A manual stress run of `strings_lab.gloin` expanded to one million iterations
also passes with a 2 MiB stack; its scratch arena is reset each iteration.

## Standard input and conversions (SPEC-030)

Twenty-six `StandardLibraryTest` cases cover the source API, prompts/stdin,
checked results and error codes, integer boundaries, exact output bytes, wrong types/arity,
EOF/empty/CRLF/final lines, NUL/non-UTF-8 bytes, zero/exact/oversized limits,
allocation and I/O errors, retained strings across growth, arena reset/free,
deferred views, zeroed bytes, private primitives, symbol collisions, JIT ABI
validation, replaceable library source, external LLVM execution, and the packaged
interactive example. The fixture can redirect stdin to a real file.

Fifteen independent `StandardRuntimeTest` cases cover decimal grammar and bounds,
syntax-vs-overflow precedence, counted non-NUL-terminated input, 10,000 deterministic
round trips, bounded terminated formatting, input/EOF/line endings/raw bytes,
oversized-line draining, I/O errors, and zero-initialized arena reuse. The native
runtime and compiler are instrumented by the sanitizer build. CLI/library tests
also run against installed/relocated packages.

## Local modules (SPEC-029)

Twenty-nine `ModuleTest` cases cover source-relative and parent paths, optional
extensions, spaces, shared dependencies and nominal types, unique emitted symbols,
exported constants, private declarations/fields/methods, isolated file scopes,
imported entry names, unused invalid code, forbidden globals, constant errors,
duplicate imports, shadowing, symlinks, cycles, depth limits, located diagnostics,
fresh reads, standard dependencies, native primitive identity, in-memory roots,
qualified deferred calls, invalid function values/addresses, deterministic
directory discovery, local `#name` packages, and the module lab.
Successful cases execute through the CLI; selected cases inspect LLVM definitions
and execute externally. Negative cases exercise every CLI compilation mode.
The suite participates in required, sanitizer, and installed/relocated package checks.

## Arena allocation (SPEC-028)

Twenty-seven `ArenaTest` cases exercise the source API, all scalar types, nested
struct/string/pointer values, native layout, shallow copies, initialized references,
fallible allocation, mutable receivers, stable linked objects, reset/handle
aliasing, cleared-handle traps, evaluation order, deferred allocation, module
privacy, other allocator types, exact runtime ABIs, forced failure, and external
LLVM execution. They participate in required and installed/relocated package checks.
The previous unchecked `Arena::new` test has been replaced by these executable
source tests. Core fixtures cover success, invalid type-valued arguments, the
required import, and use of a cleared handle.

Slice-allocation regressions check exact native/endian/compact bytes and zeroed
packed tails, requested base alignment, empty and full-u64 zero-sized views,
read-only aliases, nested ordinary values, captured fill effects, recoverable
allocation failure, no allocation on invalid requests, private intrinsics and
GIR capability rejection. Packed-record element regressions preserve independently
specified bytes and spare bits through fill, copies, calls, nested arrays,
references and allocation; they exercise zero-sized full-u64 counts, backed
one-past references, invalid encoding/capabilities and negative signed bounds
in JIT/native `-O0`/`-O2`. Packed-copy regressions check forward/backward/self
overlap, zero-width/full-count copies, no writes on unequal lengths, read-only
source capability, encoding rejection, record spare bits, and an independent
bit-at-a-time oracle at both guard-page boundaries for native and qualified
integers in both orders. Packed indexing proofs cover exact descriptor snapshots
and fixed-array extents, retain guards after aliased index/descriptor changes,
and keep read-only element loads fresh across writes. Guard-page copy oracles
also exercise bounded dynamic reads across one through eight containing bytes.
A lowering regression rejects forged nested nominal
element extents in slice initialization and source/layout bridges. Negative
signed indexing/ranges trap before assignment RHS effects even on huge
zero-sized slices in JIT/native `-O0`/`-O2`.

Fourteen independent `ArenaRuntimeTest` cases exercise the actual native allocator,
including alignment through 64 KiB, mixed-size object contents across growth,
zero-sized allocations, large blocks, reset retention/reuse, independent arenas,
overflow, deterministic allocation failure, unchanged state on failure, and
balanced releases. Individually releasable collection blocks also check arbitrary
release order, repeated allocation failure, and reset/free cleanup while preserving
unrelated bump storage. This target builds without the compiler/backend and runs under
ASan/UBSan. On macOS, the external LLVM test preloads the test executable's ASan
library before loading an instrumented arena runtime into `mlir-runner`.

The maintained example is `examples/arena_lab.gloin`. A manual stress run with
one million particles over two frames passes under a 2 MiB stack. Retired arena
references are never dereferenced by valid tests: reuse of retained storage does
not provide general stale-reference detection.

## Function-exit defer (SPEC-027)

Twenty-four `DeferTest` cases cover registration-time capture of all scalar
widths, strings, structs, pointers, and method receivers; conditional/zero-loop
registration; repeated mixed loop sites; reverse ordering; explicit, implicit,
and nested early returns; return-value preservation; recursive and nested logs;
module/native-output calls; invalid operands/captures; no unwinding on traps;
nullable receivers; and native allocator-name isolation. A stress test retains
100,000 registrations and checks every reverse-order value. External LLVM
execution verifies the same result independently. Instrumented native calls
count 220 allocations and zero pending records at completion; a forced null
allocation traps. Malformed allocator ABIs are rejected before JIT invocation.

The suite and source fixtures participate in required and installed/relocated
package checks. The former blanket defer rejection now tests a non-call operand.
`run/defer.gloin` verifies conditional and loop cleanup; `trap/defer_cleanup.gloin`
verifies a failure inside cleanup. The old loop-header rejection now targets
`defer` in an initializer, since defer in the body is valid.

## Methods (SPEC-026)

Nineteen `MethodTest` cases cover static construction, explicit instance receivers,
mutation, readonly local/parameter storage, forward/recursive calls, receiver and
argument evaluation order, aggregate/pointer results, numeric literal context,
null handling, isolated member namespaces, module exports and private helpers,
nominal type mismatches, malformed signatures/bodies/calls, rejected temporary
receivers, loop storage, and external LLVM execution. IR assertions require one
self pointer for instance methods and none for static methods. The suite and
three source fixtures (successful methods, invalid receiver, null access in a
method) participate in both required and package checks.

## Pointers and references (SPEC-025)

Twenty `PointerTest` cases cover all scalar pointees, whole structs/strings,
stable local/parameter addresses, read-only views, nested pointer qualifiers,
reference/raw-pointer conversions, recursive struct links, privacy, null traps,
evaluation order, invalid addresses, live aliases, caller-reference returns,
entry-block allocation in loops, native field layout, and external LLVM execution.
`run/pointers.gloin` and `trap/null_dereference.gloin` add maintained source
acceptance. Former blanket pointer rejections now assert pointee mismatches and
null-reference errors. All these cases are in the required gate and package checks.
Lifetimes remain manual; these tests do not claim borrow checking or dangling
pointer detection.

## Ordinary structs (SPEC-024)

Fourteen `OrdinaryStructTest` cases exercise nested value copies, forward types,
parameters/returns, field writes, strings and empty records, literal evaluation
order, signedness and floating fields, exact initialization, and loop-local
storage. Negative cases cover unknown/duplicate/missing/private fields,
recursive layouts, wrong nominal types, uninitialized reads/writes, immutable
roots and nested fields, temporary receivers, invalid method receivers, and legacy
packed forms without explicit bit order. Context reuse checks prevent backend
type names leaking between programs.
Layout tests assert padding, field offsets, and ABI alignment using both the
native layout and explicit 32/64-bit pointer layouts. An external LLVM runner
independently executes an aggregate call and field mutation.

The required gate and package checks include this suite and the maintained
`run/ordinary_struct.gloin` source fixture. Prior ordinary-struct rejection
fixtures now reject packed declarations without explicit bit order; invalid
member access on a function remains an error.

## Packed memory layouts and exact-width integers (0.3.0)

Twenty-nine `PackedTest` cases cover all native integer widths from 1 through 64,
constant conversion bounds across every native/endian width and sign pair,
recoverable runtime narrowing failures and arithmetic traps, generic arithmetic,
arrays, and results.
IR checks retain nominal packed schemas, reject forged offsets and ordinary
scalar-field addresses, enforce the foreign ABI policy, and verify bytewise
copies under synthetic little- and big-endian target layouts. Nine-byte field
checks require bounded eight-byte/one-byte accesses with alignment one and the
appropriate target-dependent byte swaps.

A regression lowers 64 functions mixing proven unsigned arithmetic with signed
`i13` division. It checks signed LLVM operations and JIT/native results so newly
allocated operations cannot inherit proofs belonging to erased operations.

Native guard-page tests compare 480 combinations of field width, starting bit,
signedness, and record order against an independent per-bit C oracle. Each
combination runs 70 inputs at both edges of a writable page, at `-O0` and `-O2`.
These checks catch out-of-object memory accesses and changes to neighboring bits.

Fixed packed integer arrays have independent per-bit construction checks for
13 representative widths, both signs and both orders, in JIT/native `-O0`/`-O2`.
IR verifiers reject forged byte extents and element encodings; semantic checks
reject implicit ordinary/packed/order conversions. `run/packed_array_values.gloin`
checks exact sizes, embedded endian arrays, zeroed tail bits, and preservation of
nonzero tail bits through copies, generic calls, results and aligned allocation.
Dynamic indexed updates use 52 signed/width/order combinations, nine indices
and 70 inputs per index at both guard-page edges in native `-O0`/`-O2`, comparing
all bytes against an independent oracle. JIT/native checks cover destination,
index and RHS ordering, captured repeated fills (including empty arrays),
temporary reads, endian elements, and bounds traps before RHS side effects.
Semantic/IR checks reject scalar borrows and strengthened write capabilities.
Packed-slice cases cover nested subranges at every bit position, aliases and
read-only weakening, empty ranges, descriptor copies/calls, signed/endian
elements, ordinary slices containing packed arrays, and range/index traps in
JIT/native `-O0`/`-O2`. IR rejects strengthened subrange capabilities; source
checks reject encoding changes and temporary-array borrows.
Storage-size tests distinguish native/bit strides, partial-byte tails, empty
elements, full-u64 counts whose bit product would overflow, and the exact
largest fitting `u13` count. They check `OVERFLOW`/`INVALID`, element-storage
alignment, invalid type arguments, and private layout-intrinsic boundaries.
Byte-backed view tests cover checked capabilities, nested/aliased writes,
nine-byte integer footprints, exact and insufficient capacities, empty and
one-past positions, maximum offsets/counts, error precedence, and no-write
failures in JIT/native `-O0`/`-O2`. GIR rejects forged writable views from
read-only bytes.
Split tests cover all eight starting bits and every boundary of `u3`, `u8`,
and `u13` views in both orders, endian elements, empty endpoints, maximum
out-of-range positions, unchanged backing bytes, returned aliases, read-only
capabilities, private queries and GIR type rejection in JIT/native `-O0`/`-O2`.

The required core gate also runs `run/packed.gloin` in JIT and native modes. It
exhausts all 65,536 `u13`/`u3` combinations in each bit order and checks six-byte
stride, unaligned placement, nested and generic records, field updates, and
representation preservation through copies, calls, result payloads, argument
capture, and deferred mutations. The independent lab in
`../gloin_examples/packed_lab` extends these checks with runtime binary input,
schema conversion, and overlapping copies against a Python oracle.

See the [packed layout contract](../docs/packed-layout.md) for supported field
types and reference restrictions, and the [0.3.0 draft](../docs/release-0.3.0-draft.md)
for measured results and remaining platform validation.

## Standard modules and output (SPEC-023)

Seventeen `StandardModuleTest` cases cover exact UTF-8/NUL/escape/percent bytes,
empty strings, newlines, constants and delayed locals, call evaluation order,
branches and loops, file-wide imports, namespace shadowing/conflicts, wrong
arguments, unsupported modules/members, void-value rejection, silent checking
and IR modes, repeated compilation/JIT execution, invalid runtime ABI rejection,
and output write errors. File-loading tests replace `std.gloin` to change behavior
and signatures, add `math.gloin` without compiler changes, reject missing/empty/
unreadable files, preserve library diagnostic locations, enforce private exports
and scope isolation, and verify the byte-output primitive's visibility.
`CoreAcceptanceTest.StandardHelloWorld` drives a maintained
source fixture through the CLI. The required `check-core` target and installed/
extracted package checks include this suite.

As requested for SPEC-023, CLI tests now assert main's result modulo 256 as the
host exit status, independently of imports and explicit stdout. Full i32 results
remain checked by the JIT and external execution suites. Prior milestone evidence
below describes the old CLI contract at the time those checks ran.

## Lexical contract checks

All 34 lexer tests pass, including the seven failures from the original audit.
They cover reserved words versus identifier prefixes, operators adjacent to operands,
LF/CRLF and comment positions, repeated EOF, malformed numbers and quoted literals,
escape spelling, Unicode scalars, invalid UTF-8 in tokens and comments, BOM/NUL,
unsupported trivia, and progress with bounded spans for every byte value.
The literal grammar and reserved-token policy are defined in
[language specification](https://github.com/kubabialy/gloinc/wiki/Language-Spec#lexical-literal-forms-spec-008). Token recognition does not
establish parsing, type support, numeric conversion, or string execution.

## Parser contract checks

All 54 parser tests pass. The contract cases cover complete canonical programs,
identifier conditions, precedence/associativity, newline trivia at every token
boundary, strict lists, mandatory annotations, modifier order, declaration scopes,
statement-only assignment, required loop separators, malformed/truncated input,
source spans, excessive nesting, and deferred syntax composition.

`ParseMode::Core` is the default used by `compile_source`. Stage-isolated tests
explicitly select `ParseMode::SyntaxOnly` for fragments and legacy forms.
Only core mode accepts `spawn` and `suspend` expressions. A precedence test
verifies that `suspend` binds to the qualified call before an infix operator.
Both modes reject obsolete modifiers, untyped receivers and malformed lists.
The method fixture uses `def pub greet(self: *Person)`, and the generic pair
fixture includes its field separator. The standalone `unless` fixture uses
the statement API and checks its condition, body and EOF.
[The parser contract](../docs/parser.md) documents consumption and failure rules.

## Source diagnostics and pipeline checks

The 21 diagnostic regressions cover owned token/AST source spans, CRLF locations,
malformed/unterminated input, partial-AST rejection, semantic failure propagation,
non-boolean conditions, unsupported nodes, codegen failure/module disposal,
void-call value checking, explicit rendering, generated MLIR locations, reserved
syntax rejection, encoding errors in trailing comments, type/literal separation,
the `await` migration hint and its source span on both reads and writes,
and rejection of runtime calls in constant initializers.
`DeferredExecutionTest.SuspendRequiresDeferredIO` checks that a deferred echo produces
one `gloin.suspend_read` and one `gloin.suspend_write`. It also verifies that
the compiler rejects suspension on an ordinary value.
The array regressions check `gloin.suspend_read_into` with a 16 KiB range,
reject invalid destinations and require checked results. The
[bulk fixture](fixtures/executor/bulk.gloin) runs with the two-client test.
It rejects a 16 KiB task under a 2 KiB budget, then echoes 1,025 bytes using
one private array, checks guards and expiry, and observes EOF after half-close.
[The diagnostic API](../docs/diagnostics.md) documents the stage contracts.
E2E tests use `compile_source` so a failed stage cannot reach external execution.
The sixth E2E case executes a multiline call inside `if enabled` and returns 42.
Stage-isolated codegen tests check parser/module status before inspecting IR;
they continue to expose incomplete features rather than hiding errors.

## Checked program contract

All 13 checked-program tests pass. They verify every core scalar's semantic
identity and MLIR signature/storage type, aliases, signedness, unknown/deferred
type rejection in all annotation positions, `void` restrictions, declaration IDs,
call resolution, ownership after frontend/codegen destruction, duplicate and
unresolved declaration failures, target rejection, independent compiler runs,
return checking, and verified scalar operators. Compile-time assertions
prove that raw ASTs cannot call `CodeGen::generate` and clients cannot construct a
`CheckedProgram`. [The contract](../docs/checked-program.md) documents the limits.

Existing stage-isolated backend tests now use the explicit
`generate_unchecked_for_testing` entry; their feature assertions and failures are
preserved. All 31 E2E cases use executable-mode checked generation. The seventh executes an
`int` alias and nested shadowing, confirming the outer binding still returns 42.

## Installed and relocated package coverage

`scripts/check-package.sh` uses the same CTest selection for the installed
prefix and extracted archive. Alongside the library and core acceptance suites,
it includes all `PackedTest`, `EndianTest`, `ContinueTest`, and `BreakTest`
cases. Their CLI checks use `GLOIN_TEST_CLI` to exercise the packaged compiler,
including JIT and native O0/O2 execution, bounds/overflow traps and loop transfers.
The suites also contain in-process semantic and IR checks; those still use the
build's test executable and do not constitute installed-compiler coverage.
Existing per-test timeouts and serialization rules remain in effect.

## External execution

CMake discovers `mlir-opt` and `mlir-runner` in the selected LLVM installation's
tools directory. `GLOIN_MLIR_OPT` and `GLOIN_MLIR_RUNNER` cache paths permit explicit
overrides. Missing tools fail configuration when tests are enabled; runtime
launch failures are test errors. Tests-disabled builds do not discover these
programs or create the fixture executable.

Language execution tests call `run_external_module`, which clones the verified
high-level module and uses the production `lower_to_llvm` pipeline. The external
optimizer only parses/verifies the serialized LLVM-dialect IR; it no longer has
its own conversion pass list. The string-level `run_external_mlir` API accepts
already-lowered IR and remains available for controlled subprocess fixtures.

Each E2E invocation owns a unique temporary directory containing its input,
lowered IR, and separate stdout/stderr files for each child process. Files are
removed on success and failure. There is no shared `temp.mlir`, shell pipeline,
or process-wide working-directory change. LLVM's process API passes arguments
directly and kills a child exceeding its 10-second limit. The optimizer must
exit successfully before the runner starts. Both exit statuses are checked;
diagnostics include the failed tool, status, and captured stderr.

Only successful runner output containing exactly one signed i32 (surrounded by
optional whitespace) becomes a program result. Empty, trailing, multi-result,
and out-of-range output is rejected. Tool errors use `llvm::Expected` and cannot
be confused with a legitimate program return of `-1`.

The fixture executable exercises numeric stdout paired with failure status from
either tool, missing executables, malformed results, timeouts in both stages,
and concurrent calls returning different values. Its executable path contains a
space to exercise argument handling. Fixture timeouts are one second; the
parent test remains subject to CTest's 30-second limit.

## HTTP acceptance in Gloin

The HTTP and streaming suites now use a Gloin driver and bounded concurrent
Gloin HTTP/HTTPS peers. They preserve independent wire fixtures and verify
JIT, `-O0` and `-O2` clients, including 32 simultaneous exchanges:

```sh
cmake --build build --target gloin_http_tests
ctest --test-dir build -R '^Http(Client|Stream)Smoke\.' --output-on-failure
```

See [HTTP acceptance](http/README.md) for exact coverage and resource limits.
All repository-owned test drivers now run without Python.

## Remaining failures

| Tests | Follow-up |
| --- | --- |
| `AsyncTest.SpawnGeneration`, `SemaAsyncTest.AsyncTypes` | These legacy syntax-only fixtures use the former launch and deferred-handle spellings. Checked OS-worker coverage lives in `WorkerRuntimeTest`, `JitRunnerTest` and `CoreAcceptanceTest`. |
| `AsyncTest.DeferredFunctionGeneration` | SPEC-040: fixture uses obsolete `let` and an omitted return annotation; replace against the deferred-call contract when defined. |
| `CodeGenTest.GenerateSpawn` | SPEC-040, SPEC-041: restored lit assertion finds no spawn operation |

## Switch and match (SPEC-017a)

`SelectionTest` covers subject evaluation once, lazy arm evaluation, no
fallthrough, exact string bytes (including NUL), constant labels, enum coverage,
result bindings and scope, generic specialization, aggregates, pointer/slice
capabilities and integer widths. Programs run through checking, GloinIR/LLVM
output, JIT, and native `-O0`/`-O2`. Negative cases cover coverage, duplicates,
unreachable defaults, arm types, initialization, result access and malformed
syntax. The suite participates in `check-core`.

Lowering tests deliberately corrupt keys, domain size, yield type and subject
source types to verify GIR rejection, and check borrowed-string read effects. The Gloin formatter's selection golden
fixture covers nested match arms, `=>` token preservation and declaration alignment inside switch arms.
See [the language guide](../docs/switch-match.md) and
[runnable example](../examples/switch_match.gloin).

## Standard-result migration after 0.1.0

Four new std/numeric cases cover discarded results, unproven and inactive payload
access, removed wrapper types, input end versus empty/NUL text, alias codes,
rounded integer endpoints and ties, precision rejection before allocation, and
GloinIR/JIT/native `-O0`/`-O2` execution. Existing allocation injection now checks
canonical formatters, all integer aliases and legacy `to_string` as recoverable
results. The exact-widening case verifies a scalar i64 API and unchanged GIR
sign-extension lowering. Existing parser/formatting/rounding/native-ABI tests
retain their boundaries, lifetimes and independent oracles.

The [packed packet layer](../docs/packets.md) adds four networking cases covering
independent IPv4/UDP/TCP wire vectors, checksums across every split, a maximum-size
IPv4/UDP datagram, and the packaged example in JIT, native `-O0`, and native `-O2`.
They also test generic packed byte access, unaligned buffers, spare-bit copies,
short writes, constness, and invalid type arguments. Two packed compiler cases
verify raw-view IR and exact/short copies at native guard-page boundaries.

## Floating check chains

`tests/float_chains` adds 68 execution cases in each of native O0, native O2,
and JIT, plus 24 structural f32/f64 cases. The JIT driver uses 32 launches,
one group of 19 successes per width and 30 isolated traps. It covers straight-line arithmetic
trees, discarded and escaping results, barriers, signed zero, subnormal
underflow, separate rounding, and overflow that would otherwise be masked by
zero multiplication or cancellation. Structural checks verify external-input
freezing, including independent intervening arithmetic. The four
`GloinFloatChainSmoke` tests are part of `check-core`.

## Checked private-array batches

The eight `GloinFloatBatchSmoke` tests are part of `check-core`.
The 122-case JIT driver runs serially with a 240-second aggregate deadline
and a 10-second limit per child. It uses 64 compiler launches. Two groups
each run 30 successful cases at one width, delimiting outputs with `|` so
the driver can check every result byte for byte, including multiline output.
The 50 expected traps and 12 other successes run individually. Native O0
and O2 each retain all 122 separate child processes. GIR/operand-trap
matrices also run serially on macOS and Linux: hosted macOS exhausted a
10-second child compile deadline under four-worker contention. That child
deadline remains unchanged. All four floating JIT drivers run serially;
sanitizer builds allow 360 seconds per driver because instrumented startup is
paid for every child. The hosted macOS sanitizer run and a local Linux sanitizer
run both exceeded the former 90-second aggregate limits.
`tests/float_batches` contains 122 source execution cases per JIT/native O0/native O2
mode and 42 source structural cases. The mixed-IR driver checks 28 structural
cases and 22 executions at each native optimization level. It compares fatal
signals against a directly compiled trap control. All fixture construction and
expectations are written in Gloin; `tests/support/lower_ir.cpp` only adapts the
existing public lowering/native-emission APIs to a subprocess interface.

Coverage includes overlap dependencies, signed zero, underflow, separate
rounding, loop bounds/fallbacks, first and last failing lanes, masked overflow,
discarded failures, effect and escape barriers, poison/undef, non-finite inputs,
raw/volatile reads, width mismatches, missing initialization, stack restoration,
and incompatible native layouts. The anchored-product case prevents stale
finite proofs from erasing the mandatory check after expression combining.

`coverage.gloin` adds 42 structural and 42 execution cases at each of native
O0/O2. Exact predicate counts verify that the batch combiner handles multiple
uses and intervening private stores, while retaining independent checks and
refusing coverage through selects, conditional consumers, block boundaries,
and memory reloads. Cases include raw multiplication/subtraction, negation and
freeze, overflow followed by zero multiplication, discarded sinks, safe
consumers that cannot anchor another check, fast-math rejection, and external
or loaded poison/undef. Native failures must match the control trap signal.

The four `GloinFloatScheduleSmoke` tests run 62 semantic cases in each of JIT,
native O0 and native O2, plus 24 structural cases. JIT uses two groups of 19
successes, 24 isolated traps and 24 independent control processes. These
50 launches preserve the signal comparison for every trap. The tests cover the scheduling
hint's size/budget boundaries, overlapping views, overflow before clamps, signed
zero, underflow and separate rounding. All drivers and fixtures are Gloin.

Scheduling coverage also checks exact eight-iteration loops, refused seven/nine
iteration bounds, four-iteration loops without a hint, and overlapping views at
eight iterations. First and last overflowing lanes compare against the ordinary
checked-overflow control signal in JIT and native O0/O2.

## Private-array intervals (0.2.2 candidate)

`tests/float_arrays/main.gloin` checks 64 structural cases across f32/f64,
executing defined fixtures at native O0/O2. It covers clamped and growing loops,
late writes, initialization, overlapping views, NaN/infinity, poison/undef,
select conditions, signed zero, subnormals and retained overflow traps.
The Gloin driver uses the existing mixed-IR adapter; unsupported-layout and
undefined-input cases are structural only. Both suites belong to `check-core`.
