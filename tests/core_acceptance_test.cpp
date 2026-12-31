#include "support/cli_fixture.h"
#include <algorithm>
#include <regex>

namespace {
class CoreAcceptanceTest : public gloin_test::CliFixture {
  protected:
    std::string fixture(const std::string &name) {
        const char *override_path = std::getenv("GLOIN_TEST_FIXTURES");
        const auto path =
            std::string(override_path ? override_path : gloin_test::core_fixtures) + "/" + name;
        EXPECT_TRUE(llvm::sys::fs::is_regular_file(path)) << path;
        return path;
    }
    void runs(const std::string &name, const std::string &expected) {
        const auto file = fixture(name);
        expect_success(invoke({"--check", file}), "");
        // Independent compile/JIT processes must produce the same observable result.
        for (unsigned i = 0; i < 3; ++i)
            expect_run(invoke({file}), std::stoi(expected));
    }
    void rejects(const std::string &name, const std::string &reason) {
        const auto file = fixture(name);
        for (const std::string mode : {"--run", "--check", "--emit-ir", "--emit-llvm"}) {
            SCOPED_TRACE(mode);
            const auto result = invoke({mode, file});
            expect_error(result, 1, "error:");
            // Match diagnostic text, never the fixture filename (e.g. "constant_cycle").
            const auto message = result.err.find(": error: ");
            ASSERT_NE(message, std::string::npos) << result.err;
            const auto end = result.err.find('\n', message);
            EXPECT_NE(result.err.substr(message, end - message).find(reason), std::string::npos)
                << result.err;
            const auto position = result.err.find(file + ":");
            ASSERT_NE(position, std::string::npos) << result.err;
            EXPECT_TRUE(std::regex_search(result.err.substr(position + file.size()),
                                          std::regex(R"(^:[1-9][0-9]*:[1-9][0-9]*: error:)")))
                << result.err;
        }
    }
    void traps(const std::string &name) {
        const auto file = fixture(name);
        expect_success(invoke({"--check", file}), "");
        const auto result = invoke({file});
        EXPECT_LT(result.status, 0) << result.err;
        EXPECT_TRUE(result.out.empty()) << result.out;
        EXPECT_TRUE(result.err.empty()) << result.err;
        EXPECT_TRUE(result.message.find("Trace") != std::string::npos ||
                    result.message.find("Illegal instruction") != std::string::npos)
            << result.message;
    }
};
} // namespace

TEST_F(CoreAcceptanceTest, RunMinimal) { runs("run/minimal.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RejectCImportAggregate) {
    rejects("reject/c_import_aggregate.gloin", "Unsupported C ABI type 'Pair'");
}

TEST_F(CoreAcceptanceTest, PackedIntegerArrayValuesPreserveExactBytesAcrossCallsAndAllocation) {
    const auto file = fixture("run/packed_array_values.gloin");
    expect_run(invoke({file}), 42);
    for (const auto *optimization : {"-O0", "-O2"}) {
        const auto executable = directory + "/packed-array-values";
        auto built = invoke_raw({optimization, "-o", executable, file});
        ASSERT_EQ(built.status, 0) << built.err;
        EXPECT_EQ(llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt, {}, 30), 42);
    }
}

TEST_F(CoreAcceptanceTest, AlignedAllocationAndBoundedPlacementPreserveBytesAndFailures) {
    const auto file = fixture("run/aligned_storage.gloin");
    expect_run(invoke({file}), 42);
    for (const auto *optimization : {"-O0", "-O2"}) {
        const auto executable = directory + "/aligned-storage";
        auto built = invoke_raw({optimization, "-o", executable, file});
        ASSERT_EQ(built.status, 0) << built.err;
        EXPECT_EQ(llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt, {}, 30), 42);
    }
}

TEST_F(CoreAcceptanceTest, PackedBytesAndSpareBitsSurviveUpdatesCopiesAndCallsInAllModes) {
    runs("run/packed.gloin", "42");
    for (const auto *optimization : {"-O0", "-O2"}) {
        const auto executable = directory + "/packed";
        auto built = invoke_raw({optimization, "-o", executable, fixture("run/packed.gloin")});
        ASSERT_EQ(built.status, 0) << built.err;
        EXPECT_EQ(llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt, {}, 30), 42);
    }
}

TEST_F(CoreAcceptanceTest, EndianBytesAndPaddingSurviveCopiesAndCallsInAllModes) {
    runs("run/endian.gloin", "42");
    for (const auto *optimization : {"-O0", "-O2"}) {
        const auto executable = directory + "/endian";
        auto built = invoke_raw({optimization, "-o", executable, fixture("run/endian.gloin")});
        ASSERT_EQ(built.status, 0) << built.err;
        EXPECT_EQ(llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt, {}, 10), 42);
    }
}

TEST_F(CoreAcceptanceTest, RunBase64DecoderWithExactBuffersAndMalformedInputs) {
    expect_success(invoke({"--check", fixture("run/base64_decode/codec.gloin")}), "");
    runs("run/base64_decode/main.gloin", "42");
    const auto executable = directory + "/base64-decoder";
    for (const auto *optimization : {"-O0", "-O2"}) {
        SCOPED_TRACE(optimization);
        expect_success(invoke_raw({optimization, "-o", executable,
                                  fixture("run/base64_decode/main.gloin")}), "");
        std::string message;
        bool launch_failed = false;
        EXPECT_EQ(llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt,
                                            {}, 10, 0, &message, &launch_failed), 42) << message;
        EXPECT_FALSE(launch_failed) << message;
    }
}

TEST_F(CoreAcceptanceTest, RunFixedArrays) {
    runs("run/fixed_arrays.gloin", "42");
    const auto executable = directory + "/fixed-arrays";
    const auto out = directory + "/fixed-arrays.stdout";
    const auto err = directory + "/fixed-arrays.stderr";
    const std::optional<llvm::StringRef> redirects[] = {std::nullopt, out, err};
    for (const auto *optimization : {"-O0", "-O2"}) {
        SCOPED_TRACE(optimization);
        expect_success(invoke_raw({optimization, "-o", executable,
                                  fixture("run/fixed_arrays.gloin")}), "");
        std::string message;
        bool launch_failed = false;
        const int code = llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt,
                                                    redirects, 10, 0, &message, &launch_failed);
        EXPECT_FALSE(launch_failed) << message;
        EXPECT_EQ(code, 42) << message << read(err);
        EXPECT_TRUE(read(out).empty());
        EXPECT_TRUE(read(err).empty());
    }
}
TEST_F(CoreAcceptanceTest, RunCapabilityConversionsAcrossGenericModules) {
    expect_success(invoke({"--check", fixture("run/capability_conversions/helpers.gloin")}), "");
    const auto file = fixture("run/capability_conversions/main.gloin");
    runs("run/capability_conversions/main.gloin", "42");
    const auto executable = directory + "/capability-conversions";
    const auto out = directory + "/capability-conversions.stdout";
    const auto err = directory + "/capability-conversions.stderr";
    const std::optional<llvm::StringRef> redirects[] = {std::nullopt, out, err};
    for (const auto *optimization : {"-O0", "-O2"}) {
        SCOPED_TRACE(optimization);
        expect_success(invoke_raw({optimization, "-o", executable, file}), "");
        std::string message;
        bool launch_failed = false;
        const int code = llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt,
                                                    redirects, 10, 0, &message, &launch_failed);
        EXPECT_FALSE(launch_failed) << message;
        EXPECT_EQ(code, 42) << message << read(err);
        EXPECT_TRUE(read(out).empty());
        EXPECT_TRUE(read(err).empty());
    }
}

