# SPEC-040 · Tasks and completion

**Implemented on the 0.4.0 feature branch.** A free function declared
`def spawnable` can run synchronously. The compiler checks its signature and
follows calls through concrete generic helpers. A helper can borrow a local
for the duration of its call. Stored borrows, pointer arithmetic, deferred
captures and unaudited native operations are rejected on worker paths.

With `import "@threads";`, the named `calculate` example below runs in JIT
and native builds. A successful spawn creates a joinable OS thread. The verifier follows both launch outcomes through
branches and loops. Every returning success path must transfer the handle once
and join it once. A worker returning `result<u32>` gives the caller one
`result<u32>` at join. Local fixed arrays can transfer and join handles at constant indices or in
counted loops. A deferred function can suspend at multiple TCP reads and
writes, including in branches and loops. Each task has at most one pending
operation at a time.
[Roadmap](roadmap-0.4.0.md#milestone-1--freeze-the-concurrency-contract-spec-040)

## Who runs a call?

| Expression | Creation and first instruction | Observation |
| --- | --- | --- |
| `f(x)` | Evaluate arguments and call on the current thread. | Return to the caller. |
| `defer cleanup(x)` | Capture arguments now. Run cleanup in reverse registration order on function exit, including cooperative task cancellation. | Cleanup finishes on the exiting thread. |
| `spawn f(x)` | Copy arguments once in source order, reserve a worker slot and start one OS thread. The worker can finish before launch returns. | The caller consumes its worker handle at join. |
| `schedule(exec, f(x))` | Copy arguments into an executor-owned frame and enqueue it. The body first runs when the owner drives the executor. | The driver consumes its task handle after driving the executor to completion. |
| `suspend net.read(connection, deadline)` | Inside a deferred body, attempt a nonblocking read. On would-block, retain the continuation and register for readiness. | Resume the same frame on the same executor thread with one checked outcome. |
| `suspend net.read(connection, buffer, deadline)` | Read into a nonempty range of a private mutable byte array kept in the frame. | Resume with `result<net.ReadOutcome>` containing a count and state, or an error. |
| `suspend net.write(connection, bytes, deadline)` | Send a range from task-owned storage. Suspend on backpressure. | Resume with `result<net.WriteOutcome>` after one successful send, an empty write or a failure. |

Use `def spawnable` for worker entry points and `def deferred` for cooperative
entry points. A spawnable function may also be called synchronously. A deferred
entry requires explicit scheduling. A successful schedule returns a checked
`task.Deferred<U>` handle tied to that executor. Worker and deferred handles
are distinct even when their declared return type U matches. Both launches name a free function
with a resolved signature. Gloin checks the executor identity and follows each
handle to its consuming collection. `schedule` is contextual, so an existing
function named `schedule` keeps its meaning. Worker collection uses
`worker.join()` and deferred collection uses `exec.drive_and_join(task)`.

To migrate deferred I/O, replace the `await` prefix with `suspend` on reads and
writes. Keep `schedule(exec, f(x))` and `exec.drive_and_join(task)` unchanged.
Use `suspend` only for these two I/O operations. It yields control to the
executor until the operation has an outcome.

## The spawnable guarantee

Check the declaration even when every caller is synchronous. `work(i)` runs
on the caller's thread and consumes no worker slot. Only `spawn work(i)`
starts a thread, and the target must be declared `spawnable`. Two invocations
can run concurrently without racing through their arguments or ambient state.
A worker may still trap, block its own progress or run indefinitely.

Check the instantiated call graph transitively, including recursive call
groups. A worker may mutate its locals and pass a local reference to a helper
whose checked effects keep that reference within the invocation. Reject any
path to mutable global state, escaping references or unaudited native code.
Report the offending chain, for example `work → sample → global counter`.

Each program invocation has a finite worker-slot limit, exposed to the caller
by `threads.worker_capacity()`. The native/JIT default is four. An
embedding may pass a smaller limit, including zero, as the final
`JitRunner::run` argument. `threads.worker_capacity() -> u32` reports that
invocation limit, including slots currently in use. Independent
JIT invocations have separate budgets. A completed worker keeps its slot until
collection. A full invocation fails launch with `status.WOULD_BLOCK`. Record
allocation and OS thread creation failures unwind every reservation before
returning their checked error. A failed launch never enters the body.
The pthread runtime keeps the record, captured argument bytes and completion
storage alive through join. The OS supplies the thread stack. An unexpected
`pthread_join` failure traps because the runtime cannot prove it is safe to
release the frame or unload its JIT code.

Transfer scalars, payloadless enums, fixed arrays and recursively transfer-safe
ordinary and packed structs by value. Void is a valid return. Copy same-type
aggregates with their full stored representation, including padding, endian
fields and spare packed bits. Completion may also carry a checked result of a
transfer-safe payload or void. An error carries its static message and both
integer codes. Publish captured bytes before worker entry. Publish completion
before join permits the caller to read its payload. A worker never holds a
pointer into its caller's argument or result storage.

| Worker code | Proposed eligibility |
| --- | --- |
| Arithmetic, checked conversions and value-only Gloin helpers | Check instantiated callees transitively, including all branches. Local scalar mutation is permitted. |
| Mutable globals, slices, strings as data, pointers/references, arenas, sockets and collections containing borrowed storage | Reject at transfer boundaries and reject ambient access in the call graph. A const view and a writable alias can address the same byte. |
| Local seeded RNG | Admit only after auditing the private primitive as operating solely on worker-local state. Passing an RNG by value transfers its state. |
| Host clock, process arguments, allocator overrides, I/O, FFI and unaudited runtime calls | Initially reject on workers. Host callback bindings and their data can be thread-local. Copying a descriptor would leave the callback lifetime unresolved. |

Two disjoint-looking packed bit slices can still update the same backing byte.
Passing either slice to a worker fails the transfer check, even through a field
of a copied struct. Taking a value snapshot into a packed *record* before launch
gives the worker independent storage. [Packed storage](packed-storage.md)

## Launch and join

Import `@threads`. A worker with successful payload `T` has handle type
`threads.Thread<T>`. Launch returns `result<threads.Thread<T>>`. Success
creates one obligation to collect the thread. Failure creates none.

| Declared return of the worker | Handle | Result of `join()` |
| --- | --- | --- |
| `i32` or `result<i32>` | `threads.Thread<i32>` | `result<i32>` |
| `void` or `result<void>` | `threads.Thread<void>` | `result<void>` |

**One result at join.** A plain return becomes a successful result. For a
fallible body, successful collection delivers its result directly, preserving
the original error message, code and OS code. A runtime collection failure
uses the same failure arm. Error codes alone cannot establish the origin of a
failure. Launch failure remains separately observable at `spawn`. [Checked results](results.md)

Any join that returns to its caller has consumed the handle, including when the
worker returned an error. The runtime can report a recoverable collection error
only after establishing termination and safe reclamation. If it cannot establish
termination, it must retain the resources and JIT code while resolving it or
trap on an unrecoverable invariant. Arithmetic and bounds traps in workers
retain their process-level semantics.

### Four launches, then four joins

```gloin
import "@threads";

def spawnable work(i: i32) -> i32 {
    return i * i;
}

def main() -> i32 {
    def mut workers: [threads.Thread<i32>; 4] = zeroed;
    def mut count: i32 = 0;

    for def mut i: i32 = 0; i < 4; i = i + 1 {
        def started: result<threads.Thread<i32>> = spawn work(i);
        if started.erroneous { break; }
        workers[i] = started.value;
        count = count + 1;
    }

    def mut total: i32 = 0;
    def mut failed: bool = false;
    for def mut i: i32 = 0; i < count; i = i + 1 {
        def answer: result<i32> = workers[i].join();
        if answer.erroneous {
            failed = true;
            continue;
        }
        total = total + answer.value;
    }

    if count != 4 || failed { return 1; }
    if total != 14 { return 2; }
    return 0;
}
```

If the third launch fails, `count` is two. The second loop still collects slots
0 and 1. If slot 1 finishes before slot 0, it stays joinable until collected.
On a join error, `continue` advances to the next slot. There is one checked
result per launch and one per join.

For a fallible body, the launch and collection syntax stays the same.
Calling `divide(84, 0)` synchronously and collecting that call from a worker
both deliver `error("zero denominator", 37, 9)` when the worker is collected
successfully.

```gloin
def spawnable divide(n: u32, d: u32) -> result<u32> {
    if d == 0 { return error("zero denominator", 37, 9); }
    return n / d;
}

def calculate(n: u32, d: u32) -> result<u32> {
    def started: result<threads.Thread<u32>> = spawn divide(n, d);
    if started.erroneous { return started.error; }
    def job: threads.Thread<u32> = started.value;
    def answer: result<u32> = job.join();
    if answer.erroneous { return answer.error; }
    return answer.value;
}
```

## Verifying thread ownership

Track ownership specifically for thread handles. Each
successful launch creates one obligation. Its owner is initially the launch
result, then a named local or one element of a local fixed array. The spawning
thread is the sole collector. A worker's stack, captured arguments and return
slot stay live independently of the caller's stack. Finishing the body never
discharges the obligation. Ordinary Gloin values keep their existing copy rules.

| Operation | Required state | Effect |
| --- | --- | --- |
| Initialize a handle array with `zeroed` | Fresh local storage | Every slot is empty. No native worker or task record is created. |
| `workers[i] = started.value` | Successful unextracted result and proven empty slot | Transfer the obligation and consume the source. Initialization of a named local from `started.value` follows the same rule. |
| `workers[i].join()` | Slot proven live | Collect once. The slot becomes empty on every returning edge. The join result has its own handling obligation. |
| Leave scope | Every owner leaving scope is empty or consumed | Release local storage. There is no implicit join or detach. |

**A slot can own a worker, but reading it cannot make a copy.** Reject both
`def twin: threads.Thread<i32> = workers[0];` and `workers[1] = workers[0];`.
The only assignment that installs a handle in v1 consumes a fresh launch
success. An indexed join acts directly on its slot.

Reject whole-array copies, repeated initialization from a live handle,
address-taking, slices over handle storage, user aggregates containing
handles, passing or returning handles by value, and deferred captures.
Generic copies and raw placement or view constructors must enforce these
rules after substitution. The launch result is itself noncopyable. Every
successful arm must transfer its payload before the result goes out of scope.

### Static proof for two loops

1. Track each owner by binding or array position in the control-flow graph.
   A successful spawn introduces a fresh identity. Each transfer changes its
   owner once. Asynchronous worker completion leaves the ownership fact intact.
2. At the launch loop head, `count == i` and exactly `[0, count)` is live.
   The store at `i` and increment extend that range by one. A failed spawn
   breaks with the previous range intact. In the drain loop, exactly
   `[i, count)` is live at the head. Join consumes its first element before
   either result branch. Both paths reach the loop increment with identical
   ownership. At loop exit, the live range is empty.
3. Support constant slots and counted ranges first. Check both arms of
   conditionals, loop back edges, `break`, `continue` and every normal return.
   Invalidate index facts across mutation and possible alias writes. If a slot
   cannot be proved empty for a transfer or live for a join on every incoming
   path, reject the operation and identify the binding or range. This limits
   arbitrary runtime-index shuffling in v1. No lifetime annotations are needed.
4. Record transfers and consuming uses in CheckedProgram. Represent launch,
   transfer into a slot and consuming join explicitly in GloinIR. Verify the
   same ownership invariants across its control-flow edges, including the
   range proof for indexed operations. Reject duplicated or lost obligations
   and ordinary copies of handle storage before LLVM lowering. Preserve normal
   index bounds checks until proved redundant. The runtime controls thread
   termination, synchronization and resource reclamation.

The verifier follows the counted loops at compile time. It tracks integer loads
and increments from private locals, keeping a separate set of occupied slots on
each reachable path. A store through a known local alias updates the counter. Passing its address
to another function makes its value unknown for this proof. A computed index requires a known in-bounds value on each path.
When the verifier reaches its analysis budget it issues a diagnostic. The
executable retains its loops and uses one pointer-sized stack slot per element.

### Ownership acceptance cases

| Case | Expected outcome |
| --- | --- |
| Use `started.value` twice, overwrite a live slot or join twice | Reject at the second use. Point to the first transfer or join. |
| Return on a later launch failure or the first join error with workers outstanding | Reject the edge which leaves the live prefix or suffix. |
| Substitute an arbitrary input index for the drain index | Reject when the live-slot proof is missing. |
| Join slot 0, launch again into slot 0, then join it | Accept. The second launch has a fresh identity. |
| Reach a join after only one branch has consumed that slot | Reject. Identify the path on which the slot was consumed. |
| Worker returns `error("bad input", 37, 9)` | One checked join delivers that exact message and both codes. Inject a runtime collection failure separately and check that it also consumes once. |
| Partial launches, arbitrary completion order and injected join failures | In JIT and native O0/O2, verify one reap per successful launch and full capacity reuse. |
| Hand-built IR duplicates a handle, fabricates an occupied slot or bypasses transfer with an aggregate copy | Reject before lowering. |

## Executor frames and bounded I/O

The first SPEC-042 increment implements the internal executor in
[`executor_runtime.h`](../src/executor_runtime.h). Its owner sets the frame
count and aligned byte budget at construction. Scheduling initializes the
frame and queues its entry point. One call to `drive_one` dispatches the oldest ready
continuation. A step that suspends returns its next entry point to the executor.
Its frame, including live locals, stays in place. A matching wake queues it at
the tail. A completed frame retains its slot and bytes until collection copies
the result and releases the slot and its byte charge.

The runtime preallocates slot and FIFO metadata proportional to the frame
count. It rounds each frame up to `alignof(std::max_align_t)`, with one
alignment unit for an empty frame. Collection leaves the storage in its
slot for reuse. Admission looks for a free slot with the same aligned
size, even when the new task has a different layout. An exact match
leaves the remaining byte budget available for other live tasks.
With just one slot there is no competing task, so the executor can
reuse its largest block for every smaller frame as well.
On a miss the executor prefers a slot without storage. It releases
idle blocks as needed before allocating, so live and cached storage
together never exceed the configured frame bytes. Closing the executor
frees all retained blocks.

This increment supports trivially copyable frames up to that alignment. The
result occupies a compiler-sized slot within the frame. Dispatch and wake take constant time
apart from the task's own work. Each turn supplies a wake key scoped to the
executor, slot generation and operation. Only the owner may deliver it, after
the step has returned. A duplicate or late notification cannot queue the task
again. Keys expire at executor destruction.

The [runtime test](../tests/runtime/executor_test.cpp) schedules a reader and a
marker. A nonblocking socket read would block, the marker finishes, and only
then does the peer send a byte. All three dispatches record the driver thread
identity. The [Gloin driver and task bodies](../tests/fixtures/executor/driver.gloin)
exercise the same ordering through checked source. A native embedder lends the
driver an executor and a connection key for one owned stream. Gloin schedules
both tasks, collects the marker, then collects the reader. The peer releases
one byte only after the marker is collected. Withholding the byte exercises
expiry and propagates the read error through the same single-result join.

With a tests-enabled `build` directory, run the driver regression from the repository root with
`ctest --test-dir build -R '^DeferredExecutionTest\.GloinDrivesReaderAndMarkerOnOneThread$' --output-on-failure`.
It runs the same source in JIT, native `-O0` and native `-O2`.

The [native bridge](../src/deferred_abi.h) makes each transferred descriptor
nonblocking. A connection has one reader slot and one writer slot. The driver
tracks readiness independently in each direction. A second
operation in a busy direction fails with `IN_PROGRESS`. Closing the connection
wakes both slots. Cancellation retires just the cancelled task's operation.

The bridge reserves a 40-byte request and a 296-byte reply plus bookkeeping per configured
slot on the supported 64-bit targets. The separate frame-byte budget covers
the aligned header, arguments, spills and completion storage. Before allocating,
the executor checks the byte ranges, remaining budget and slot availability.
Reuse clears the new frame's entire aligned range without allocating. A miss
needs one zeroed allocation. Scheduling copies the record pointer and
captured arguments directly into the frame. Padding, saved locals and
result storage start at zero. A capacity failure returns `WOULD_BLOCK`
without allocating. An allocation failure returns `NO_MEMORY` and may
leave fewer cached blocks. Both leave live tasks, the ready queue and
charged bytes unchanged.

The native adapter can identify a range of saved storage by byte offset and
length. The driver validates both against the exact saved size before touching
the socket. Padding and completion storage are outside the range.

Each `suspend net.read(key, deadline)` requests one read. A task may read another
connection next, revisit a read in a loop, or skip a read in a branch. Even an
immediate reply queues the continuation at the FIFO tail so other ready tasks
get a turn. Each read gets a fresh chunk. Reuse an absolute deadline to share
one time budget across several reads.

```gloin
def deferred combined_size(a: net.ConnectionKey, b: net.ConnectionKey, until: time.Deadline) -> result<u64> {
    def first: result<net.ReadChunk> = suspend net.read(a, until);
    if first.erroneous { return first.error; }

    def second: result<net.ReadChunk> = suspend net.read(b, until);
    if second.erroneous { return second.error; }

    return first.value.count + second.value.count;
}
```

The frame keeps the first result until the task can use it after the second
read. On these targets that result takes 296 bytes. Keeping only an extracted
`net.ReadChunk` takes 264 bytes. Saving only a byte count needs a `u64`.
The executor charges the full aligned frame on admission, including storage
for values live across any suspension. A value live across multiple operations
occupies one field. With two or more suspension points the frame also stores
a 32-bit resume index. A loop with a single site needs no index.

Immutable transfer-safe arguments live in the captured argument record.
Live native scalars and private, transfer-safe locals, including mutable
counters, follow the same checks in straight-line code, branches and loops.
The compiler rejects escaping local addresses and borrowed values that stay
live across a suspension point.
The driver checks admission and transfers each successful handle exactly once.
`drive_and_join` consumes it on the scheduling executor.

### Reading into a private byte array

The two-argument form keeps the 256-byte `net.ReadChunk` contract. For larger
transfers use `suspend net.read(key, data[start..end], until)` with a mutable
local `[u8; N]`. Use `data[..]` for the whole array. The compiler checks the
slice bounds and keeps the array in the task frame. Pass the slice expression
directly. A stored slice, a borrowed argument or a read-only array cannot serve
as the destination.

On success, `state` is `status.OK` with a positive count or `status.END` with
count zero at EOF. The executor handles would-block internally. An empty
destination fails with `status.INVALID`. A short read only overwrites the
first `count` bytes of the requested range. All other bytes retain their
previous values, including the unread tail. Check the count before using them.

This example echoes one read. It reuses the same 16 KiB array for every
partial write and shares a single absolute deadline across all operations.

```gloin
def deferred echo_once(key: net.ConnectionKey, until: time.Deadline) -> result<u64> {
    def mut data: [u8; 16384]         = zeroed;
    def part: result<net.ReadOutcome> = suspend net.read(key, data[..], until);

    if part.erroneous { return part.error; }

    def mut offset: u64 = 0;

    while offset < part.value.count {
        def sent: result<net.WriteOutcome> = suspend net.write(key, data[offset..part.value.count], until);
        if sent.erroneous { return sent.error; }

        offset = offset + sent.value.count;
    }

    return offset;
}
```

Budget for the entire array, live values and completion storage when opening
the executor. Even a single use of a subrange can require the whole backing
array to survive. An array shared by several read and write sites is charged
once per task. If the aligned frame does not fit, `schedule` returns
`status.WOULD_BLOCK` before the body runs.

### Writing from a deferred function

Inside `def deferred`, use `suspend net.write(key, bytes, deadline)`. The operands,
in order, are a `net.ConnectionKey`, a `[const u8]` slice and an absolute
`time.Deadline`. A mutable byte slice can supply the read-only view. Use
`data[..]` for a whole array. The compiler checks the standard `@net` module
and requires the same result handling as an ordinary fallible call.

For a slice of a private local byte array, the driver can send the entire
range directly from the frame. This includes a subrange of the destination of
a previous read. The compiler keeps the array alive even if the write is its
last use. Existing callers sending from large private arrays may need to
increase the executor's frame budget. A single write can now exceed 256 bytes.

For sources the compiler cannot identify as a private array, including a
field of an owned `ReadChunk`, the task still snapshots up to 256 bytes into
one shared frame buffer before suspension. Only tasks with such writes reserve
that buffer. In both cases the driver retries the same range on writable
readiness until the socket accepts bytes or the operation fails.
An immediate outcome still queues the continuation at the FIFO tail.
On success `would_block` is false. An empty write returns zero. A nonempty
write returns a positive count that can be shorter than the requested range.

This example sends a fixed record with a single time budget. Each iteration
creates a fresh slice of the unsent suffix. Holding the slice across a suspension
point would fail the lifetime check.

```gloin
def deferred send_frame(key: net.ConnectionKey, data: [u8; 512], until: time.Deadline) -> result<u64> {
    def mut offset: u64 = 0;

    while offset < 512 {
        def sent: result<net.WriteOutcome> = suspend net.write(key, data[offset..], until);
        if sent.erroneous { return sent.error; }

        offset = offset + sent.value.count;
    }

    return offset;
}
```

Expiry before a send returns `status.TIMED_OUT` without attempting that send.
Cancellation and later failures cannot recall bytes the socket already
accepted. Protocols that need recovery must account for prior progress.

### Opening and closing an executor from Gloin

Initialize a local with `task.Executor.closed()`, then call
`owner.open(frames, frame_bytes, sockets)` and check its `result<void>`. Frames
and frame bytes must be positive. A zero socket limit admits computation-only
tasks. Opening allocates metadata proportional to the frame and socket limits.
Keep the owner in that local until a successful `owner.close()`. A driver
receives `&const task.Executor`. Copies of an open owner fail the runtime
identity check, and only one Gloin-owned executor may be active on a thread.

Use `listener.accept_on(exec)` on a listening IPv4 TCP socket. On success
the executor owns the new connection and the caller receives a
`net.ConnectionKey`. `WOULD_BLOCK` means the accept queue was empty or all
connection slots were occupied. A full table leaves queued clients available
for a later accept after a connection closes. Each key permits one pending read
and one pending write from separate tasks. At most `min(frames, 2 * sockets)`
operations can wait. A short read and EOF are successful read outcomes.

The [native queue](../src/deferred_readiness.cpp) uses kqueue on macOS and
epoll on Linux. The first operation that would block opens one queue descriptor
for the executor. A blocked direction stays registered until completion,
expiry, cancellation or close. kqueue uses separate read and write filters.
epoll combines the active directions in a single socket mask. The driver
checks the connection generation before retrying I/O and checks the task and
operation generations before queuing the continuation. A short read may still
deliver buffered data after the peer has shut down its write side.

The driver checks readiness after each turn with pending I/O and handles up
to 64 native events per check. Level-triggered readiness preserves work beyond
the current batch. A preallocated min-heap holds one pointer per pending
operation. Its root supplies the earliest absolute deadline in constant time.
Heap insertion and removal take logarithmic time in the number of pending
operations. The ordinary readiness check skips unused socket slots. When no
task can run, the executor waits until an event or the earliest deadline,
rounding the timeout up to milliseconds and rechecking the clock on return.

Collect each handle, then check `key.close(exec)` for each connection and
`owner.close()` for the executor. Closing a connection wakes pending operations
with `CLOSED` and retires the key. Closing the executor with any admitted tasks or open
connections also returns `IN_PROGRESS`. The caller can drain and
retry. Reusing a socket slot issues a fresh key.

The [two-connection driver](../tests/fixtures/executor/two_connections.gloin)
opens the listener, both clients and executor from Gloin. A queued marker lets
it confirm that both reads are pending. It sends B, joins B, and only then
sends A. For fragmented input, the reader echoes the first byte before the
client sends the next. The fixture also cancels a task at its second read and
interleaves two instances of one function that take different branches before
a loop. The
[write cases](../tests/fixtures/executor/writes.gloin) echo a read and send a
257-byte payload across multiple writes. The [bulk fixture](../tests/fixtures/executor/bulk.gloin)
checks admission, subranges, EOF and reuse of a single frame buffer.
Run it with `gloinc --jit tests/fixtures/executor/two_connections.gloin`.

`exec.cancel(handle)` requests cancellation on the scheduling executor. The owner
still collects the handle exactly once. Repeating the request is harmless.
Cancellation before terminal completion yields one `result<T>` with
`status.CANCELLED`, including for a task returning plain `T`. A terminal task
keeps its original outcome.

### Function cleanup inside a deferred task

Use the ordinary `defer` statement. Each reached call captures its arguments
immediately. A pending read or write keeps the registrations in the frame.
After the return value or error is evaluated, or when the driver delivers
cancellation, the owner runs the registered calls once in reverse order
before publishing the result. Cancellation before entry runs no cleanup.
Fatal traps retain the ordinary no-unwind behavior.

```gloin
def deferred receive(key: net.ConnectionKey, until: time.Deadline) -> result<u64> {
    defer std.print("finished\n");
    def r: result<net.ReadChunk> = suspend net.read(key, until);
    if r.erroneous { return r.error; }

    return r.value.count;
}
```

The target must be a synchronous function or static method. Its return type
cannot be `result<T>`. Capture copied values or string literals. Borrowed method
receivers, references, slices, nonliteral strings and records carrying borrows
are rejected. Neither argument evaluation nor cleanup may suspend.
For each site outside a loop the executor reserves one record in the frame
at admission. A site in a loop registers a separate copy on every visit.
`continue` and `break` leave those copies pending until function exit.
Each loop record uses the same executor byte budget and can require a heap
allocation. It is released immediately before its cleanup call. A single-slot
executor can use spare space at the end of a larger retained frame.

If a loop registration exceeds capacity, the task stops with
`status.WOULD_BLOCK`. Allocation failure yields `status.NO_MEMORY`. The failed
registration is never linked. All earlier registrations still run, and the
owner collects the error through `drive_and_join`, including for a task
declared to return plain `T`.

### Remaining executor contract

A separately configurable registration limit remains planned.

The executor has one owner thread. At construction the caller supplies hard
limits for live frames, total aligned frame bytes, sockets and registrations.
Reserve space for a ready queue entry and terminal result for every admitted
frame. Exceeding capacity is a checked failure before publishing work. V1
allows one pending operation per task. Completed, uncollected frames still
count. Opening binds the executor to one local on its owner thread. Recursive driving is rejected.

`schedule` takes a direct deferred call. Ordinary value arguments follow the
worker transfer rules. An executor-issued connection key is a special additional
argument whose executor identity and slot generation must match. The executor
opens or accepts and owns the native socket. A key grants operations on that
socket only on its owner thread. Existing freely copied `net.Socket` values
cannot be adopted safely. Reject a second simultaneous read or a second
simultaneous write with `status.IN_PROGRESS` before transferring any bytes.

The two-argument read returns `result<net.ReadChunk>`. This value contains a
count and a fixed array of 256 initialized bytes. A positive count is one read,
possibly short. Zero means EOF. Bytes beyond the count are zero. The executor
retains the frame and buffer until the registration ends. The caller may keep
the returned value after collecting the task. A borrowed result could avoid a
copy of up to 256 payload bytes but would pin its slot and require a separate
release protocol. The fixed value bounds both retention and copying.

```gloin
// The connection key and deadline belong to this executor's domain.
def deferred first_byte(c: net.ConnectionKey, deadline: time.Deadline) -> result<u8> {
    def read: result<net.ReadChunk> = suspend net.read(c, deadline);
    if read.erroneous { return read.error; }
    if read.value.count == 0 { return error("EOF before first byte"); }
    return read.value.bytes[0];
}

def deferred marker() -> u32 { return 7; }
```

The driver schedules A (`first_byte`) and B (`marker`) into a two-slot executor.
Neither body runs during scheduling. The owner's `exec.drive_and_join(b)` drives
the shared ready queue. A tries one read, sees would-block, saves its continuation
and relinquishes the thread. B runs and yields 7 to the driver. The test peer
then sends one byte. `exec.drive_and_join(a)` waits for readiness, resumes A,
collects the byte and releases its frame. Collection returns one result.
The embedder owns socket shutdown in this example. In the Gloin-owned
example the driver closes the socket and shuts down the empty executor.
If scheduling A fails, close the socket and shut down. If B
fails to schedule, cancel and collect A first. If B's collection fails, A still
needs collection. If A's read fails, its collection releases the frame with the
error. No branch frees the JIT module, socket table or executor under live work.

Dispatch FIFO, at most one ready continuation per turn, then inspect I/O with
a zero timeout while any task remains runnable. Block in the poller only when
the ready queue is empty, bounded by the earliest outstanding deadline.
Readiness is permission to retry. Another would-block retains the original
deadline. A computation that never yields can occupy the executor indefinitely.

| State or event | Owner action and completion |
| --- | --- |
| Queued → running | Owner dispatches once. Ordinary task return records a terminal outcome. |
| Running → pending | Register the frame, socket generation and operation generation before polling. A registration-capacity failure is delivered at the suspension point. |
| Pending → ready | Validate both generations before queuing one continuation. Ignore stale and duplicate notifications. |
| Competing events | Serialize on the owner thread. At each attempt, process accepted cancellation, socket close and observed expiry, in that order, before retrying I/O. A published terminal outcome wins over all later events. |
| Cancel or close | Owner cancellation invalidates the pending operation and resumes cleanup with a cancellation outcome. Closing the socket invalidates its key and wakes pending reads and writes with `status.CLOSED`. No asynchronous interruption of running code. |
| Cleanup | Run registered function defers once in reverse order on normal return, error return or cooperative cancellation. Defers cannot suspend. Retire the registration before releasing the frame or reusing the socket slot. |
| Collection and shutdown | Collection consumes a terminal outcome once. Shutdown requires all tasks collected and sockets closed. The owner can cancel pending tasks then drive and collect them. OS workers have no cancellation, detachment or bounded join time in v1. |

Only copied transfer-safe values and executor-owned operation state may be live
across suspension. A reference, raw pointer, slice, arena owner, captured defer
argument or transitive alias into caller storage cannot remain live across
a suspension point. For example, resetting an arena while A is pending cannot
invalidate its read buffer because the frame owns that buffer. A caller-provided
arena slice in the same example must fail checking.

## Cost and acceptance

| Operation | Resource and progress bound |
| --- | --- |
| Worker launch | Copy argument representation bytes, reserve one task record, aligned result storage, one native thread and its host stack. Report stack reservation and actual commitment separately for each host. |
| Worker join | May wait indefinitely for work. Copy out at most the result representation and reap the native thread once. |
| Schedule | Charge the compiler-known frame size including live locals, read storage, fixed defer sites and result slot. One ready entry per frame. No native thread per task. |
| Loop defer | Charge one aligned record per reached registration until it is popped. The frame and all records share the executor byte limit. |
| Pending read | One registration. The two-argument read uses the inline 256-byte reply. A destination range uses the task's private array. |
| Pending write | One registration. Use a private array directly or share a single 256-byte snapshot for other sources. The frame stays charged until collection. |
| Driver turn | One continuation followed by readiness processing bounded by the socket/registration limits. User code between suspension points has no time bound. |

Future tests must use the checked parser, semantic analysis, CheckedProgram
and verified GloinIR. A typed launch records the concrete callee, argument
schema, result layout, ownership and synchronization effects. Suspension
invalidates proofs that depend on mutable aliases. Keep JIT code live through
the last join and reject malformed IR before LLVM export. [Checked program](checked-program.md) · [Lowering](lowering.md)

Replace the historical assertions as evidence becomes available.

| Existing assertion | Replacement acceptance case |
| --- | --- |
| `SemaAsyncTest.AsyncTypes` | Positive multi-argument worker and checked result, paired with unsafe captures and a duplicate consumption diagnostic. |
| `AsyncTest.SpawnGeneration` | Use a test-only handshake and distinct host thread IDs to prove worker entry before the parent releases it. Exercise full capacity and failed launch without leaks. |
| `CodeGenTest.GenerateSpawn` | Verify typed launch and join, padded and packed value round trips, void completion, and preserved traps in JIT and native O0/O2. |
| `AsyncTest.DeferredFunctionGeneration` | Run the two-task socket case above, then repeat with EOF, short read, would-block after readiness, expiry, cancellation, stale wakeup and close. |

Check that a synchronous call reaches the same body without acquiring a worker
slot. Reject an unsafe helper chain at the spawnable declaration even in a
program with synchronous calls only. Record branch and loop ownership errors
through normal CLI diagnostics.
Inject clock, readiness, launch and join failures. Check resource counters at
capacity, immediately after failure and after shutdown. Execute installed and
relocated examples before advertising concurrency support. [Test inventory](../tests/README.md#remaining-failures)
