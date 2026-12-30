#include "compiler.h"
#include "dialect/GloinDialect.h"
#include "jit_runner.h"
#include "lowering.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "native_output.h"
#include "support/cli_fixture.h"
#include "support/deferred_peer.h"
#include "llvm/Support/Path.h"

namespace {
class DeferredExecutionTest : public gloin_test::CliFixture {
  protected:
    void expect_trace(const std::string &file, const std::string &trace) {
        expect_run(invoke({"--jit", file}), 0, trace);
        for (const auto *opt : {"-O0", "-O2"}) {
            SCOPED_TRACE(opt);
            const auto binary = directory + "/driver";
            const auto built = invoke_raw({opt, "-o", binary, file});
            ASSERT_EQ(built.status, 0) << built.err;
            const auto output = directory + "/trace";
            const std::optional<llvm::StringRef> redirects[] = {std::nullopt, output, std::nullopt};
            EXPECT_EQ(llvm::sys::ExecuteAndWait(binary, {binary}, std::nullopt, redirects,
                                                timeout_seconds),
                      0);
            EXPECT_EQ(read(output), trace);
        }
    }
};

// All task operations are in the checked source. The embedding entry only
// hands its compiled driver to the socket peer, exactly as a host would.
void add_host_entry(mlir::ModuleOp module, bool jit) {
    using namespace mlir;
    OpBuilder b(module.getContext());
    auto loc = module.getLoc();
    auto ptr = LLVM::LLVMPointerType::get(b.getContext());
    auto drive = module.lookupSymbol<LLVM::LLVMFuncOp>("drive");
    ASSERT_TRUE(drive);
    // The JIT passes this module's own definition to the host. An interposable
    // address uses a GOT page that can be out of ADRP range on Linux AArch64
    // when ASan places JIT code and data far apart.
    if (jit)
        drive.setDsoLocal(true);
    auto hostType = LLVM::LLVMFunctionType::get(b.getI32Type(), {ptr}, false);
    b.setInsertionPointToEnd(module.getBody());
    LLVM::LLVMFuncOp host;
    if (!jit)
        host = b.create<LLVM::LLVMFuncOp>(loc, "test_deferred_peer", hostType);
    auto main = b.create<LLVM::LLVMFuncOp>(loc, "main",
                                           LLVM::LLVMFunctionType::get(b.getI32Type(), {}, false));
    b.setInsertionPointToStart(main.addEntryBlock(b));
    Value entry = b.create<LLVM::AddressOfOp>(loc, drive);
    LLVM::CallOp call;
    if (jit) {
        auto address = reinterpret_cast<uintptr_t>(&test_deferred_peer);
        Value number =
            b.create<LLVM::ConstantOp>(loc, b.getI64Type(), b.getI64IntegerAttr(address));
        Value peer = b.create<LLVM::IntToPtrOp>(loc, ptr, number);
        call = b.create<LLVM::CallOp>(loc, hostType, ValueRange{peer, entry});
    } else {
        call = b.create<LLVM::CallOp>(loc, host, ValueRange{entry});
    }
    b.create<LLVM::ReturnOp>(loc, call.getResults());
}

TEST_F(DeferredExecutionTest, GloinDrivesReaderAndMarkerOnOneThread) {
    auto path = std::string(gloin_test::core_fixtures) + "/../executor/driver.gloin";
    mlir::MLIRContext context;
    auto compiled =
        compile_source(read(path), path, context, CompilationMode::Module, CompilationOutput::LLVM);
    std::ostringstream errors;
    compiled.diagnostics->render(errors);
    ASSERT_TRUE(compiled.success()) << errors.str();
    auto native = mlir::OwningOpRef<mlir::ModuleOp>(compiled.module->clone());
    add_host_entry(*compiled.module, true);
    auto jit = JitRunner::run(*compiled.module);
    jit.diagnostics->render(errors);
    ASSERT_TRUE(jit.success()) << errors.str();
    EXPECT_EQ(*jit.value, 42);

    add_host_entry(*native, false);
    for (auto opt : {NativeOptimization::O0, NativeOptimization::O2}) {
        auto object = directory + "/driver.o";
        auto program = directory + "/driver";
        Diagnostics diagnostics;
        auto ok = emit_native(*native, object, NativeOutput::Object, opt, gloin_test::gloinc,
                              diagnostics);
        diagnostics.render(errors);
        ASSERT_TRUE(ok) << errors.str();
        llvm::SmallVector<llvm::StringRef> args{
            gloin_test::test_linker,   object, gloin_test::deferred_peer_archive,
            gloin_test::arena_runtime, "-o",   program};
        std::string rpath =
            "-Wl,-rpath," + llvm::sys::path::parent_path(gloin_test::arena_runtime).str();
        args.push_back(rpath);
        if (gloin_test::test_sanitizers)
            args.push_back("-fsanitize=address,undefined");
        ASSERT_EQ(llvm::sys::ExecuteAndWait(args.front(), args), 0);
        EXPECT_EQ(llvm::sys::ExecuteAndWait(program, {program}, std::nullopt, {}, timeout_seconds),
                  42);
    }
}
} // namespace