TEST_F(CoreAcceptanceTest, CapabilityConversionsRejectStrengtheningAndUnprovenResults) {
    const std::string helpers = R"(
        def borrow(value: &i32) -> result<&i32> { return value; }
        def readonly(value: &const i32) -> result<&const i32> { return value; }
        def nullable(value: *i32) -> result<*i32> { return value; }
        def nested(value: &&i32) -> result<&&i32> { return value; }
        def view(value: [const i32]) -> result<[const i32]> { return value; }
    )";
    for (const auto &[body, diagnostic] :
         std::vector<std::pair<std::string, std::string>>{
             {"def r: result<&i32> = borrow(&value); def p: *i32 = r.value;",
              "Result value requires a proven non-erroneous path"},
             {"def r: result<&i32> = borrow(&value); if r.erroneous { "
                  "def p: *const i32 = r.value; }",
              "Result value requires a proven non-erroneous path"},
             {"def r: result<&const i32> = readonly(&value); if r.erroneous { return 1; } "
                  "def p: *i32 = r.value;",
              "Type mismatch in variable declaration"},
             {"def r: result<*i32> = nullable(&value); if r.erroneous { return 1; } "
                  "def p: &i32 = r.value;",
              "Type mismatch in variable declaration"},
             {"def r: result<[const i32]> = view(data[..]); if r.erroneous { return 1; } "
                  "def row: [i32] = r.value;",
              "Type mismatch in variable declaration"},
             {"def rows: [[const i32]; 1] = {data[..]}; def row: [i32] = rows[0];",
              "Type mismatch in variable declaration"},
             {"def rows: [[i32]; 1] = {data[..]}; def row: [const i32] = rows[0]; row[0] = 0;",
              "Cannot write"},
             {"def pointers: [&i32; 1] = {&value}; def rows: [[&i32]; 1] = {pointers[..]}; "
                  "def row: [*i32] = rows[0];",
              "Type mismatch in variable declaration"},
             {"def mut p: &i32 = &value; def r: result<&&i32> = nested(&p); "
                  "if r.erroneous { return 1; } def q: &*i32 = r.value;",
              "Type mismatch in variable declaration"}}) {
        SCOPED_TRACE(body);
        auto file = source(helpers + "def main() -> i32 { def mut value: i32 = 42; "
                           "def mut data: [i32; 1] = {42}; " + body + " return 0; }");
        expect_error(invoke({"--check", file}), 1, diagnostic);
    }
}

TEST_F(CoreAcceptanceTest, GenericModuleCannotStrengthenResultPayloadCapabilities) {
    source(R"(
        def pub unsafe_pointer<T>(value: result<&const T>) -> *T {
            if value.erroneous { return null; }
            return value.value;
        }
    )", "invalid_helpers.gloin");
    const auto file = source(R"(
        import "./invalid_helpers";
        def borrow(value: &const i32) -> result<&const i32> { return value; }
        def main() -> i32 {
            def value: i32 = 42;
            def outcome: result<&const i32> = borrow(&value);
            if outcome.erroneous { return 1; }
            def pointer: *i32 = invalid_helpers.unsafe_pointer<i32>(outcome);
            return *pointer;
        }
    )");
    expect_error(invoke({"--check", file}), 1, "Return type mismatch");
}

