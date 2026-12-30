# Calling C from Gloin

The development compiler accepts synchronous imports of host C functions.
Compare each declaration with the library's header. Gloin checks the call
against the declaration. A linker cannot check that the compiled C function
actually has that signature. A mismatch can corrupt memory or crash the process.

```gloin
def extern "C" abs(value: i32) -> i32;

def main() -> i32 {
    return abs(-42);
}
```

Save this as `absolute.gloin`. Run `gloinc -o absolute absolute.gloin` and
`./absolute`. The process exits with 42. The native toolchain supplies libc.
`--check` and IR inspection need no library. `--emit-object` leaves references
for a later native link. The JIT currently rejects reachable imports.

## Declaration and ABI

Use `def [pub | priv] extern "C" name(parameter: Type, ...) -> ReturnType;`
at file scope. The parameter list has a fixed length, possibly zero. The
function has no body or generic parameters. Its identifier is the C symbol
before the platform's normal decoration. Declare a symbol once across the
import graph. Module visibility works as for ordinary functions. Keep the
import private to expose a checked Gloin wrapper instead. Entry and runtime
names (`main`, `malloc`, `free`, `gloin_*`, `_mlir_*`) are reserved.

| Gloin type | Host C type |
| --- | --- |
| `i32`, `u32`, `i64`, `u64` | `int32_t`, `uint32_t`, `int64_t`, `uint64_t` |
| `int`, `usize` | Aliases for `i32`, `u64` on the supported 64-bit hosts |
| `f32`, `f64` | `float`, `double`. A nonfinite return traps even when discarded. |
| `*T`, `*const T` | Nullable `T *` or `const T *` for native 8-, 16-, 32- or 64-bit integers |
| `void` | Return only |

Use a C shim for other representations. References, nested pointers, bool,
endian-qualified and custom-width integers, aggregates, enum values, strings,
slices, errors and results have no implicit mapping. Variadic calls, callbacks
and exporting Gloin definitions are outside this interface.

## Ownership and effects

An import may block and may mutate storage. It runs on the calling thread.
Spawnable functions cannot call C, including through another function.
Pass a buffer's length separately in the units required by the C API. Check
that the storage is initialized, aligned, live, and large enough for every
access. A null value is valid only where the C API permits it. Passing a
pointer neither pins storage nor transfers ownership automatically.

Follow the library's rules for retention and cleanup. For a handle returned
as a pointer, check for null before use, call the matching close function
exactly once and keep any borrowed storage alive until the last use. Use
`defer` for cleanup on normal returns. Traps do not unwind. Translate C
status codes into Gloin errors in the wrapper.