TEST_F(DeferredExecutionTest, SuspendRequiresDeferredIO) {
    mlir::MLIRContext context;
    auto echo = compile_source(R"(
        import "@net";
        import "@time";
        def deferred echo(k: net.ConnectionKey, d: time.Deadline) -> result<u64> {
            def read: result<net.ReadChunk> = suspend net.read(k, d);
            if read.erroneous { return read.error; }
            def chunk: net.ReadChunk = read.value;
            def sent: result<net.WriteOutcome> = suspend net.write(k, chunk.bytes[..chunk.count], d);
            if sent.erroneous { return sent.error; }
            return sent.value.count;
        }
    )",
                               "echo.gloin", context);
    std::ostringstream errors;
    echo.diagnostics->render(errors);
    ASSERT_TRUE(echo.success()) << errors.str();
    int reads = 0, writes = 0;
    echo.module->walk([&](gloin::SuspendReadOp) { ++reads; });
    echo.module->walk([&](gloin::SuspendWriteOp) { ++writes; });
    EXPECT_EQ(reads, 1);
    EXPECT_EQ(writes, 1);

    auto invalid = compile_source("def deferred bad(value: i32) -> i32 { return suspend value; }",
                                  "value.gloin", context);
    EXPECT_EQ(invalid.failed_stage, DiagnosticStage::Semantic);
    EXPECT_FALSE(invalid.module);
    ASSERT_FALSE(invalid.diagnostics->all().empty());
    EXPECT_NE(invalid.diagnostics->all().front().message.find("suspend expects net.read"),
              std::string::npos);
}

TEST_F(DeferredExecutionTest, PrivateByteArrayUsesCheckedReadIntoAndWriteAcrossResume) {
    const char *source = R"(
        import "@net";
        import "@time";
        def deferred transfer(k: net.ConnectionKey, d: time.Deadline) -> result<u64> {
            def mut data: [u8; 16386] = zeroed;
            def part: result<net.ReadOutcome> = suspend net.read(k, data[1..16385], d);
            if part.erroneous { return part.error; }
            def sent: result<net.WriteOutcome> = suspend net.write(k, data[1..1 + part.value.count], d);
            if sent.erroneous { return sent.error; }
            return part.value.count - sent.value.count;
        })";
    mlir::MLIRContext context;
    auto result = compile_source(source, "transfer.gloin", context);
    std::ostringstream errors;
    result.diagnostics->render(errors);
    ASSERT_TRUE(result.success()) << errors.str();
    int reads = 0, writes = 0;
    result.module->walk([&](gloin::SuspendReadIntoOp) { ++reads; });
    result.module->walk([&](gloin::SuspendWriteOp) { ++writes; });
    EXPECT_EQ(reads, 1);
    EXPECT_EQ(writes, 1);

    auto lowered = compile_source(source, "transfer.gloin", context, CompilationMode::Module,
                                  CompilationOutput::LLVM);
    lowered.diagnostics->render(errors);
    ASSERT_TRUE(lowered.success()) << errors.str();
}