TEST_F(CoreAcceptanceTest, RunBorrowedSlices) {
    auto file = source(R"(
        def sum(view: [const i32]) -> i32 {
            def mut total: i32 = 0;
            def mut index: u64 = 0;
            while index < view.len {
                total = total + view[index];
                index = index + 1;
            }
            return total;
        }
        def main() -> i32 {
            def mut values: [i32; 4] = {1, 2, 3, 4};
            def middle: [i32] = values[1..3];
            middle[0] = 20;
            def tail: [const i32] = middle[1..];
            def one: u64 = 1;
            if tail.len != one { return 1; }
            return sum(values[..]);
        }
    )");
    expect_success(invoke({"--check", file}), "");
    expect_run(invoke({file}), 28);
    const auto executable = directory + "/slices";
    expect_success(invoke_raw({"-o", executable, file}), "");
    const std::optional<llvm::StringRef> redirects[] = {std::nullopt, std::nullopt, std::nullopt};
    std::string message;
    bool failed = false;
    EXPECT_EQ(llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt, redirects,
                                        10, 0, &message, &failed), 28) << message;
    EXPECT_FALSE(failed);
}
TEST_F(CoreAcceptanceTest, SliceRejectsWriteThroughReadOnlyView) {
    auto file = source(R"(
        def main() -> i32 {
            def values: [i32; 2] = {1, 2};
            def view: [const i32] = values[..];
            view[0] = 3;
            return 0;
        }
    )");
    expect_error(invoke({"--check", file}), 1, "Cannot write");
}
TEST_F(CoreAcceptanceTest, SliceRangeAndIndexTrap) {
    for (const std::string body : {
             "def view: [i32] = values[2..1];",
             "def view: [i32] = values[0..3];",
             "def view: [i32] = values[..]; def item: i32 = view[2];"}) {
        SCOPED_TRACE(body);
        auto file = source("def main() -> i32 { def mut values: [i32; 2] = {1, 2}; " +
                           body + " return 0; }");
        expect_success(invoke({"--check", file}), "");
        EXPECT_LT(invoke({file}).status, 0);
    }
}
TEST_F(CoreAcceptanceTest, ArenaVectorGrows) {
    auto file = source(R"(
        import "@arena";
        import "@vector";
        def main() -> i32 {
            def mut memory: arena.GeneralArena = arena.GeneralArena.create();
            defer memory.free();
            def mut values: vector.Vector<i32> = vector.Vector<i32>.create(&memory, 2, 0);
            if !values.push(20) || !values.push(22) || !values.push(1) { return 1; }
            def three: i64 = 3;
            if values.cap() < three { return 6; }
            def first: *const i32 = values.get(0);
            def second: *i32 = values.get_mut(1);
            if first == null || second == null || values.get(-1) != null ||
               values.get(3) != null { return 2; }
            values.clear();
            def zero: i64 = 0;
            if values.len() != zero || values.get(0) != null { return 3; }
            if !values.push(*first + *second) { return 4; }
            def answer: *const i32 = values.get(0);
            if answer == null { return 5; }
            return *answer;
        }
    )");
    expect_success(invoke({"--check", file}), "");
    expect_run(invoke({file}), 42);
}
TEST_F(CoreAcceptanceTest, CollectionOperationsPreserveLivePrefixAndSelfAppend) {
    auto file = source(R"(
        import "@arena";
        import "@vector";
        import "@slices";
        def struct Item { def value: i32, }
        def main() -> i32 {
            def mut memory: arena.GeneralArena = arena.GeneralArena.create();
            defer memory.free();
            def mut growing: vector.Vector<Item> = vector.Vector<Item>.empty(&memory, 1);
            if !growing.push(Item { value: 2 }) ||
               !growing.append_from(growing.as_const_slice()) ||
               !growing.insert(0, Item { value: 1 }) { return 1; }
            if growing.len() != 3 || !growing.remove(1) { return 2; }
            def removed: *Item = growing.pop();
            if removed == null || removed.value != 2 || growing.len() != 1 { return 3; }
            if !growing.truncate(0) || growing.pop() != null { return 4; }

            def mut fixed: vector.Vector<Item; 2> = vector.Vector<Item; 2>.create(Item { value: 99 });
            def source_items: [Item; 2] = {Item { value: 4 }, Item { value: 5 }};
            if !fixed.append_from(source_items[..]) || fixed.append_from(source_items[..]) ||
               fixed.len() != 2 { return 5; }
            if !fixed.remove(0) || !fixed.insert(1, Item { value: 6 }) { return 6; }
            if fixed.get(0).value != 5 || fixed.get(1).value != 6 { return 7; }

            def mut numbers: [i32; 3] = {1, 2, 3};
            slices.reverse<i32>(numbers[..]);
            def mut copy: [i32; 3] = zeroed;
            if !slices.copy_nonoverlapping<i32>(copy[..], numbers[..]) { return 8; }
            slices.fill<i32>(numbers[..], 0);
            if copy[0] != 3 || copy[2] != 1 || numbers[0] != 0 { return 9; }
            return 42;
        }
    )");
    expect_success(invoke({"--check", file}), "");
    expect_run(invoke({file}), 42);
}
TEST_F(CoreAcceptanceTest, SliceCopyMatchesSnapshotForEverySmallRangePair) {
    const auto file = fixture("run/slice_copy.gloin");
    expect_run(invoke({file}), 42);
    for (const auto *mode : {"-O0", "-O2"}) {
        const auto executable = directory + "/slice-copy";
        const auto built = invoke_raw({mode, "-o", executable, file});
        ASSERT_EQ(built.status, 0) << built.err;
        EXPECT_EQ(llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt, {}, 30), 42);
    }
}
TEST_F(CoreAcceptanceTest, SliceCopyPreservesPackedBytesAndShallowReferents) {
    const auto file = fixture("run/slice_copy_values.gloin");
    expect_run(invoke({file}), 42);
    for (const auto *mode : {"-O0", "-O2"}) {
        const auto executable = directory + "/slice-copy-values";
        const auto built = invoke_raw({mode, "-o", executable, file});
        ASSERT_EQ(built.status, 0) << built.err;
        EXPECT_EQ(llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt, {}, 30), 42);
    }
}
TEST_F(CoreAcceptanceTest, SliceCopyCannotStrengthenAccessOrConvertEndianTypes) {
    for (const auto *body :
         {"def destination: [i32; 1] = {0}; def source: [i32; 1] = {1}; "
          "slices.copy<i32>(destination[..], source[..]);",
          "def mut destination: [u16; 1] = zeroed; def source: [be_u16; 1] = zeroed; "
          "slices.copy<u16>(destination[..], source[..]);",
          "__slices_copy_backward<i32>(null, null);",
          "slices.__slices_copy_backward<i32>(null, null);"}) {
        SCOPED_TRACE(body);
        const auto file = source("import \"@slices\"; def main() -> i32 { " + std::string(body) +
                                 " return 42; }");
        expect_error(invoke({"--check", file}), 1, "error:");
    }
}
TEST_F(CoreAcceptanceTest, TypedReservedArenaStorageIsInternalToVector) {
    auto file = source(R"(
        import "@arena";
        def main() -> i32 {
            def mut memory: arena.GeneralArena = arena.GeneralArena.create();
            def data: *i32 = memory.reserve_typed<i32>(2);
            memory.free();
            return 0;
        }
    )");
    expect_error(invoke({"--check", file}), 1,
                 "Typed arena reservation is internal to @vector");
}
TEST_F(CoreAcceptanceTest, ArenaVectorBorrowsOnlyLiveElements) {
    auto file = source(R"(
        import "@arena";
        import "@vector";
        def sum(values: [const i32]) -> i32 {
            def mut total: i32 = 0;
            def mut index: u64 = 0;
            while index < values.len {
                total = total + values[index];
                index = index + 1;
            }
            return total;
        }
        def main() -> i32 {
            def mut memory: arena.GeneralArena = arena.GeneralArena.create();
            defer memory.free();
            def mut values: vector.Vector<i32> = vector.Vector<i32>.create(&memory, 4, 0);
            def empty: [i32] = values.as_slice();
            def zero: u64 = 0;
            def two: u64 = 2;
            if empty.len != zero { return 1; }
            if !values.push(20) || !values.push(22) { return 2; }
            def view: [i32] = values.as_slice();
            if view.len != two { return 3; }
            view[0] = 21;
            def readonly: [const i32] = values.as_const_slice();
            if sum(readonly) != 43 { return 4; }
            values.reserve(8);
            def grown: [i32] = values.as_slice();
            if grown.len != two { return 5; }
            grown[1] = 21;
            return sum(values.as_const_slice());
        }
    )");
    expect_success(invoke({"--check", file}), "");
    expect_run(invoke({file}), 42);
}
TEST_F(CoreAcceptanceTest, RawMemorySupportsFallibleTypedPlacement) {
    auto file = source(R"(
        import "@memory";
        def main() -> i32 {
            def four: i64 = 4;
            def seven: i64 = 7;
            def negative: i64 = -1;
            if memory.size_of<i32>() != four || memory.align_of<i32>() != four {
                return 1;
            }
            if memory.alloc(-1, 8) != null || memory.alloc(8, 3) != null {
                return 2;
            }
            def empty: *u8 = memory.alloc(0, 1);
            if empty == null { return 3; }
            memory.free(empty);
            def block: *u8 = memory.alloc(32, 16);
            if block == null { return 4; }
            def good: *i32 = memory.place<i32>(block, 32, 40);
            def short: *i32 = memory.place<i32>(block, 3, 42);
            def skew: *i32 = memory.place<i32>(block + 1, 31, 42);
            def missing: *i32 = memory.place<i32>(null, 32, 42);
            if good == null || short != null || skew != null || missing != null {
                memory.free(block);
                return 5;
            }
            if memory.padding<i64>(block + 1) != seven ||
               memory.padding<i64>(null) != negative || *good != 40 {
                memory.free(block);
                return 6;
            }
            def outcome: i32 = *good + 2;
            memory.free(block);
            memory.free(null);
            return outcome;
        }
    )");
    expect_success(invoke({"--check", file}), "");
    expect_run(invoke({file}), 42);
    const auto executable = directory + "/raw-memory";
    expect_success(invoke_raw({"-o", executable, file}), "");
    std::string message;
    bool failed = false;
    const std::optional<llvm::StringRef> redirects[] = {std::nullopt, std::nullopt, std::nullopt};
    EXPECT_EQ(llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt, redirects,
                                        10, 0, &message, &failed), 42) << message;
    EXPECT_FALSE(failed);
}
TEST_F(CoreAcceptanceTest, CustomArenaIsWrittenInGloin) {
    const std::string file = gloin_test::custom_arena_example;
    expect_success(invoke({"--check", file}), "");
    expect_run(invoke({file}), 42);
}
TEST_F(CoreAcceptanceTest, InlineVectorBorrowsOnlyLiveElements) {
    auto file = source(R"(
        import "@vector";
        def main() -> i32 {
            def mut values: vector.Vector<i32; 4> = vector.Vector<i32; 4>.create(99);
            def zero: u64 = 0;
            def two: u64 = 2;
            if values.as_slice().len != zero { return 1; }
            if !values.push(20) || !values.push(22) { return 2; }
            def view: [i32] = values.as_slice();
            if view.len != two { return 3; }
            view[0] = 21;
            def readonly: [const i32] = values.as_const_slice();
            return readonly[0] + readonly[1] - 1;
        }
    )");
    expect_success(invoke({"--check", file}), "");
    expect_run(invoke({file}), 42);
}
TEST_F(CoreAcceptanceTest, VectorReadOnlyViewRejectsMutation) {
    auto file = source(R"(
        import "@vector";
        def main() -> i32 {
            def mut values: vector.Vector<i32; 2> = vector.Vector<i32; 2>.create(0);
            values.push(1);
            def view: [const i32] = values.as_const_slice();
            view[0] = 2;
            return 0;
        }
    )");
    expect_error(invoke({"--check", file}), 1, "Cannot write");
}
TEST_F(CoreAcceptanceTest, InlineVectorHasFixedCapacity) {
    auto file = source(R"(
        import "@vector";
        def main() -> i32 {
            def mut values: vector.Vector<i32; 3> = vector.Vector<i32; 3>.create(7);
            if values.len() != 0 || values.cap() != 3 { return 1; }
            if !values.push(10) || !values.push(20) || !values.push(12) { return 2; }
            if values.push(99) || values.len() != 3 { return 3; }
            def middle: *i32 = values.get_mut(1);
            if middle == null || values.get(-1) != null || values.get(3) != null {
                return 4;
            }
            *middle = *middle + 0;
            def first: *const i32 = values.get(0);
            def last: *const i32 = values.get(2);
            if first == null || last == null { return 5; }
            return *first + *middle + *last;
        }
    )");
    expect_success(invoke({"--check", file}), "");
    expect_run(invoke({file}), 42);
    const auto executable = directory + "/fixed-vector";
    expect_success(invoke_raw({"-o", executable, file}), "");
    std::string message;
    bool failed = false;
    const std::optional<llvm::StringRef> redirects[] = {std::nullopt, std::nullopt, std::nullopt};
    EXPECT_EQ(llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt, redirects,
                                        10, 0, &message, &failed), 42) << message;
    EXPECT_FALSE(failed);
}
TEST_F(CoreAcceptanceTest, RepeatedArrayChecksCount) {
    auto valid = source(R"(
        def main() -> i32 {
            def values: [i32; 4] = {10; 4};
            return values[0] + values[3] + 22;
        }
    )");
    expect_run(invoke({valid}), 42);
    auto invalid = source(R"(
        def main() -> i32 {
            def values: [i32; 4] = {10; 3};
            return values[0];
        }
    )", "bad-repeat.gloin");
    expect_error(invoke({"--check", invalid}), 1,
                 "Repeated-array count must equal the declared length");
}

