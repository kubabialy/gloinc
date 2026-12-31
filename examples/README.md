# Language examples

The 0.3.0 development [packet header example](packet_headers.gloin) builds and
validates an unaligned IPv4/UDP datagram using packed structs and endian fields.
It needs no network access. See the [packet guide](../docs/packets.md).

These sources follow the current development compiler and standard library.
With a published compiler, use the examples bundled in that release or its tag.
`hashmap.gloin` requires the 0.2.1 compiler and standard library.

`http_stream.gloin` uses the 0.3.0 development `strings.byte` API for bounded
binary reads, replacing its local byte-access helper.

`core_counter.gloin` is a runnable core example, tested through the actual CLI.
After building, run `./build/gloinc --jit examples/core_counter.gloin`: it exits 42
without printing. It uses a helper call, mutation, a for-loop, and unless.
`./build/gloinc --jit examples/hello_world.gloin` prints `Hello World!` and exits 0.
The arena and module labs below also run in maintained tests. Every `.gloin`
file in this directory passes `gloinc --check`; some programs need input or
arguments to run successfully.

| Files | Intended subject | Current follow-up |
| --- | --- | --- |
| [c_ffi/main.gloin](c_ffi/main.gloin) | Open and close an opaque C handle inside a local Gloin package. | [Build the C library and link it](../docs/c-ffi.md#linking-a-local-package). |
| `hashmap.gloin` | Arena hash maps (0.2.1) | Word counts, writable lookup, iteration, removal, and checked allocation. See [hash maps](../docs/hashmaps.md). |
| `core_counter.gloin` | Scalar core execution | Verified by the CLI tests; broader runnable fixtures are in [core acceptance](../tests/fixtures/core/README.md). |
| `hello_world.gloin` | Standard output | Runnable with SPEC-022/SPEC-023. |
| `fixed_arrays.gloin` | Fixed arrays | Version 0.0.3: initializes, indexes, copies, updates, and sums a `[i32; 4]` array. See [the guide](../docs/fixed-arrays.md). |
| `generic_structs.gloin` | Generic structs, methods, and `zeroed` arrays | Version 0.0.4: returns 42 using static and instance methods, nested and multi-parameter generic structs, and a 100×100 zeroed array. See [generic structs](../docs/generics.md). |
| `generic_functions.gloin` | Generic functions | Version 0.0.4: explicit type arguments, recursive specialization, and generic struct values. See [generics](../docs/generics.md). |
| `generic_methods.gloin` | Methods with their own type arguments | Version 0.0.4: `Pair<A, B>.with_third<C>` and `Pairs.create<A, B>` build heterogeneous values. See [generics](../docs/generics.md). |
| `switch_match.gloin` | Switch statements and exhaustive match expressions | Added in 0.2.0: string and enum dispatch, result bindings and fallback handling. Prints `PONG` and exits zero. See [the guide](../docs/switch-match.md). |
| `enums.gloin` | Payloadless enums | Version 0.0.4: named variants, equality, value copies, struct fields, and arrays. See [enums](../docs/enums.md). |
| `slices.gloin` | Borrowed slices | Version 0.0.4: ranges, checked indexes, mutation, read-only views, and `u64` length. See [slices and vectors](../docs/slices-vectors.md). |
| `vector.gloin` | Arena vector | Automatic growth, push, nullable access, live-element slice views, and aligned reserved storage. See [slices and vectors](../docs/slices-vectors.md). |
| `fixed_vector.gloin` | Inline vector | Compile-time capacity, inline storage, checked full-capacity push, nullable access, and live-element slice views. See [slices and vectors](../docs/slices-vectors.md). |
| `strip_nuls.gloin` | Binary file processing | Direct byte reads into an array, an empty growable byte vector, and direct slice writes. See [direct byte I/O](../docs/io.md#direct-byte-io). |
| `custom_arena.gloin` | User-written bump arena | Raw aligned allocation, typed placement, exhaustion, reset, and release. See [raw memory](../docs/raw-memory.md). |
| `result_handling.gloin` | Built-in result and error | Checked success, explicit failure forwarding, and error message access. See [results](../docs/results.md). |
| `network_http.gloin` | Nonblocking local TCP and HTTP/1.1 | Connect, readiness, accept, partial writes, incremental bounded head parsing, and explicit `result<T>` handling. See [networking](../docs/networking.md). |
| `http_stream.gloin` | Concurrent streaming HTTP/HTTPS | 32 exchanges through `net.wait_many`, bounded binary downloads, independent progress, and cancellation. Requires a local peer; see [the guide](../docs/http-client.md#streaming-exchanges). |
| `http_client.gloin` | Bounded HTTP/HTTPS client | JSON POST, application headers, status/header inspection, and caller-owned response buffers. Requires a local listener; see [the guide](../docs/http-client.md). |
| `http_echo_server.gloin` | Local HTTP fixture server | One POST /echo on loopback port 8080, bounded request head/body, a JSON acknowledgement and a 30-second deadline. Restart for each client run; see [commands](../docs/http-client.md#run-the-example-locally). |
| `json.gloin` | Bounded JSON construction and reading | Nested request payload, escaped strings, exact `u64`, pull events, and explicit `result<T>` handling. Runs without external services; see [JSON](../docs/json.md). |
| `directory_walk.gloin` | Directory iteration | Opens a native directory cursor, copies each entry name into a resettable scratch arena, and closes the cursor. See [filesystem helpers](../docs/filesystem-process.md#directory-iteration). |
| `symlinks.gloin` | Symbolic links | Creates a new link, reads its target with an explicit bound, inspects metadata and unlinks it without touching the target. Uses built-in `result<T>`. Run with `TARGET NEW_LINK_PATH`; see [link semantics](../docs/filesystem-process.md#symbolic-links). |
| `temporary_workspace.gloin` | Temporary directories | Resolves an existing parent, creates a private unique directory, writes a file, then closes/unlinks/removes before freeing path storage. Run with `EXISTING_PARENT`; see [ownership and cleanup](../docs/filesystem-process.md#canonical-paths-and-temporary-directories). |
| `child_process.gloin` | Native child lifecycle | Explicit executable/arguments, literal shell characters, checked exit status and cleanup. See [child processes](../docs/child-processes.md). |
| `child_capture.gloin` | Child pipes and capture | Binary stdin, bounded stdout/stderr, deadline and checked exit status. See [child processes](../docs/child-processes.md). |
| `child_options.gloin` | Launch options and groups | Child cwd, supplied environment, bounded capture, group cleanup and a 2 MiB soft stack limit. See [child processes](../docs/child-processes.md). |
| `tls_server.gloin` | Server TLS | Reusable PEM configuration, loopback accept, nonblocking handshake, fixed PING/PONG exchange and graceful shutdown. See [run commands and limits](../docs/server-tls.md). |
| `pointer_offsets.gloin` | Nullable pointer offsets | Version 0.0.3: advances a `*i32` through a live fixed array. See [the rules](../docs/pointer-offsets.md). |
| `standard_library.gloin` | Input and i32 conversions | Counted lines, checked integer results, caller-owned arena strings, reset/reuse, and totals. |
| `strings_lab.gloin` | Byte strings and explicit retention | Runnable with SPEC-030a; allocation-free configuration parsing, checked access, search, independent copies, and 10,000 scratch-arena resets. See [costs and usage](../docs/strings.md). |
| `text_lab.gloin` | Traversal and bounded construction | Runnable with SPEC-030b; borrowed cursors, escaped report construction, transformations, shared builder state, scratch reuse, and an independent snapshot. See [costs and usage](../docs/text-construction.md). |
| `module_lab.gloin`, `modules/*.gloin` | Local modules | Runnable with SPEC-029; shared nominal types, exported constants, methods, linked particles, and arena reset/reuse. |
| `module_discovery.gloin`, `modules/calculator/*.gloin`, `packages/math/*.gloin` | Directory and package discovery | `./modules/calculator` and `#math` collect public declarations from their directories without an entry file. See [modules](../docs/modules.md). |
| `arena_lab.gloin` | Typed arena allocation | Runnable with SPEC-028; linked particles, native layout, methods, reset/reuse, independent arenas, and deferred free. |

Standard output and local/standard module dependencies are implemented. Package
imports remain deferred. See the maintained [defer example](../tests/fixtures/core/run/defer.gloin)
for function-exit cleanup examples.

Run the fixed-array example with Gloin 0.0.3:

```sh
./build/gloinc -o /tmp/gloin-fixed-arrays examples/fixed_arrays.gloin
/tmp/gloin-fixed-arrays # sum = 42
./build/gloinc --jit examples/fixed_arrays.gloin # sum = 42
```

Run the generic example with `./build/gloinc --jit
examples/generic_structs.gloin`; it exits with status 42.

Use the [root README](../README.md) for setup, the [maintained tests](../tests/README.md)
for observed results, and the [implementation checklist](https://github.com/kubabialy/gloinc/wiki/Implementation-Checklist) for the implementation plan.

### Numeric parsing and reports (SPEC-030c)

`numbers_lab.gloin` reads bounded decimal measurements from stdin, trims them,
checks parsing and explicit integer-to-float conversion, computes an incremental
mean, and prints fixed decimal output. Scratch bytes are reused by arena reset.

```sh
printf '1.25\n2.75\n3.5\n' | ./build/gloinc --jit examples/numbers_lab.gloin
# count=3
# mean=2.50
```

Empty input prints `count=0`. Invalid numbers return exit status 2; values outside
±1,000,000 return 3; more than a billion measurements return 4. Input failures
return 1; conversion/allocation failures return 5/6/7. See [the API guide](../docs/numbers.md).
This example runs in the required and installed/relocated test suites.

### Streams and files (SPEC-030d)

`strip_nuls.gloin` removes NUL bytes from a binary file and creates a new
destination. It exercises the current development tree's byte slice I/O and
collection methods without converting file contents to strings:

```sh
./build/gloinc --jit examples/strip_nuls.gloin -- input.bin output.bin
```

The destination must not already exist. On failure it may remain partial.

`io_copy.gloin` reads source/destination paths as two stdin lines and creates a
**new** destination. It copies binary 4096-byte chunks, resets scratch storage,
checks flush and close, and prints the byte count. Existing destinations are
preserved; failures can leave a partial newly-created file.

```sh
printf '/tmp/source.bin\n/tmp/new-copy.bin\n' | build/gloinc --jit examples/io_copy.gloin
printf ' hello\r\n# skip\n world \n' | build/gloinc --jit examples/io_filter.gloin
# HELLO
# WORLD
```

`io_filter.gloin` trims and uppercases nonempty/non-comment lines, with a 256-byte
input bound and independent stderr error output. Both examples use explicit
arena lifetimes and borrowed standard streams. See [all API costs and errors](../docs/io.md).
Maintained tests execute both examples with installed and relocated compilers.

### Command-line context (SPEC-030e)

`file_tool.gloin` copies a regular source file to an exclusively-created new
output. It composes explicit argument parsing, bounded cwd/path joining, metadata,
stream I/O, arena reuse, checked close, and numeric formatting.

```sh
build/gloinc --jit examples/file_tool.gloin -- --copy 'source file.bin' 'new copy.bin'
GLOIN_COPY_LABEL=saved build/gloinc --jit examples/file_tool.gloin -- --copy source.bin copy.bin
build/gloinc --jit examples/file_tool.gloin -- --help
```

A missing label uses `copied`; an empty label omits it. Paths are relative to the
caller's cwd unless absolute. Unknown options are rejected before mutation;
existing destinations are preserved, while failed copies may leave partial new
files. The source must be regular (symlinks are rejected in this example). Cwd is
bounded to 4096 bytes and joined paths to 65536. Installed/relocated tests run the
tool from another directory. See [filesystem and process contracts](../docs/filesystem-process.md).

## Streaming geometry and statistics

```sh
printf '3,4\n0,0\n6,8\n' | ./build/gloinc --jit examples/math_lab.gloin
```

`math_lab.gloin` composes `@math` radius/bearing calculations and Welford statistics
with bounded input, checked parsing/conversion, scratch reuse, formatting, and
explicit output error handling. It prints count 3, min 0, max 10, mean 5,
population standard deviation 4.082, and final bearing 0.927 radians. Invalid or
empty input returns 2; output failures return 3. The [math guide](../docs/math.md)
documents bounds, ownership, cost, error rules, and numerical tolerances.

## Seeded simulation with monotonic timing

```sh
./build/gloinc --jit examples/simulation_lab.gloin -- 42 1000
```

`simulation_lab.gloin` uses `@random` for two point coordinates and a die roll
per sample, `@math` for the error against pi, and `@time` for loop elapsed time.
Seed 42 and 1,000 samples yield 768 points inside the unit circle, dice sum 3,525,
and pi estimate 3.072000. Elapsed nanoseconds vary with the host. The loop has
constant memory use and performs no allocation; formatting uses an explicit
scratch arena. Defaults are seed 42 and 10,000 samples, with a maximum of one
million. Invalid arguments or clock errors return 2, and output failures return 3.
See [contracts and reproducible fixtures](../docs/time-random.md).

## Integrated library programs (SPEC-030h)

```sh
./build/gloinc --jit examples/config_reader.gloin -- examples/data/simulation.conf
./build/gloinc --jit examples/statistics_tool.gloin -- examples/data/measurements.txt /tmp/new-statistics-report.txt 1,2
```

`config_reader.gloin` validates required keys, borrows per-line slices, and copies
its retained label into an explicit owner. `statistics_tool.gloin` computes
count/min/max/mean for 1–16 selected columns in one pass with bounded memory.
It accepts a documented unquoted format and creates a new report only after
validating the input. Both export functions for module composition;
`simulation_lab.simulate` can consume the loaded seed/sample count.

See [formats, bounds, costs, failures, and resource verification](../docs/integrated-examples.md).

`ip_http_server.gloin` serves concurrent HTTP/HTTPS over Gloin's independent
IPv4/IPv6 TCP stack using a configured Linux TUN or macOS utun device.
Use `DEVICE [--ipv6] [CERT.pem KEY.pem]`; IPv6 serves `[fd00::2]:8080`. It supports
bounded binary echo, keep-alive/pipelining, large responses, deadlines and
connection reuse without per-request allocation. Device setup is external;
see [TCP/IP servers](../docs/tcpip-server.md) and the isolated Linux acceptance
harness in `tests/tcpip/interop.py`.