TEST_F(DeferredExecutionTest, ReadIntoRequiresPrivateMutableRangeAndCheckedOutcome) {
    auto reject = [](const std::string &setup, const std::string &destination,
                     const char *message) {
        SCOPED_TRACE(setup + destination);
        std::string source = R"(import "@net"; import "@time";
            def deferred bad(k: net.ConnectionKey, d: time.Deadline) -> result<u64> {
        )";
        source += setup + "def r: result<net.ReadOutcome> = suspend net.read(k, " + destination +
                  ", d); if r.erroneous { return r.error; } return r.value.count; }";
        mlir::MLIRContext context;
        auto result = compile_source(source, "bad_range.gloin", context);
        std::ostringstream errors;
        result.diagnostics->render(errors);
        ASSERT_FALSE(result.success());
        EXPECT_NE(errors.str().find(message), std::string::npos) << errors.str();
    };
    reject("def data: [u8; 8] = zeroed;", "data[..]", "mutable [u8]");
    reject("def mut data: [u16; 8] = zeroed;", "data[..]", "mutable [u8]");
    const std::string local = "def mut data: [u8; 8] = zeroed;";
    reject(local, "data", "mutable [u8]");
    reject(local + "def view: [u8] = data[..];", "view", "private local byte array");
    reject(local + "def view: [u8] = data[..];", "view[1..]", "private local byte array");
    reject(local + "def held: result<net.ReadOutcome> = suspend net.read(k, data[..], d);",
           "data[..]", "must be checked");
}

TEST_F(DeferredExecutionTest, PrivateCounterCanCrossAnEntryOrGuardedRead) {
    for (const char *guard : {"", "if count == 0 { return 0; }"}) {
        SCOPED_TRACE(guard);
        std::string source = R"(import "@net"; import "@time";
            def deferred size(k: net.ConnectionKey, d: time.Deadline) -> result<u64> {
                def mut count: u64 = 10;
        )";
        source += guard;
        source += R"(
                def chunk: result<net.ReadChunk> = suspend net.read(k, d);
                if chunk.erroneous { return chunk.error; }
                count = count + chunk.value.count;
                return count;
            })";
        mlir::MLIRContext context;
        auto result = compile_source(source, "counter.gloin", context, CompilationMode::Module,
                                     CompilationOutput::LLVM);
        std::ostringstream errors;
        result.diagnostics->render(errors);
        EXPECT_TRUE(result.success()) << errors.str();
    }
}