TEST_F(CoreAcceptanceTest, RepeatedArraysPreserveCapturedValuesAndEmptyEvaluation) {
    const auto file = fixture("run/repeated_arrays.gloin");
    expect_success(invoke({"--check", file}), "");
#if defined(__linux__) && defined(__aarch64__)
    // The 16 KiB nested repeat can exceed ten seconds in the hosted ARM64
    // JIT even under RUN_SERIAL. Keep the aggregate CTest deadline in force.
    timeout_seconds = std::max(gloin_test::cli_timeout_seconds, 20u);
#endif
    expect_run(invoke({file}), 42);
    timeout_seconds = gloin_test::cli_timeout_seconds;
    const auto executable = directory + "/repeated-arrays";
    for (const auto *optimization : {"-O0", "-O2"}) {
        SCOPED_TRACE(optimization);
        expect_success(invoke_raw({optimization, "-o", executable, file}), "");
        std::string message;
        bool failed = false;
        EXPECT_EQ(llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt,
                                            {}, 10, 0, &message, &failed), 42) << message;
        EXPECT_FALSE(failed);
    }
}

TEST_F(CoreAcceptanceTest, EmptyRepeatsStillEvaluateTrappingInitializers) {
    for (const std::string initializer : {"{1 / divisor; 0}", "{{1 / divisor; 2}; 0}"}) {
        const auto type = initializer.starts_with("{{") ? "[[i32; 2]; 0]" : "[i32; 0]";
        const auto file = source("def fail(divisor: i32) -> void { def empty: " +
            std::string(type) + " = " + initializer + "; } "
            "def main() -> i32 { fail(0); return 0; }");
        EXPECT_LT(invoke({file}).status, 0);
        for (const auto *optimization : {"-O0", "-O2"}) {
            const auto executable = directory + "/empty-repeat-trap";
            expect_success(invoke_raw({optimization, "-o", executable, file}), "");
            std::string message;
            bool failed = false;
            EXPECT_LT(llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt,
                                                {}, 10, 0, &message, &failed), 0);
            EXPECT_FALSE(failed) << message;
        }
    }
}
TEST_F(CoreAcceptanceTest, InlineVectorZeroCapacity) {
    auto file = source(R"(
        import "@vector";
        def main() -> i32 {
            def mut values: vector.Vector<i32; 0> = vector.Vector<i32; 0>.create(7);
            def zero: u64 = 0;
            if values.cap() != 0 || values.len() != 0 || values.push(1) ||
               values.get(0) != null || values.as_slice().len != zero ||
               values.as_const_slice().len != zero { return 1; }
            return 42;
        }
    )");
    expect_run(invoke({file}), 42);
}
TEST_F(CoreAcceptanceTest, InlineVectorCopiesStructValues) {
    auto file = source(R"(
        import "@vector";
        def struct Item { def pub value: i32, }
        def main() -> i32 {
            def mut values: vector.Vector<Item; 2> =
                vector.Vector<Item; 2>.create(Item { value: 21 });
            if !values.push(Item { value: 42 }) { return 1; }
            def first: *const Item = values.get(0);
            if first == null { return 2; }
            return first.value;
        }
    )");
    expect_run(invoke({file}), 42);
}
TEST_F(CoreAcceptanceTest, SizeParameterCannotBeStoredAsValue) {
    auto file = source(R"(
        def struct Invalid<T; const N: usize> { def size: N, }
        def main() -> i32 {
            def item: Invalid<i32; 2> = Invalid<i32; 2> { size: 2 };
            return 0;
        }
    )");
    expect_error(invoke({"--check", file}), 1, "Unknown or invalid field type 'N'");
}
TEST_F(CoreAcceptanceTest, ArenaVectorZeroInitialCapacityAndInvalidCapacity) {
    auto empty = source(R"(
        import "@arena";
        import "@vector";
        def main() -> i32 {
            def mut memory: arena.GeneralArena = arena.GeneralArena.create();
            defer memory.free();
            def mut values: vector.Vector<i32> = vector.Vector<i32>.create(&memory, 0, 0);
            def zero: u64 = 0;
            if values.as_slice().len != zero || values.as_const_slice().len != zero ||
               values.get(0) != null || !values.push(1) { return 1; }
            def one: i64 = 1;
            if values.cap() < one { return 2; }
            return 42;
        }
    )");
    expect_run(invoke({empty}), 42);
    auto negative = source(R"(
        import "@arena";
        import "@vector";
        def main() -> i32 {
            def mut memory: arena.GeneralArena = arena.GeneralArena.create();
            defer memory.free();
            def values: vector.Vector<i32> = vector.Vector<i32>.create(&memory, -1, 0);
            return 0;
        }
    )", "negative.gloin");
    expect_success(invoke({"--check", negative}), "");
    EXPECT_LT(invoke({negative}).status, 0);
}
TEST_F(CoreAcceptanceTest, RunZeroedNestedArray) {
    auto file = source(R"(
        def main() -> i32 {
            def mut grid: [[i32; 100]; 100] = zeroed;
            def mut bytes: [u8; 65536] = zeroed;
            def zero: u8 = 0;
            for def mut i: u64 = 0; i < 65536; i = i + 1 {
                if bytes[i] != zero { return 2; }
            }
            bytes[65535] = 7;
            if grid[0][0] != 0 || grid[99][99] != 0 { return 1; }
            grid[99][99] = 42;
            return grid[99][99];
        }
    )");
    expect_success(invoke({"--check", file}), "");
    expect_run(invoke({file}), 42);
    const auto executable = directory + "/zeroed-array";
    expect_success(invoke_raw({"-o", executable, file}), "");
    const auto out = directory + "/zeroed-array.stdout";
    const auto err = directory + "/zeroed-array.stderr";
    const std::optional<llvm::StringRef> redirects[] = {std::nullopt, out, err};
    std::string message;
    bool launch_failed = false;
    const int code = llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt, redirects,
                                                10, 0, &message, &launch_failed);
    EXPECT_FALSE(launch_failed) << message;
    EXPECT_EQ(code, 42) << message << read(err);
    EXPECT_TRUE(read(out).empty());
    EXPECT_TRUE(read(err).empty());
}
TEST_F(CoreAcceptanceTest, RejectInvalidZeroedArray) {
    for (const std::string body : {
             "def x: i32 = zeroed;",
             "def x: [&i32; 2] = zeroed;",
             "def x: [Cell; 2] = zeroed;",
             "zeroed;"}) {
        SCOPED_TRACE(body);
        auto file = source("def struct Cell { def value: i32, } "
                           "def main() -> i32 { " + body + " return 0; }");
        expect_error(invoke({"--check", file}), 1, "zeroed");
    }
}
TEST_F(CoreAcceptanceTest, ZeroedBoolNullablePointerAndEmptyArrays) {
    auto file = source(R"(
        import "@std";
        import "@strings";
        def main() -> i32 {
            def flags: [bool; 3] = zeroed;
            def floats: [f64; 2] = zeroed;
            def pointers: [*i32; 2] = zeroed;
            def texts: [string; 2] = zeroed;
            def empty: [&i32; 0] = zeroed;
            def null_pointer: *i32 = null;
            def float_zero: f64 = 0.0;
            if flags[0] || pointers[0] != null_pointer { return 1; }
            if floats[0] != float_zero || floats[1] != float_zero { return 3; }
            if !strings.is_empty(texts[0]) || !strings.equal(texts[0], "") { return 2; }
            std.print(texts[0]);
            return 42;
        }
    )");
    expect_run(invoke({file}), 42);
}
TEST_F(CoreAcceptanceTest, RejectFixedArrayLength) {
    rejects("reject/fixed_array_length.gloin", "element count");
}
TEST_F(CoreAcceptanceTest, RejectFixedArrayElement) {
    rejects("reject/fixed_array_element.gloin", "element type mismatch");
}
TEST_F(CoreAcceptanceTest, RejectFixedArrayImmutable) {
    rejects("reject/fixed_array_immutable.gloin", "Cannot write");
}
TEST_F(CoreAcceptanceTest, RejectFixedArrayIndexType) {
    rejects("reject/fixed_array_index_type.gloin", "index must be an integer");
}
TEST_F(CoreAcceptanceTest, RejectRecursiveFixedArray) {
    rejects("reject/fixed_array_recursive.gloin", "Recursive by-value struct");
}
TEST_F(CoreAcceptanceTest, RejectFixedArraySize) {
    rejects("reject/fixed_array_size.gloin", "Invalid fixed-array type");
}
TEST_F(CoreAcceptanceTest, TrapFixedArrayBounds) {
    traps("trap/fixed_array_bounds.gloin");
}
TEST_F(CoreAcceptanceTest, TrapFixedArrayNegative) {
    traps("trap/fixed_array_negative.gloin");
}
TEST_F(CoreAcceptanceTest, TrapFixedArrayEmptyIndex) {
    traps("trap/fixed_array_empty_index.gloin");
}

TEST_F(CoreAcceptanceTest, FixedArrayBoundsTrapInNativeBuilds) {
    const auto executable = directory + "/array-bounds";
    const auto out = directory + "/array-bounds.stdout";
    const auto err = directory + "/array-bounds.stderr";
    const std::optional<llvm::StringRef> redirects[] = {std::nullopt, out, err};
    for (const auto *name : {"trap/fixed_array_bounds.gloin",
                             "trap/fixed_array_negative.gloin",
                             "trap/fixed_array_empty_index.gloin"}) {
        SCOPED_TRACE(name);
        for (const auto *optimization : {"-O0", "-O2"}) {
            SCOPED_TRACE(optimization);
            expect_success(invoke_raw({optimization, "-o", executable, fixture(name)}), "");
            std::string message;
            bool launch_failed = false;
            const int code = llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt,
                                                        redirects, 10, 0, &message, &launch_failed);
            EXPECT_FALSE(launch_failed) << message;
            EXPECT_LT(code, 0) << message;
            EXPECT_TRUE(message.find("Trace") != std::string::npos ||
                        message.find("Illegal instruction") != std::string::npos) << message;
            EXPECT_TRUE(read(out).empty());
            EXPECT_TRUE(read(err).empty());
        }
    }
}

TEST_F(CoreAcceptanceTest, RunArena) { runs("run/arena.gloin", "42"); }
TEST_F(CoreAcceptanceTest, RejectArenaTypeArgument) {
    rejects("reject/arena_value.gloin", "Expected expression");
}
TEST_F(CoreAcceptanceTest, TrapFreedArena) { traps("trap/arena_freed.gloin"); }