TEST_F(DeferredExecutionTest, RejectsBorrowedFramesAndInvalidCollection) {
    const std::string prelude = R"(import "@task"; import "@net"; import "@time";
        def deferred work() -> u32 { return 7; }
        def use(p: &const u32) -> u32 { return *p; }
    )";
    auto reject = [&](const std::string &source, const char *message) {
        mlir::MLIRContext context;
        auto result = compile_source(prelude + source, "reject.gloin", context);
        std::ostringstream errors;
        result.diagnostics->render(errors);
        EXPECT_FALSE(result.success());
        EXPECT_NE(errors.str().find(message), std::string::npos) << errors.str();
    };
    reject("def deferred bad(p: &const u32) -> u32 { return *p; }", "borrowed storage");
    reject("def deferred bad() -> u32 { return work(); }", "must be scheduled");
    reject(R"(def deferred bad(k: net.ConnectionKey, d: time.Deadline) -> result<u32> {
        def mut local: u32 = 4;
        def p: &const u32 = &local;
        def r: result<net.ReadChunk> = suspend net.read(k,d);
        if r.erroneous { return r.error; }
        return use(p);
    })",
           "live across suspension");
    // A borrow created after a successful read must not cross the next suspension.
    reject(R"(def deferred bad(k: net.ConnectionKey, d: time.Deadline) -> result<u32> {
        def a: result<net.ReadChunk> = suspend net.read(k,d);
        if a.erroneous { return a.error; }
        def mut local: u32 = 4;
        def p: &const u32 = &local;
        def b: result<net.ReadChunk> = suspend net.read(k,d);
        if b.erroneous { return b.error; } return use(p);
    })",
           "live across suspension");
    reject(R"(def deferred bad(k: net.ConnectionKey, d: u64) -> result<net.ReadChunk> {
        return suspend net.read(k,d);
    })",
           "time.Deadline");
    reject(R"(def deferred bad(k: net.ConnectionKey, d: time.Deadline) -> result<u32> {
        def mut local: u32 = 4;
        def p: &const u32 = &local;
        while local > 0 {
            def r: result<net.ReadChunk> = suspend net.read(k,d);
            if r.erroneous { return r.error; }
            local = use(p) - 1;
        }
        return local;
    })",
           "live across suspension");
    const std::string driver =
        R"(def drive(a: &const task.Executor, b: &const task.Executor) -> u32 {
        def r: result<task.Deferred<u32>> = schedule(a, work());
        if r.erroneous { return 0; }
        def h: task.Deferred<u32> = r.value;
    )";
    reject(driver + "a.cancel(h); return 0; }", "must be collected");
    reject(driver + "b.cancel(h); def x: result<u32> = a.drive_and_join(h); if x.erroneous { "
                    "return 0; } return x.value; }",
           "scheduling executor");
    reject(driver + "def x: result<u32> = a.drive_and_join(h); a.cancel(h); if x.erroneous { "
                    "return 0; } return x.value; }",
           "live uncollected handle");
    reject(driver + "return 0; }", "must be collected");
    reject(driver + "def s: result<u32> = b.drive_and_join(h); if s.erroneous { return 0; } return "
                    "s.value; }",
           "scheduling executor");
    reject(driver + R"(def x: result<u32> = a.drive_and_join(h);
        if x.erroneous { return 0; }
        def y: result<u32> = a.drive_and_join(h);
        if y.erroneous { return 0; } return y.value; })",
           "already been collected");
}

TEST_F(DeferredExecutionTest, RejectsInvalidWriteFormsAndLiveSlices) {
    auto reject = [](const std::string &body, const char *message, bool deferred = true) {
        SCOPED_TRACE(body);
        std::string source = R"(import "@net"; import "@time"; def )";
        if (deferred)
            source += "deferred ";
        source += R"(bad(k: net.ConnectionKey, d: time.Deadline) -> result<u64> {
            def bytes: [u8; 2] = {1, 2};
        )";
        source += body + "}";
        mlir::MLIRContext context;
        auto result = compile_source(source, "bad_write.gloin", context);
        std::ostringstream errors;
        result.diagnostics->render(errors);
        EXPECT_FALSE(result.success());
        EXPECT_NE(errors.str().find(message), std::string::npos) << errors.str();
    };
    const std::string checked = R"(
        def sent: result<net.WriteOutcome> = suspend net.write(k, bytes[..], d);
        if sent.erroneous { return sent.error; }
        return sent.value.count;
    )";
    reject(checked, "suspend requires a deferred function", false);
    reject("def r: result<net.WriteOutcome> = suspend net.write(k, d); return 0;",
           "net.write(connection, bytes, deadline)");
    reject("def r: result<net.WriteOutcome> = suspend k.write(bytes[..], d); return 0;",
           "net.write(connection, bytes, deadline)");
    reject("def r: result<net.WriteOutcome> = suspend net.write(k, d, bytes[..]); return 0;",
           "[const u8]");
    reject("def r: result<net.WriteOutcome> = suspend net.write(k, bytes, d); return 0;",
           "[const u8]");
    reject(R"(def signed: [i8; 1] = {1};
        def r: result<net.WriteOutcome> = suspend net.write(k, signed[..], d); return 0;)",
           "[const u8]");
    reject("def r: result<net.WriteOutcome> = suspend net.write(d, bytes[..], d); return 0;",
           "net.ConnectionKey");
    reject("def r: result<net.WriteOutcome> = suspend net.write(k, bytes[..], k); return 0;",
           "time.Deadline");
    reject("def r: result<net.WriteOutcome> = suspend net.write(k, bytes[..], d); return 0;",
           "must be checked");
    reject(R"(def view: [const u8] = bytes[..];
        def first: result<net.WriteOutcome> = suspend net.write(k, view, d);
        if first.erroneous { return first.error; }
        def next: result<net.WriteOutcome> = suspend net.write(k, view, d);
        if next.erroneous { return next.error; }
        return next.value.count;)",
           "live across suspension");
}