TEST_F(CoreAcceptanceTest, RunForwardCall) { runs("run/forward_call.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunControlFlow) { runs("run/control_flow.gloin", "3"); }

TEST_F(CoreAcceptanceTest, RunBases) { runs("run/bases.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunScalarI8) { runs("run/scalar_i8.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunScalarI16) { runs("run/scalar_i16.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunScalarI32) { runs("run/scalar_i32.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunScalarI64) { runs("run/scalar_i64.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunScalarU8) { runs("run/scalar_u8.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunScalarU16) { runs("run/scalar_u16.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunScalarU32) { runs("run/scalar_u32.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunScalarU64) { runs("run/scalar_u64.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunScalarInt) { runs("run/scalar_int.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunScalarUsize) { runs("run/scalar_usize.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunScalarF32) { runs("run/scalar_f32.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunScalarF64) { runs("run/scalar_f64.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunBoolVoid) { runs("run/bool_void.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunShortCircuit) { runs("run/short_circuit.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunRecursion) { runs("run/recursion.gloin", "120"); }

TEST_F(CoreAcceptanceTest, RunScopeInitialization) { runs("run/scope_initialization.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunNestedEarlyReturns) { runs("run/nested_early_returns.gloin", "21"); }

TEST_F(CoreAcceptanceTest, RunForComponents) { runs("run/for_components.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunBreak) { runs("run/break.gloin", "3"); }

TEST_F(CoreAcceptanceTest, RunContinue) { runs("run/continue.gloin", "8"); }

TEST_F(CoreAcceptanceTest, RunPrecedence) { runs("run/precedence.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunUtf8Comments) { runs("run/utf8_comments.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunNegativeResult) { runs("run/negative_result.gloin", "-1"); }

TEST_F(CoreAcceptanceTest, RunZeroResult) { runs("run/zero_result.gloin", "0"); }

TEST_F(CoreAcceptanceTest, RunMinimumResult) { runs("run/minimum_result.gloin", "-2147483648"); }

TEST_F(CoreAcceptanceTest, RunMaximumResult) { runs("run/maximum_result.gloin", "2147483647"); }

TEST_F(CoreAcceptanceTest, RejectCanonical01) {
    rejects("reject/canonical_01.gloin", "top-level function or constant");
}

TEST_F(CoreAcceptanceTest, RejectCanonical02) {
    rejects("reject/canonical_02.gloin", "top-level function or constant");
}

TEST_F(CoreAcceptanceTest, RejectCanonical03) {
    rejects("reject/canonical_03.gloin", "cannot be combined");
}

TEST_F(CoreAcceptanceTest, RejectCanonical04) {
    rejects("reject/canonical_04.gloin", "explicit binding type");
}

TEST_F(CoreAcceptanceTest, RejectCanonical05) {
    rejects("reject/canonical_05.gloin", "explicit parameter type");
}

TEST_F(CoreAcceptanceTest, RejectCanonical06) {
    rejects("reject/canonical_06.gloin", "explicit return type");
}

TEST_F(CoreAcceptanceTest, RejectCanonical07) { rejects("reject/canonical_07.gloin", "semicolon"); }

TEST_F(CoreAcceptanceTest, RejectCanonical08) { rejects("reject/canonical_08.gloin", "ASCII"); }

TEST_F(CoreAcceptanceTest, RejectCanonical09) {
    rejects("reject/canonical_09.gloin", "identifier");
}

TEST_F(CoreAcceptanceTest, RejectCanonical10) {
    rejects("reject/canonical_10.gloin", "Unknown or unsupported core type");
}

TEST_F(CoreAcceptanceTest, RejectCanonical11) {
    rejects("reject/canonical_11.gloin", "must be bool");
}

TEST_F(CoreAcceptanceTest, RejectImmutable) { rejects("reject/immutable.gloin", "immutable"); }

TEST_F(CoreAcceptanceTest, RejectUninitialized) {
    rejects("reject/uninitialized.gloin", "uninitialized");
}

TEST_F(CoreAcceptanceTest, RejectPartialInitialization) {
    rejects("reject/partial_initialization.gloin", "uninitialized");
}

TEST_F(CoreAcceptanceTest, RejectUnknownName) {
    rejects("reject/unknown_name.gloin", "Undefined variable");
}

TEST_F(CoreAcceptanceTest, RejectMixedWidths) {
    rejects("reject/mixed_widths.gloin", "Type mismatch");
}

TEST_F(CoreAcceptanceTest, RejectSignedness) {
    rejects("reject/signedness.gloin", "Type mismatch");
}

TEST_F(CoreAcceptanceTest, RejectLiteralRange) {
    rejects("reject/literal_range.gloin", "out of range");
}

TEST_F(CoreAcceptanceTest, RejectFloatRange) {
    rejects("reject/float_range.gloin", "out of range");
}

TEST_F(CoreAcceptanceTest, RejectFloatUnderflow) {
    rejects("reject/float_underflow.gloin", "underflows to zero");
}

TEST_F(CoreAcceptanceTest, RejectUnsignedNegative) {
    rejects("reject/unsigned_negative.gloin", "unsigned type");
}

TEST_F(CoreAcceptanceTest, RejectBoolArithmetic) {
    rejects("reject/bool_arithmetic.gloin", "Invalid binary operator");
}

TEST_F(CoreAcceptanceTest, RejectFloatRemainder) {
    rejects("reject/float_remainder.gloin", "Invalid binary operator");
}

TEST_F(CoreAcceptanceTest, RejectUnsignedNegation) {
    rejects("reject/unsigned_negation.gloin", "Invalid unary operator");
}

TEST_F(CoreAcceptanceTest, RejectScopeEscape) {
    rejects("reject/scope_escape.gloin", "Undefined variable");
}

TEST_F(CoreAcceptanceTest, RejectLoopScopeEscape) {
    rejects("reject/loop_scope_escape.gloin", "Undefined variable");
}

TEST_F(CoreAcceptanceTest, RejectConstantFailure) {
    rejects("reject/constant_failure.gloin", "zero");
}

TEST_F(CoreAcceptanceTest, RejectConstantRuntime) {
    rejects("reject/constant_runtime.gloin", "constant");
}

TEST_F(CoreAcceptanceTest, RejectCallArity) {
    rejects("reject/call_arity.gloin", "number of arguments");
}

TEST_F(CoreAcceptanceTest, RejectReturnType) {
    rejects("reject/return_type.gloin", "Return type mismatch");
}

TEST_F(CoreAcceptanceTest, RejectVoidValue) {
    rejects("reject/void_value.gloin", "void is only allowed");
}

TEST_F(CoreAcceptanceTest, RejectDuplicate) {
    rejects("reject/duplicate.gloin", "Duplicate declaration");
}

TEST_F(CoreAcceptanceTest, RejectChainedAssignment) {
    rejects("reject/chained_assignment.gloin", "Chained assignment");
}

TEST_F(CoreAcceptanceTest, RejectNumericCast) {
    rejects("reject/numeric_cast.gloin", "Expected i32 but got result<i32>");
}

TEST_F(CoreAcceptanceTest, RejectMalformedNumber) {
    rejects("reject/malformed_number.gloin", "literal");
}

TEST_F(CoreAcceptanceTest, RejectMissingReturn) {
    rejects("reject/missing_return.gloin", "without returning a value");
}

TEST_F(CoreAcceptanceTest, RejectParameterMutation) {
    rejects("reject/parameter_mutation.gloin", "immutable");
}

TEST_F(CoreAcceptanceTest, RejectUnreachable) {
    rejects("reject/unreachable.gloin", "Unreachable");
}

TEST_F(CoreAcceptanceTest, RejectBadEntry) { rejects("reject/bad_entry.gloin", "main"); }

TEST_F(CoreAcceptanceTest, RejectConstantCycle) {
    rejects("reject/constant_cycle.gloin", "Undefined constant");
}

TEST_F(CoreAcceptanceTest, RunsStrings) {
    runs("reject/deferred_strings.gloin", "42");
}

TEST_F(CoreAcceptanceTest, RejectDeferredCharacters) {
    rejects("reject/deferred_characters.gloin", "Character");
}

TEST_F(CoreAcceptanceTest, RejectPointerTypeMismatch) {
    rejects("reject/pointer_type_mismatch.gloin", "Type mismatch");
}

TEST_F(CoreAcceptanceTest, RejectNullReference) {
    rejects("reject/null_reference.gloin", "null requires");
}

TEST_F(CoreAcceptanceTest, RejectBracketArrayLiteral) {
    rejects("reject/deferred_array.gloin", "Array literals");
}

TEST_F(CoreAcceptanceTest, RejectDeferOperand) { rejects("reject/defer_operand.gloin", "defer requires"); }

TEST_F(CoreAcceptanceTest, RejectFunctionMember) {
    rejects("reject/function_member.gloin", "Function values");
}

TEST_F(CoreAcceptanceTest, RejectIndexNonArray) {
    rejects("reject/deferred_index.gloin", "Indexing requires a fixed array");
}

TEST_F(CoreAcceptanceTest, RejectDeferredSpawn) {
    rejects("reject/deferred_spawn.gloin", "spawnable");
}

TEST_F(CoreAcceptanceTest, RejectDeferredAwait) {
    rejects("reject/deferred_await.gloin", "await requires a deferred function");
}

TEST_F(CoreAcceptanceTest, RejectDeferredRun) { rejects("reject/deferred_run.gloin", "core"); }

TEST_F(CoreAcceptanceTest, RejectDeferredRange) {
    rejects("reject/deferred_range.gloin", "expression");
}

TEST_F(CoreAcceptanceTest, RejectBreakOutsideLoop) {
    rejects("reject/break_outside_loop.gloin", "break is only allowed inside a loop body");
}

TEST_F(CoreAcceptanceTest, RejectContinueOutsideLoop) {
    rejects("reject/continue_outside_loop.gloin", "continue is only allowed inside a loop body");
}

TEST_F(CoreAcceptanceTest, RejectDeferredBitwise) {
    rejects("reject/deferred_bitwise.gloin", "semicolon");
}

TEST_F(CoreAcceptanceTest, RejectDeferredShift) {
    rejects("reject/deferred_shift.gloin", "semicolon");
}

TEST_F(CoreAcceptanceTest, RejectDeferredCompound) {
    rejects("reject/deferred_compound.gloin", "semicolon");
}

TEST_F(CoreAcceptanceTest, RejectDeferredUnaryPlus) {
    rejects("reject/deferred_unary_plus.gloin", "expression");
}

TEST_F(CoreAcceptanceTest, RejectDeferredQuestion) {
    rejects("reject/deferred_question.gloin", "semicolon");
}

TEST_F(CoreAcceptanceTest, RejectSwitchFloatSubject) {
    rejects("reject/deferred_switch.gloin", "Unsupported switch subject");
}

TEST_F(CoreAcceptanceTest, RejectNonExhaustiveMatch) {
    rejects("reject/deferred_match.gloin", "require default");
}

TEST_F(CoreAcceptanceTest, StandardHelloWorld) {
    auto file = fixture("run/hello_world.gloin");
    expect_success(invoke({"--check", file}), "");
    expect_success(invoke({"--run", file}), "Hello World!\n");
}

TEST_F(CoreAcceptanceTest, RejectBareLocalImport) {
    rejects("reject/bare_local_import.gloin", "Unsupported module path");
}

TEST_F(CoreAcceptanceTest, RejectMissingPackageImport) {
    rejects("reject/missing_package_import.gloin", "Cannot load module '#package'");
}

TEST_F(CoreAcceptanceTest, RejectDeferredPackedStruct) {
    rejects("reject/deferred_packed_struct.gloin", "Packed structs");
}

TEST_F(CoreAcceptanceTest, RejectDeferredPacked) {
    rejects("reject/deferred_packed.gloin", "Packed structs");
}

TEST_F(CoreAcceptanceTest, RejectEnumPayload) {
    rejects("reject/enum_payload.gloin", "Expected ',' after enum variant");
}

TEST_F(CoreAcceptanceTest, RunGenericFunction) { runs("run/generic_function.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RejectDeferredExtern) {
    rejects("reject/deferred_extern.gloin", "top-level function or constant");
}

TEST_F(CoreAcceptanceTest, RejectBorrowedWorkerInputs) {
    rejects("reject/spawnable_borrow.gloin", "parameter can carry borrowed storage");
}

TEST_F(CoreAcceptanceTest, RejectDeferredDeferred) {
    rejects("reject/deferred_deferred.gloin", "must be scheduled");
}

TEST_F(CoreAcceptanceTest, RejectDeferredTypeI128) {
    rejects("reject/deferred_type_i128.gloin", "Unknown or unsupported core type");
}

TEST_F(CoreAcceptanceTest, RejectDeferredTypeU128) {
    rejects("reject/deferred_type_u128.gloin", "Unknown or unsupported core type");
}

TEST_F(CoreAcceptanceTest, RejectDeferredTypeF128) {
    rejects("reject/deferred_type_f128.gloin", "Unknown or unsupported core type");
}

TEST_F(CoreAcceptanceTest, RejectDeferredTypeChar) {
    rejects("reject/deferred_type_char.gloin", "Unknown or unsupported core type");
}

TEST_F(CoreAcceptanceTest, RejectInvalidTypeI65) {
    rejects("reject/invalid_type_i65.gloin", "Unknown or unsupported core type");
}

TEST_F(CoreAcceptanceTest, RejectDeferredTypeBeU128) {
    rejects("reject/deferred_type_be_u128.gloin", "Unknown or unsupported core type");
}

TEST_F(CoreAcceptanceTest, RejectDeferredTypeU16Be) {
    rejects("reject/deferred_type_u16_be.gloin", "Unknown or unsupported core type");
}

TEST_F(CoreAcceptanceTest, RejectUnimportedArena) {
    rejects("reject/unimported_arena.gloin", "Unknown or unsupported core type");
}

TEST_F(CoreAcceptanceTest, RejectDeferredTypeResult) {
    rejects("reject/deferred_type_Result.gloin", "Unknown or unsupported core type");
}

TEST_F(CoreAcceptanceTest, RejectDeferredTypeDeferred) {
    rejects("reject/deferred_type_Deferred.gloin", "Unknown or unsupported core type");
}

TEST_F(CoreAcceptanceTest, RejectDeferredTypeSpawn) {
    rejects("reject/deferred_type_Spawn.gloin", "Unknown or unsupported core type");
}

TEST_F(CoreAcceptanceTest, TrapOverflowI8) { traps("trap/overflow_i8.gloin"); }

TEST_F(CoreAcceptanceTest, TrapOverflowI16) { traps("trap/overflow_i16.gloin"); }

TEST_F(CoreAcceptanceTest, TrapOverflowI32) { traps("trap/overflow_i32.gloin"); }

TEST_F(CoreAcceptanceTest, TrapOverflowI64) { traps("trap/overflow_i64.gloin"); }

TEST_F(CoreAcceptanceTest, TrapOverflowU8) { traps("trap/overflow_u8.gloin"); }

TEST_F(CoreAcceptanceTest, TrapOverflowU16) { traps("trap/overflow_u16.gloin"); }

TEST_F(CoreAcceptanceTest, TrapOverflowU32) { traps("trap/overflow_u32.gloin"); }

TEST_F(CoreAcceptanceTest, TrapOverflowU64) { traps("trap/overflow_u64.gloin"); }

TEST_F(CoreAcceptanceTest, TrapDivisionZero) { traps("trap/division_zero.gloin"); }

TEST_F(CoreAcceptanceTest, TrapSignedRemainder) { traps("trap/signed_remainder.gloin"); }

TEST_F(CoreAcceptanceTest, TrapDivisionZeroF32) { traps("trap/division_zero_f32.gloin"); }

TEST_F(CoreAcceptanceTest, TrapOverflowF32) { traps("trap/overflow_f32.gloin"); }

TEST_F(CoreAcceptanceTest, TrapDivisionZeroF64) { traps("trap/division_zero_f64.gloin"); }

TEST_F(CoreAcceptanceTest, TrapOverflowF64) { traps("trap/overflow_f64.gloin"); }

TEST_F(CoreAcceptanceTest, RunOrdinaryStruct) { runs("run/ordinary_struct.gloin", "42"); }

TEST_F(CoreAcceptanceTest, RunPointers) { runs("run/pointers.gloin", "100"); }
TEST_F(CoreAcceptanceTest, TrapNullDereference) { traps("trap/null_dereference.gloin"); }
TEST_F(CoreAcceptanceTest, RunMethods) { runs("run/methods.gloin", "42"); }
TEST_F(CoreAcceptanceTest, RejectMethodReceiver) { rejects("reject/method_receiver.gloin", "receiver"); }
TEST_F(CoreAcceptanceTest, TrapNullMethod) { traps("trap/null_method.gloin"); }
TEST_F(CoreAcceptanceTest, RunDefer) { runs("run/defer.gloin", "42"); }
TEST_F(CoreAcceptanceTest, TrapDeferCleanup) { traps("trap/defer_cleanup.gloin"); }

TEST_F(CoreAcceptanceTest, RunLocalModule) { runs("run/local_module.gloin", "25"); }
TEST_F(CoreAcceptanceTest, RunModuleAsRoot) { runs("modules/utils.gloin", "25"); }
TEST_F(CoreAcceptanceTest, RejectPrivateModuleMember) {
    rejects("reject/private_module_member.gloin", "Unknown or private member");
}

TEST_F(CoreAcceptanceTest, StandardLibraryConversions) {
    const auto file = fixture("run/standard_library.gloin");
    expect_success(invoke({"--check", file}), "");
    expect_success(invoke({file}), "42\n");
}
TEST_F(CoreAcceptanceTest, RejectImplicitStandardResult) {
    rejects("reject/standard_result_type.gloin", "Type mismatch");
}
TEST_F(CoreAcceptanceTest, TrapFormattingWithFreedArena) { traps("trap/format_freed.gloin"); }

TEST_F(CoreAcceptanceTest, SpawnableDeclarationsAreCheckedOnSynchronousCalls) {
    const auto file = fixture("run/spawnable.gloin");
    auto ir = invoke({"--emit-ir", file});
    ASSERT_EQ(ir.status, 0) << ir.err;
    EXPECT_NE(ir.out.find("gloin.spawnable"), std::string::npos);
    expect_run(invoke({file}), 42);
    for (const auto *mode : {"-O0", "-O2"}) {
        const auto executable = directory + "/spawnable";
        auto built = invoke_raw({mode, "-o", executable, file});
        ASSERT_EQ(built.status, 0) << built.err;
        EXPECT_EQ(llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt, {}, 30), 42);
    }
    auto unsafe = source(R"(import "@std";
        def helper<T>(x: T) -> T { std.println("ambient output"); return x; }
        def spawnable worker() -> i32 { return helper<i32>(3); })");
    expect_error(invoke({"--check", unsafe}), 1, "worker -> helper<i32> -> println");
}

TEST_F(CoreAcceptanceTest, NamedThreadOwnershipFollowsLaunchAndJoinPaths) {
    const std::string prelude = R"(import "@threads";
        def spawnable work(n: i32) -> result<i32> {
            if n < 0 { return error("negative"); }
            return n;
        }
        def main() -> i32 { return collect_worker(true); }
        def collect_worker(choose: bool) -> i32 {
            def started: result<threads.Thread<i32>> = spawn work(42);
        )";
    const std::string success = "if started.erroneous { return 1; } ";
    const std::string transfer = "def job: threads.Thread<i32> = started.value; ";
    const std::string collect = "def answer: result<i32> = job.join(); "
                                "if answer.erroneous { return 2; } ";
    const auto file = source(prelude + success + transfer + collect + "return answer.value; }");
    expect_success(invoke({"--check", file}), "");
    auto ir = invoke({"--emit-ir", file});
    ASSERT_EQ(ir.status, 0) << ir.err;
    EXPECT_NE(ir.out.find("!gloin.result<!gloin.spawn<i32>>"), std::string::npos);
    EXPECT_NE(ir.out.find("\"gloin.join\""), std::string::npos);
    expect_run(invoke({file}), 42);

    auto reject = [&](const std::string &body, const std::string &reason) {
        SCOPED_TRACE(body);
        expect_error(invoke({"--check", source(prelude + body + "return 0; }")}), 1, reason);
    };
    reject(success, "must be joined");
    reject(success + transfer + "if choose { return 2; } " + collect, "must be joined");
    reject(success + transfer + "def twin: threads.Thread<i32> = started.value; " + collect,
           "untransferred handle");
    reject(success + transfer + collect +
               "def again: result<i32> = job.join(); "
               "if again.erroneous { return 3; } ",
           "already been joined");
    reject(success + transfer + "def twin: threads.Thread<i32> = job; ", "immutable local");
    reject("def copy: result<threads.Thread<i32>> = started; ", "initialized by spawn");
    reject(success + transfer + "while choose { " + collect + " } ", "joined");
    reject(success + transfer + "defer job.join(); ", "deferred result");
    reject(success + transfer + "&job; ", "ownership cannot be copied");
    auto branches =
        source(prelude + "if !started.erroneous { " + transfer + "if choose { " + collect +
               "return answer.value; } else { " + collect + "return answer.value; } } return 1; }");
    expect_success(invoke({"--check", branches}), "");

    const std::string loop = R"(import "@threads";
        def spawnable work(n: i32) -> i32 { return n; }
        def main() -> i32 {
            for def mut i: i32 = 0; i < 4; i = i + 1 {
                def started: result<threads.Thread<i32>> = spawn work(i);
                if started.erroneous { break; }
        )";
    const std::string finish = " } return 0; }";
    expect_success(invoke({"--check", source(loop + transfer + collect + "continue;" + finish)}),
                   "");
    for (const auto *edge : {"break;", "continue;"})
        expect_error(invoke({"--check", source(loop + transfer + edge + finish)}), 1,
                     "must be joined");
}

TEST_F(CoreAcceptanceTest, ThreadJoinPreservesOrdinaryAndVoidCompletionTypes) {
    for (const auto &type : {std::string("i32"), std::string("void")}) {
        const std::string body = type == "void" ? "return;" : "return 7;";
        const auto program =
            source("import \"@threads\"; def spawnable work() -> " + type + " { " + body +
                   " } def main() -> i32 { def r: result<threads.Thread<" + type +
                   ">> = spawn work(); if r.erroneous { return 1; } def t: threads.Thread<" + type +
                   "> = r.value; def answer: result<" + type +
                   "> = t.join(); if answer.erroneous { return 2; } return 0; }");
        expect_run(invoke({program}), 0);
    }
}

TEST_F(CoreAcceptanceTest, WorkerFrameOwnsPackedFieldsPaddingAndFallibleCompletion) {
    auto program = fixture("run/worker_frame.gloin");
    expect_run(invoke({program}), 42);
    for (auto optimization : {"-O0", "-O2"}) {
        auto executable = directory + "/worker-frame";
        auto built = invoke_raw({optimization, "-o", executable, program});
        ASSERT_EQ(built.status, 0) << built.err;
        EXPECT_EQ(llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt, {}, 30), 42);
    }
}

TEST_F(CoreAcceptanceTest, AllWorkerSlotsCanBeReusedAfterCapacityFailure) {
    auto program = fixture("run/worker_capacity.gloin");
    expect_run(invoke({program}), 42);
    auto executable = directory + "/worker-capacity";
    auto built = invoke_raw({"-O2", "-o", executable, program});
    ASSERT_EQ(built.status, 0) << built.err;
    EXPECT_EQ(llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt, {}, 30), 42);
}

TEST_F(CoreAcceptanceTest, FixedWorkerSlotTransfersOwnEachSuccessfulLaunch) {
    const std::string prefix = R"(import "@threads";
        def spawnable work() -> i32 { return 42; }
        def main() -> i32 {
            def mut jobs: [threads.Thread<i32>; 2] = zeroed;
            def started: result<threads.Thread<i32>> = spawn work();
            if started.erroneous { return 1; }
        )";
    const std::string put = "jobs[1] = started.value; ";
    const std::string join = "def answer: result<i32> = jobs[1].join(); "
                             "if answer.erroneous { return 2; } ";
    auto file = source(prefix + put + join + "return answer.value; }");
    expect_run(invoke({file}), 42);
    auto executable = directory + "/worker-slot";
    for (auto mode : {"-O0", "-O2"}) {
        ASSERT_EQ(invoke_raw({mode, "-o", executable, file}).status, 0);
        EXPECT_EQ(llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt, {}, 30), 42);
    }
    auto reject = [&](std::string body, const char *reason) {
        SCOPED_TRACE(body);
        expect_error(invoke({"--check", source(prefix + body + " return 0; }")}), 1, reason);
    };
    reject(put, "must be joined");
    reject(put + "jobs[0] = jobs[1];", "fresh successful launch");
    reject(put + "&jobs[1];", "ownership cannot be copied");
    reject(put + "def copy: [threads.Thread<i32>; 2] = jobs;", "initialized with zeroed");
    reject(put + "def alias: [const i32] = jobs[0..1];", "ownership cannot be copied");
    reject(put + "def other: result<i32> = jobs[0].join(); if other.erroneous { return 1; }",
           "must be live");
    reject(put + join + "def again: result<i32> = jobs[1].join(); if again.erroneous { return 1; }",
           "must be live");
    reject("jobs[2] = started.value;" + join, "in bounds");
}

TEST_F(CoreAcceptanceTest, CountedWorkerSlotsDrainEverySuccessfulPrefix) {
    const auto file = fixture("run/worker_slot_batch.gloin");
    expect_run(invoke({file}), 42);
    for (auto mode : {"-O0", "-O2"}) {
        const auto executable = directory + "/worker-batch";
        auto built = invoke_raw({mode, "-o", executable, file});
        ASSERT_EQ(built.status, 0) << built.err;
        EXPECT_EQ(llvm::sys::ExecuteAndWait(executable, {executable}, std::nullopt, {}, 30), 42);
    }

    auto reject = [&](std::string_view original, std::string_view replacement, const char *reason) {
        auto program = read(file);
        auto position = program.find(original);
        ASSERT_NE(position, std::string::npos) << original;
        program.replace(position, original.size(), replacement);
        program += "\ndef clear(n: &i32) -> void { *n = 0; }";
        SCOPED_TRACE(replacement);
        expect_error(invoke({"--check", source(program)}), 1, reason);
    };
    reject("break;", "return -1;", "must be joined");
    reject("workers[i] =", "workers[0] =", "overwrite live thread slot");
    reject("workers[i].join()", "workers[0].join()", "must be live");
    reject("workers[i] =", "def alias: &i32 = &i; *alias = 0; workers[i] =", "overwrite live thread slot");
    reject("workers[i] =", "clear(&i); workers[i] =", "provably in bounds");
    reject("count = count + 1;", "count = count + 0;", "must be joined");
    reject("i < count;", "i < 4;", "must be live");
    reject("continue;", "return -1;", "must be joined");
}

TEST_F(CoreAcceptanceTest, WorkerSlotsMustBeEmptyAtLexicalScopeExits) {
    const std::string start = R"(import "@threads";
        def spawnable work() -> void { return; }
        def main() -> i32 {
          for def mut i: i32 = 0; i < 2; i = i + 1 {
            def mut slots: [threads.Thread<void>; 1] = zeroed;
            def r: result<threads.Thread<void>> = spawn work();
            if r.erroneous { break; }
            slots[0] = r.value;
    )";
    const std::string join = "def done: result<void> = slots[0].join(); "
                             "if done.erroneous { return 1; } ";
    for (auto edge : {"break;", "continue;", ""}) {
        SCOPED_TRACE(edge);
        // The loop after the scope never returns. Reject losing a live slot
        // at the scope boundary itself, independently of function return.
        auto finish = std::string(edge) + " } while true {} return 0; }";
        expect_error(invoke({"--check", source(start + finish)}), 1, "worker_slots_end");
        expect_success(invoke({"--check", source(start + join + finish)}), "");
    }
}