TEST_F(DeferredExecutionTest, GloinOwnsTwoConnectionsAndCollectsReadyReaderFirst) {
    const auto source =
        std::string(gloin_test::core_fixtures) + "/../executor/two_connections.gloin";
    expect_trace(source, "162;48;cancel;ack;first;one;zero;start;"
                         "send;second;ack;first;one;zero;start;");
}

TEST_F(DeferredExecutionTest, TaskDefersCaptureValuesAndDrainOnlyReachedSitesOnce) {
    const auto file = std::string(gloin_test::core_fixtures) + "/../executor/cleanup.gloin";
    expect_trace(file, "capture;return;last;copy;outer;capture;copy;outer;void;"
                       "one;outer;one;outer;");
}

TEST_F(DeferredExecutionTest, TaskDeferVerifierRejectsChangingTheCalleeToAnotherTask) {
    mlir::MLIRContext context;
    auto compiled = compile_source(R"(
        def finish(x: i32) -> void {}
        def deferred other(x: i32) -> void {}
        def deferred work(x: i32) -> void { defer finish(x); }
    )",
                                   "task.gloin", context);
    ASSERT_TRUE(compiled.success());
    gloin::TaskDeferOp site;
    compiled.module->walk([&](gloin::TaskDeferOp op) { site = op; });
    ASSERT_TRUE(site);
    site.setCalleeAttr(mlir::FlatSymbolRefAttr::get(&context, "other"));
    Diagnostics diagnostics;
    EXPECT_FALSE(verify_module(*compiled.module, diagnostics));
    ASSERT_FALSE(diagnostics.all().empty());
    EXPECT_NE(diagnostics.all().front().message.find("synchronous callee"), std::string::npos);
}

TEST_F(DeferredExecutionTest, TaskDeferRejectsBorrowedCapturesSuspensionAndUncheckedResults) {
    auto reject = [](const std::string &body, const char *why) {
        mlir::MLIRContext context;
        auto result = compile_source(R"(
            import "@net";
            import "@time";
            import "@std";
            def use(p: &const i32) -> void {}
            def use_slice(p: [const u8]) -> void {}
            def struct Box {
                def value: &const i32,
                def release(self: &const Box) -> void {}
            }
            def consume(b: Box) -> void {}
            def handle(r: result<net.ReadChunk>) -> void { if r.erroneous { return; } }
            def fail() -> result<i32> { return error("failed"); }
            def deferred other() -> void {}
            def deferred bad(k: net.ConnectionKey, d: time.Deadline) -> void {
                def mut x: i32 = 1;
            )" + body + "}",
                                     "reject.gloin", context);
        std::ostringstream errors;
        result.diagnostics->render(errors);
        EXPECT_EQ(result.failed_stage, DiagnosticStage::Semantic) << body;
        EXPECT_NE(errors.str().find(why), std::string::npos) << errors.str();
    };
    reject("defer use(&x);", "borrowed storage");
    reject("def bytes: [u8; 1] = {1}; defer use_slice(bytes[..]);", "borrowed storage");
    reject("def b: Box = Box { value: &x }; defer consume(b);", "borrowed storage");
    reject("def b: Box = Box { value: &x }; defer b.release();", "borrowed receiver");
    reject("def s: string = \"text\"; defer std.print(s);", "borrowed storage");
    reject("defer fail();", "result cannot be discarded");
    reject("defer other();", "must be scheduled");
    reject("defer handle(suspend net.read(k,d));", "cannot suspend");
}
