#include "deferred_lowering.h"
#include "deferred_abi.h"
#include "dialect/GloinDialect.h"
#include "mlir/Analysis/Liveness.h"
#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/RegionGraphTraits.h"
#include "stdlib_runtime.h"
#include "target_layout.h"
#include "task_lowering_utils.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SCCIterator.h"
#include <cstddef>

using namespace mlir;
namespace {
using namespace gloin;

bool named(Type type, StringRef name) {
    auto record = dyn_cast<GloinStructType>(type);
    return record && record.getName().split('#').first == name;
}

Type payload(func::FuncOp fn) {
    auto signature = fn.getFunctionType();
    if (!signature.getNumResults())
        return NoneType::get(fn.getContext());
    auto ret = signature.getResult(0);
    if (auto result = dyn_cast<GloinResultType>(ret))
        return result.getValueType();
    return ret;
}

bool copyable(Type type, ModuleOp module, llvm::SmallDenseSet<Type> &ancestors) {
    if (isa<IntegerType, FloatType, NoneType, GloinIntegerType, GloinEnumType>(type))
        return true;
    if (auto array = dyn_cast<GloinArrayType>(type))
        return copyable(array.getElement(), module, ancestors);
    if (auto array = dyn_cast<GloinPackedArrayType>(type))
        return copyable(array.getElement(), module, ancestors);
    auto record = dyn_cast<GloinStructType>(type);
    if (!record || !ancestors.insert(type).second)
        return false;
    auto definition = module.lookupSymbol<StructDefinitionOp>(record.getName());
    bool safe = definition && llvm::all_of(definition.getFieldSourceTypes(), [&](Attribute field) {
                    return copyable(cast<TypeAttr>(field).getValue(), module, ancestors);
                });
    ancestors.erase(type);
    return safe;
}

bool after(Operation *wait, OpOperand &use) {
    auto *ancestor = wait->getBlock()->findAncestorOpInBlock(*use.getOwner());
    return !ancestor || (ancestor != wait && wait->isBeforeInBlock(ancestor));
}
struct DeferredFrame {
    SmallVector<Operation *> waits;
    SmallVector<TaskDeferOp> defers;
    llvm::SmallDenseSet<Operation *> repeated;
    llvm::SmallDenseSet<Operation *> frame_io;
    bool snapshot = false;
    SmallVector<StackAllocOp> resume_allocations;
    SmallVector<Value> frame_values;
};

// A slice consumed by I/O is dead at suspension. Only its private backing
// array may survive. Follow representation bridges, never a call or store.
bool ioView(Operation *op) {
    if (isa<SuspendWriteOp, SuspendReadIntoOp>(op))
        return true;
    return isa<ToLayoutOp, FromLayoutOp, SliceFromArrayOp>(op) &&
           llvm::all_of(op->getUsers(), ioView);
}

bool privateStorage(Value address) {
    for (auto &use : address.getUses()) {
        auto *op = use.getOwner();
        if (isa<LoadOp>(op) || (isa<StoreOp>(op) && use.getOperandNumber() == 1) || ioView(op))
            continue;
        if (isa<ArrayElementAddressOp, FieldAddressOp>(op) && use.getOperandNumber() == 0 &&
            privateStorage(op->getResult(0)))
            continue;
        return false;
    }
    return true;
}

// A mutable array projected as a read-only write source has a capability
// conversion through its LLVM layout. Do not follow arbitrary pointers.
StackAllocOp privateArray(Value bytes) {
    auto range = bytes.getDefiningOp<SliceFromArrayOp>();
    if (!range)
        return {};
    Value base = range.getBase();
    if (auto cast = base.getDefiningOp<FromLayoutOp>()) {
        auto layout = cast.getValue().getDefiningOp<ToLayoutOp>();
        if (!layout)
            return {};
        base = layout.getSourceValue();
    }
    auto allocation = base.getDefiningOp<StackAllocOp>();
    if (!allocation || allocation.getElementType() != range.getArrayType() || !privateStorage(base))
        return {};
    return allocation;
}

// I/O replies own their payloads and the driver uses static error messages. Do not
// extend this exception to arbitrary results, which may contain borrowed data.
bool ownedReply(Value v) {
    if (auto payload = v.getDefiningOp<ResultValueOp>())
        v = payload.getOutcome();
    return isa_and_nonnull<SuspendReadOp, SuspendReadIntoOp, SuspendWriteOp>(v.getDefiningOp());
}

// The resume edge bypasses definitions that ran on the previous native stack.
// Keep live scalar values and private, transfer-safe local storage in the frame.
// Captured function arguments already have stable executor-owned storage.
LogicalResult inspectCFG(func::FuncOp fn, DeferredFrame &plan) {
    Liveness analysis(fn);
    // Take the union before splitting any blocks. A value live across several
    // sites has one field, ordered by definition rather than hash-table order.
    llvm::DenseMap<Value, Operation *> across;
    llvm::SmallDenseSet<Value> buffers;
    for (auto wait : plan.waits) {
        if (isa<SuspendReadIntoOp, SuspendWriteOp>(wait)) {
            // The array must outlive the native step even when its last
            // source-level use is the operation that may have to wait.
            if (auto array = privateArray(wait->getOperand(1))) {
                buffers.insert(array.getAddress());
                plan.frame_io.insert(wait);
            } else if (isa<SuspendReadIntoOp>(wait)) {
                return wait->emitOpError("requires a slice of a private local byte array");
            } else {
                plan.snapshot = true;
            }
        }
        auto *info = analysis.getLiveness(wait->getBlock());
        for (auto v : info->currentlyLiveValues(wait)) {
            if (v == wait->getResult(0) || (!info->isLiveOut(v) && analysis.isDeadAfter(v, wait)))
                continue;
            // A mutable array can have one shared layout address used to
            // produce fresh read-only slices on each trip through a loop.
            // Keep the private array itself, never a native stack address.
            if (auto cast = v.getDefiningOp<ToLayoutOp>();
                cast && cast.getSourceValue().getDefiningOp<StackAllocOp>())
                v = cast.getSourceValue();
            across[v] = wait;
        }
    }
    auto check = [&](Value v) -> LogicalResult {
        if (buffers.contains(v)) {
            plan.frame_values.push_back(v);
            return success();
        }
        auto wait = across.lookup(v);
        if (!wait)
            return success();
        if (auto allocation = v.getDefiningOp<StackAllocOp>()) {
            // Hoisted scratch may start on the first resume stack only if it
            // crosses no later site. The last site in walk order is in across.
            if (wait == plan.waits.front() && wait->getBlock() == &fn.front() &&
                llvm::all_of(v.getUses(), [&](OpOperand &use) {
                    return after(wait, use) ||
                           (isa<ToLayoutOp>(use.getOwner()) && use.getOwner()->use_empty());
                })) {
                plan.resume_allocations.push_back(allocation);
                return success();
            }
            llvm::SmallDenseSet<Type> seen;
            if (copyable(allocation.getSourceType(), fn->getParentOfType<ModuleOp>(), seen) &&
                privateStorage(v)) {
                plan.frame_values.push_back(v);
                return success();
            }
        } else if (isa<IntegerType, FloatType>(v.getType()) || ownedReply(v)) {
            plan.frame_values.push_back(v);
            return success();
        }
        return wait->emitOpError("unsupported value or borrowed storage live across suspension");
    };
    for (auto &block : fn.getBody()) {
        if (&block != &fn.front())
            for (auto arg : block.getArguments())
                if (failed(check(arg)))
                    return failure();
        for (auto &op : block)
            for (auto v : op.getResults())
                if (failed(check(v)))
                    return failure();
    }
    return success();
}

LogicalResult inspect(func::FuncOp fn, DeferredFrame &plan) {
    auto module = fn->getParentOfType<ModuleOp>();
    llvm::SmallDenseSet<Type> ancestors;
    auto copied = [&](Type type) { return copyable(type, module, ancestors); };
    if (!fn->hasAttrOfType<UnitAttr>("gloin.deferred") || fn.isExternal() ||
        fn.getFunctionType().getNumResults() > 1 || fn->hasAttr("gloin.spawnable") ||
        fn.getName() == "main" || !llvm::all_of(fn.getFunctionType().getInputs(), copied) ||
        !copied(payload(fn)))
        return fn.emitOpError("invalid deferred signature or borrowed storage");
    auto waits = fn.walk([&](Operation *op) -> WalkResult {
        if (isa<SpawnOp, WorkerSlotsOp, ScheduleOp, DeferOp>(op))
            return op->emitOpError("requires a checked task operation without nested launches");
        if (auto registration = dyn_cast<TaskDeferOp>(op))
            plan.defers.push_back(registration);
        if (!isa<SuspendReadOp, SuspendReadIntoOp, SuspendWriteOp>(op))
            return WalkResult::advance();
        if (op->getParentRegion() != &fn.getBody())
            return op->emitOpError("suspend requires a block in the deferred control-flow graph");
        plan.waits.push_back(op);
        return WalkResult::advance();
    });
    if (waits.wasInterrupted())
        return failure();
    if (!plan.defers.empty()) {
        // A single saved record is sufficient only for sites outside a cycle.
        for (auto it = llvm::scc_begin(&fn.getBody()); !it.isAtEnd(); ++it)
            if (it.hasCycle())
                for (auto *block : *it)
                    for (auto op : block->getOps<TaskDeferOp>())
                        plan.repeated.insert(op);
    }
    return plan.waits.empty() ? success() : inspectCFG(fn, plan);
}
} // namespace

LogicalResult gloin::TaskDeferOp::verify() {
    auto caller = dyn_cast_or_null<func::FuncOp>((*this)->getParentOp());
    auto module = (*this)->getParentOfType<ModuleOp>();
    auto target = module ? module.lookupSymbol<func::FuncOp>(getCallee()) : func::FuncOp{};
    if (!caller || !caller->hasAttrOfType<UnitAttr>("gloin.deferred") || !target ||
        target.isExternal() || target->hasAttr("gloin.deferred") ||
        target->hasAttr("gloin.spawnable") ||
        !llvm::equal(target.getArgumentTypes(), getCaptures().getTypes()) ||
        llvm::any_of(target.getResultTypes(), [](Type type) { return isa<GloinResultType>(type); }))
        return emitOpError("requires a synchronous callee with matching captures and no result<T>");
    auto layouts = target->getAttrOfType<ArrayAttr>("gloin.layout_inputs");
    if (!layouts || layouts.size() != getCaptures().size())
        return emitOpError("requires the checked capture layout");
    llvm::SmallDenseSet<Type> seen;
    for (auto [v, attr] : llvm::zip(getCaptures(), layouts)) {
        auto layout = dyn_cast<TypeAttr>(attr);
        if (!layout || !matchesSourceStorage(*this, v.getType(), layout.getValue()))
            return emitOpError("capture layout disagrees with the source type");
        if (copyable(v.getType(), module, seen))
            continue;
        auto text = v.getDefiningOp<StringLiteralOp>();
        auto gep = text ? text.getData().getDefiningOp<LLVM::GEPOp>() : LLVM::GEPOp{};
        auto address = gep ? gep.getBase().getDefiningOp<LLVM::AddressOfOp>() : LLVM::AddressOfOp{};
        auto global = address ? module.lookupSymbol<LLVM::GlobalOp>(address.getGlobalName())
                              : LLVM::GlobalOp{};
        if (!global || !global.getConstant())
            return emitOpError("cannot capture borrowed storage in task cleanup");
    }
    return success();
}

LogicalResult gloin::ScheduleOp::verify() {
    auto module = (*this)->getParentOfType<ModuleOp>();
    auto fn = module ? module.lookupSymbol<func::FuncOp>(getCallee()) : func::FuncOp{};
    auto ptr = getExecutor().getType();
    auto h = dyn_cast<GloinDeferredType>(getHandle().getType().getValueType());
    if (!fn || !fn->hasAttrOfType<UnitAttr>("gloin.deferred") || !h ||
        !isa_and_nonnull<func::FuncOp>((*this)->getParentOp()) || !(*this)->getNextNode() ||
        !named(ptr.getPointee(), "task.Executor") || ptr.getNullable() || !ptr.getReadOnly() ||
        !llvm::equal(fn.getFunctionType().getInputs(), getInputs().getTypes()) ||
        fn.getFunctionType().getNumResults() > 1 || h.getValueType() != payload(fn))
        return emitOpError("requires a bounded executor and the exact deferred signature");
    return success();
}
LogicalResult gloin::CancelOp::verify() {
    auto take = getHandle().getDefiningOp<ResultValueOp>();
    auto launch = take ? take.getOutcome().getDefiningOp<ScheduleOp>() : ScheduleOp{};
    if (!launch || launch.getExecutor() != getExecutor())
        return emitOpError("requires cancellation on the scheduling executor");
    return success();
}
LogicalResult gloin::CollectOp::verify() {
    auto take = getHandle().getDefiningOp<ResultValueOp>();
    auto launch = take ? take.getOutcome().getDefiningOp<ScheduleOp>() : ScheduleOp{};
    if (!launch || launch.getExecutor() != getExecutor() ||
        getResult().getType().getValueType() != getHandle().getType().getValueType() ||
        !matchesSourceStorage(*this, getResult().getType(), getLayoutType()))
        return emitOpError(
            "requires collection on the scheduling executor with the original payload");
    return success();
}
namespace {
bool checkedEndpoint(Operation *op, Type key, Type deadline) {
    auto fn = op->getParentOfType<func::FuncOp>();
    auto ctx = op->getContext();
    auto instant = LLVM::LLVMStructType::getLiteral(ctx, {IntegerType::get(ctx, 64)});
    auto limit = LLVM::LLVMStructType::getLiteral(ctx, {instant, instant});
    return fn && fn->hasAttrOfType<UnitAttr>("gloin.deferred") && named(key, "net.ConnectionKey") &&
           named(deadline, "time.Deadline") && matchesSourceStorage(op, key, instant) &&
           matchesSourceStorage(op, deadline, limit);
}
} // namespace

LogicalResult gloin::SuspendReadOp::verify() {
    auto ctx = getContext();
    auto bytes = LLVM::LLVMArrayType::get(IntegerType::get(ctx, 8), tasks::io_capacity);
    auto chunk = LLVM::LLVMStructType::getLiteral(ctx, {IntegerType::get(ctx, 64), bytes});
    auto payload = getReply().getType().getValueType();
    if (!checkedEndpoint(*this, getConnection().getType(), getDeadline().getType()) ||
        !named(payload, "net.ReadChunk") || !matchesSourceStorage(*this, payload, chunk))
        return emitOpError(
            "requires a checked connection, deadline and owned read chunk in a deferred body");
    return success();
}

LogicalResult gloin::SuspendReadIntoOp::verify() {
    auto ctx = getContext();
    auto bytes = GloinSliceType::get(ctx, IntegerType::get(ctx, 8), false);
    auto outcome = LLVM::LLVMStructType::getLiteral(
        ctx, {IntegerType::get(ctx, 32), IntegerType::get(ctx, 64)});
    auto payload = getReply().getType().getValueType();
    if (!checkedEndpoint(*this, getConnection().getType(), getDeadline().getType()) ||
        getBytes().getType() != bytes || !getBytes().getDefiningOp<SliceFromArrayOp>() ||
        !named(payload, "net.ReadOutcome") || !matchesSourceStorage(*this, payload, outcome))
        return emitOpError("requires a checked connection, mutable byte array range, deadline and "
                           "read outcome in a deferred body");
    return success();
}

LogicalResult gloin::SuspendWriteOp::verify() {
    auto ctx = getContext();
    auto bytes = GloinSliceType::get(ctx, IntegerType::get(ctx, 8), true);
    auto outcome = LLVM::LLVMStructType::getLiteral(
        ctx, {IntegerType::get(ctx, 1), IntegerType::get(ctx, 64)});
    auto payload = getReply().getType().getValueType();
    if (!checkedEndpoint(*this, getConnection().getType(), getDeadline().getType()) ||
        getBytes().getType() != bytes || !named(payload, "net.WriteOutcome") ||
        !matchesSourceStorage(*this, payload, outcome))
        return emitOpError("requires a checked connection, byte slice, deadline and write outcome "
                           "in a deferred body");
    return success();
}

LogicalResult gloin::tasks::verify(ModuleOp module) {
    for (auto fn : module.getOps<func::FuncOp>()) {
        if (!fn->hasAttr("gloin.deferred"))
            continue;
        DeferredFrame plan;
        if (failed(inspect(fn, plan)))
            return failure();
        auto uses = SymbolTable::getSymbolUses(fn, module);
        if (!uses)
            return fn.emitOpError("cannot establish deferred entry uses");
        for (const auto &use : *uses)
            if (!isa<ScheduleOp>(use.getUser()))
                return use.getUser()->emitOpError("a deferred entry must be scheduled");
    }
    return success();
}

namespace {
using namespace gloin::task_lowering;
using namespace gloin::tasks;

struct Adapter {
    LLVM::LLVMFuncOp step;
    LLVM::LLVMStructType arguments, saved, completion;
};

LLVM::LLVMStructType record(OpBuilder &b, ArrayRef<Type> fields) {
    return LLVM::LLVMStructType::getLiteral(b.getContext(), fields);
}

LLVM::LLVMFuncOp runtime(ModuleOp module, StringRef name);

struct CleanupSite {
    TaskDeferOp op;
    func::FuncOp target;
    LLVM::LLVMStructType entry;
    size_t field;    // Zero for a site inside a cycle.
    uint64_t charge; // Extra aligned bytes per dynamic registration.
};

// The executor clears the saved region on every admission. A null head also
// covers cancellation before the first instruction and paths skipping a site.
FailureOr<LLVM::LLVMStructType> cleanupLayout(OpBuilder &b, ModuleOp module,
                                              const DeferredFrame &plan,
                                              const llvm::DataLayout &layout,
                                              SmallVectorImpl<CleanupSite> &sites) {
    auto ptr = LLVM::LLVMPointerType::get(b.getContext());
    SmallVector<Type> log{ptr};
    for (auto site : plan.defers) {
        auto target = module.lookupSymbol<func::FuncOp>(site.getCallee());
        SmallVector<Type> fields{ptr, b.getI32Type()};
        for (auto attr : target->getAttrOfType<ArrayAttr>("gloin.layout_inputs"))
            fields.push_back(cast<TypeAttr>(attr).getValue());
        auto entry = record(b, fields);
        if (!plan.repeated.contains(site)) {
            sites.push_back({site, target, entry, log.size(), 0});
            log.push_back(entry);
            continue;
        }
        auto measured = measure_type_layout(entry, layout);
        if (!measured) {
            site.emitError(llvm::toString(measured.takeError()));
            return failure();
        }
        constexpr auto alignment = alignof(std::max_align_t);
        if (measured->alignment > alignment || measured->size > UINT64_MAX - (alignment - 1)) {
            site.emitError("unsupported task cleanup layout");
            return failure();
        }
        sites.push_back({site, target, entry, 0, llvm::alignTo(measured->size, alignment)});
    }
    return record(b, log);
}

void storeFailure(OpBuilder &b, Location loc, LLVM::LLVMStructType completion, Value out,
                  Value detail) {
    Value failed = b.create<LLVM::ZeroOp>(loc, completion);
    failed = b.create<LLVM::InsertValueOp>(
        loc, failed, b.create<LLVM::ConstantOp>(loc, b.getI1Type(), 1), ArrayRef<int64_t>{0});
    failed = b.create<LLVM::InsertValueOp>(
        loc, failed, detail,
        ArrayRef<int64_t>{static_cast<int64_t>(completion.getBody().size() - 1)});
    b.create<LLVM::StoreOp>(loc, failed, out);
}

Value fieldAddress(OpBuilder &b, Location loc, Type layout, Value base, size_t index) {
    return b.create<LLVM::GEPOp>(loc, base.getType(), layout, base,
                                 ArrayRef<LLVM::GEPArg>{0, static_cast<int32_t>(index)});
}

// Only terminal edges reach this loop. In particular a step returning an I/O
// request must leave the log intact until the task resumes or is cancelled.
LogicalResult lowerCleanups(OpBuilder &b, Block *dispatch, Block *cleanup,
                            LLVM::LLVMStructType saved, size_t field, ArrayRef<CleanupSite> sites,
                            LLVM::LLVMStructType completion) {
    auto loc = dispatch->getParentOp()->getLoc();
    auto *body = dispatch->getParent();
    auto layout = cast<LLVM::LLVMStructType>(saved.getBody()[field]);
    b.setInsertionPointToEnd(dispatch);
    Value log = fieldAddress(b, loc, saved, dispatch->getArgument(2), field);
    auto head = fieldAddress(b, loc, layout, log, 0);
    auto ptr = head.getType();
    auto header = record(b, {ptr, b.getI32Type()});
    auto receipt = record(b, {b.getI1Type(), ptr, completion.getBody().back()});
    LLVM::LLVMFuncOp allocate, release;
    Value scratch;
    if (llvm::any_of(sites, [](const auto &site) { return site.charge != 0; })) {
        auto module = dispatch->getParentOp()->getParentOfType<ModuleOp>();
        allocate = runtime(module, defer_alloc_name);
        release = runtime(module, defer_free_name);
        if (!allocate || !release)
            return failure();
        scratch = b.create<LLVM::AllocaOp>(loc, ptr, receipt, integer(b, loc, 1), 0);
    }
    auto *select = new Block();
    auto *done = new Block();
    auto *invalid = new Block();
    body->push_back(select);
    body->push_back(done);
    body->push_back(invalid);
    b.setInsertionPointToEnd(cleanup);
    auto node = b.create<LLVM::LoadOp>(loc, ptr, head);
    auto empty = b.create<LLVM::ICmpOp>(loc, LLVM::ICmpPredicate::eq, node,
                                        b.create<LLVM::ZeroOp>(loc, ptr));
    b.create<cf::CondBranchOp>(loc, empty, done, ValueRange{}, select, ValueRange{});
    b.setInsertionPointToEnd(done);
    b.create<LLVM::ReturnOp>(loc, ValueRange{b.create<LLVM::ConstantOp>(loc, b.getI32Type(), 0)});
    b.setInsertionPointToEnd(invalid);
    b.create<LLVM::Trap>(loc);
    b.create<LLVM::UnreachableOp>(loc);
    b.setInsertionPointToEnd(select);
    auto previous = b.create<LLVM::LoadOp>(loc, ptr, fieldAddress(b, loc, header, node, 0));
    auto tag = b.create<LLVM::LoadOp>(loc, b.getI32Type(), fieldAddress(b, loc, header, node, 1));
    b.create<LLVM::StoreOp>(loc, previous, head);
    SmallVector<Block *> cases;
    SmallVector<int32_t> indices;
    for (size_t index = 0; index < sites.size(); ++index) {
        auto [site, target, entry, offset, charge] = sites[index];
        auto where = site.getLoc();
        auto id = static_cast<int32_t>(index);
        b.setInsertionPoint(site);
        Value slot;
        if (charge) {
            // All arguments have been evaluated. Failure skips linking this
            // record but still drains earlier registrations through cleanup.
            auto *before = site->getBlock();
            auto *link = before->splitBlock(Block::iterator(site));
            auto *failed = new Block();
            body->push_back(failed);
            b.setInsertionPointToEnd(before);
            b.create<LLVM::CallOp>(where, allocate, ValueRange{scratch, integer(b, where, charge)});
            auto result = b.create<LLVM::LoadOp>(where, receipt, scratch);
            auto error = b.create<LLVM::ExtractValueOp>(where, result, ArrayRef<int64_t>{0});
            b.create<cf::CondBranchOp>(where, error, failed, ValueRange{}, link, ValueRange{});
            b.setInsertionPointToEnd(failed);
            auto detail = b.create<LLVM::ExtractValueOp>(where, result, ArrayRef<int64_t>{2});
            storeFailure(b, where, completion, dispatch->getArgument(1), detail);
            b.create<cf::BranchOp>(where, cleanup);
            b.setInsertionPoint(site);
            slot = b.create<LLVM::ExtractValueOp>(where, result, ArrayRef<int64_t>{1});
        } else {
            slot = fieldAddress(b, where, layout, log, offset);
        }
        auto link = b.create<LLVM::LoadOp>(where, ptr, head);
        b.create<LLVM::StoreOp>(where, link, fieldAddress(b, where, entry, slot, 0));
        auto code = b.create<LLVM::ConstantOp>(where, b.getI32Type(), id);
        b.create<LLVM::StoreOp>(where, code, fieldAddress(b, where, entry, slot, 1));
        for (auto [i, v] : llvm::enumerate(site.getCaptures()))
            b.create<LLVM::StoreOp>(where, as_layout(b, where, v, entry.getBody()[i + 2]),
                                    fieldAddress(b, where, entry, slot, i + 2));
        b.create<LLVM::StoreOp>(where, slot, head);

        auto *invoke = new Block();
        body->push_back(invoke);
        indices.push_back(id);
        cases.push_back(invoke);
        b.setInsertionPointToEnd(invoke);
        SmallVector<Value> args;
        for (auto [i, type] : llvm::enumerate(site.getCaptures().getTypes())) {
            auto arg = b.create<LLVM::LoadOp>(where, entry.getBody()[i + 2],
                                              fieldAddress(b, where, entry, node, i + 2));
            args.push_back(as_source(b, where, arg, type));
        }
        if (charge)
            b.create<LLVM::CallOp>(where, release, ValueRange{node, integer(b, where, charge)});
        b.create<func::CallOp>(where, target, args);
        b.create<cf::BranchOp>(where, cleanup);
        site.erase();
    }
    b.setInsertionPointToEnd(select);
    SmallVector<ValueRange> operands(cases.size());
    b.create<cf::SwitchOp>(loc, tag, invalid, ValueRange{}, ArrayRef<int32_t>(indices), cases,
                           operands);
    return success();
}

void bindFrameValues(OpBuilder &b, Block *dispatch, LLVM::LLVMStructType saved,
                     ArrayRef<Value> values, size_t firstField) {
    auto ptr = LLVM::LLVMPointerType::get(b.getContext());
    // The dispatch block dominates every entry, including back edges reached
    // from a resumed loop. Rewrite each live value exactly once.
    for (size_t index = 0; index < values.size(); ++index) {
        Value v = values[index];
        const auto i = firstField + index;
        auto where = v.getLoc();
        b.setInsertionPointToEnd(dispatch);
        Value field = b.create<LLVM::GEPOp>(where, ptr, saved, dispatch->getArgument(2),
                                            ArrayRef<LLVM::GEPArg>{0, static_cast<int32_t>(i)});
        if (auto allocation = v.getDefiningOp<StackAllocOp>()) {
            for (auto *user : llvm::make_early_inc_range(v.getUsers())) {
                if (auto cast = dyn_cast<ToLayoutOp>(user)) {
                    cast.getValue().replaceAllUsesWith(field);
                    cast.erase();
                }
            }
            v.replaceAllUsesWith(as_source(b, where, field, v.getType()));
            allocation.erase();
            continue;
        }
        for (auto &use : llvm::make_early_inc_range(v.getUses())) {
            b.setInsertionPoint(use.getOwner());
            auto loaded = b.create<LLVM::LoadOp>(where, saved.getBody()[i], field);
            use.set(as_source(b, where, loaded, v.getType()));
        }
        if (auto *definition = v.getDefiningOp())
            b.setInsertionPointAfter(definition);
        else
            b.setInsertionPointToStart(cast<BlockArgument>(v).getOwner());
        b.create<LLVM::StoreOp>(where, as_layout(b, where, v, saved.getBody()[i]), field);
    }
}

// The runtime provides no reply on first entry. On resumption the tag belongs
// to this task's frame, even when two tasks execute the same deferred function.
void dispatchResume(OpBuilder &b, Location loc, Block *start, Value reply, Value tag,
                    ArrayRef<Block *> resumes) {
    if (resumes.empty()) {
        b.create<cf::BranchOp>(loc, start);
        return;
    }
    auto null = b.create<LLVM::ZeroOp>(loc, reply.getType());
    auto fresh = b.create<LLVM::ICmpOp>(loc, LLVM::ICmpPredicate::eq, reply, null);
    if (!tag) {
        b.create<cf::CondBranchOp>(loc, fresh, start, ValueRange{}, resumes.front(), ValueRange{});
        return;
    }

    auto *select = new Block();
    auto *invalid = new Block();
    start->getParent()->push_back(select);
    start->getParent()->push_back(invalid);
    b.create<cf::CondBranchOp>(loc, fresh, start, ValueRange{}, select, ValueRange{});
    b.setInsertionPointToEnd(select);
    auto site = b.create<LLVM::LoadOp>(loc, b.getI32Type(), tag);
    SmallVector<int32_t> indices;
    for (size_t i = 0; i < resumes.size(); ++i)
        indices.push_back(static_cast<int32_t>(i));
    SmallVector<ValueRange> operands(resumes.size());
    b.create<cf::SwitchOp>(loc, site, invalid, ValueRange{}, ArrayRef<int32_t>(indices), resumes,
                           operands);
    b.setInsertionPointToEnd(invalid);
    b.create<LLVM::Trap>(loc);
    b.create<LLVM::UnreachableOp>(loc);
}

// The checked slice projection supplies the bounds check. Keep the range
// relative to the frame, so the step never publishes a borrowed pointer.
Value setRange(OpBuilder &b, Location loc, Value request, Value bytes, Value saved, bool inFrame) {
    auto slice = record(b, {LLVM::LLVMPointerType::get(b.getContext()), b.getI64Type()});
    auto view = as_layout(b, loc, bytes, slice);
    auto data = b.create<LLVM::ExtractValueOp>(loc, view, ArrayRef<int64_t>{0});
    Value size = b.create<LLVM::ExtractValueOp>(loc, view, ArrayRef<int64_t>{1});
    if (inFrame) {
        auto start = b.create<LLVM::PtrToIntOp>(loc, b.getI64Type(), data);
        auto base = b.create<LLVM::PtrToIntOp>(loc, b.getI64Type(), saved);
        auto offset = b.create<LLVM::SubOp>(loc, start, base);
        request = b.create<LLVM::InsertValueOp>(loc, request, offset, ArrayRef<int64_t>{3});
    } else {
        // A write from transient storage must snapshot before the step returns.
        size = b.create<LLVM::UMinOp>(loc, b.getI64Type(), size, integer(b, loc, io_capacity));
        b.create<LLVM::MemcpyOp>(loc, saved, data, size, false);
    }
    return b.create<LLVM::InsertValueOp>(loc, request, size, ArrayRef<int64_t>{2});
}

// Would-block is internal. A successful zero count means EOF on a nonempty
// read destination, or an empty write with would_block=false.
Value transferOutcome(OpBuilder &b, Location loc, Value reply, Type layout, bool reading) {
    auto failed = b.create<LLVM::ExtractValueOp>(loc, reply, ArrayRef<int64_t>{0});
    auto count = b.create<LLVM::ExtractValueOp>(loc, reply, ArrayRef<int64_t>{1, 0});
    auto error = b.create<LLVM::ExtractValueOp>(loc, reply, ArrayRef<int64_t>{2});
    Value result = b.create<LLVM::ZeroOp>(loc, layout);
    result = b.create<LLVM::InsertValueOp>(loc, result, failed, ArrayRef<int64_t>{0});
    if (reading) {
        auto empty =
            b.create<LLVM::ICmpOp>(loc, LLVM::ICmpPredicate::eq, count, integer(b, loc, 0));
        auto end = b.create<LLVM::ConstantOp>(loc, b.getI32Type(), GLOIN_STD_EOF);
        auto ok = b.create<LLVM::ConstantOp>(loc, b.getI32Type(), GLOIN_STD_OK);
        auto state = b.create<LLVM::SelectOp>(loc, empty, end, ok);
        auto status = b.create<LLVM::SelectOp>(loc, failed, ok, state);
        result = b.create<LLVM::InsertValueOp>(loc, result, status, ArrayRef<int64_t>{1, 0});
    }
    result = b.create<LLVM::InsertValueOp>(loc, result, count, ArrayRef<int64_t>{1, 1});
    return b.create<LLVM::InsertValueOp>(loc, result, error, ArrayRef<int64_t>{2});
}

FailureOr<Adapter> outline(func::FuncOp fn, Type error, const llvm::DataLayout &layout) {
    DeferredFrame plan;
    if (failed(inspect(fn, plan)))
        return failure();
    OpBuilder b(fn);
    auto layoutInputs = fn->getAttrOfType<ArrayAttr>("gloin.layout_inputs");
    auto layoutResults = fn->getAttrOfType<ArrayAttr>("gloin.layout_results");
    if (!layoutInputs || !layoutResults) {
        fn.emitError("missing deferred layout signature");
        return failure();
    }
    auto loc = fn.getLoc();
    auto ptr = LLVM::LLVMPointerType::get(b.getContext());
    SmallVector<Type> args;
    for (auto attr : layoutInputs)
        args.push_back(cast<TypeAttr>(attr).getValue());
    auto arguments = record(b, args);
    auto bytesType = LLVM::LLVMArrayType::get(b.getI8Type(), io_capacity);
    auto chunkType = record(b, {b.getI64Type(), bytesType});
    auto replyType = record(b, {b.getI1Type(), chunkType, error});
    auto readType = record(b, {b.getI1Type(), record(b, {b.getI32Type(), b.getI64Type()}), error});
    auto writeType = record(b, {b.getI1Type(), record(b, {b.getI1Type(), b.getI64Type()}), error});
    SmallVector<Type> spills;
    // Only writes from outside private arrays need a shared snapshot prefix.
    if (plan.snapshot)
        spills.push_back(bytesType);
    const auto firstField = spills.size();
    for (auto v : plan.frame_values) {
        if (auto a = v.getDefiningOp<StackAllocOp>())
            spills.push_back(a.getElementType());
        else if (v.getDefiningOp<SuspendReadOp>())
            spills.push_back(replyType);
        else if (v.getDefiningOp<SuspendReadIntoOp>())
            spills.push_back(readType);
        else if (v.getDefiningOp<SuspendWriteOp>())
            spills.push_back(writeType);
        else if (auto payload = v.getDefiningOp<ResultValueOp>())
            spills.push_back(payload.getLayoutType());
        else
            spills.push_back(v.getType());
    }
    const auto cleanupField = spills.size();
    SmallVector<CleanupSite> sites;
    if (!plan.defers.empty()) {
        auto log = cleanupLayout(b, fn->getParentOfType<ModuleOp>(), plan, layout, sites);
        if (failed(log))
            return failure();
        spills.push_back(*log);
    }
    // A single site needs no tag. Preserve its existing admission cost.
    const bool multiple = plan.waits.size() > 1;
    if (multiple)
        spills.push_back(b.getI32Type());
    auto saved = record(b, spills);
    bool fallible = fn.getFunctionType().getNumResults() &&
                    isa<GloinResultType>(fn.getFunctionType().getResult(0));
    SmallVector<Type> resultFields{b.getI1Type()};
    if (!layoutResults.empty() && !fallible)
        resultFields.push_back(cast<TypeAttr>(layoutResults[0]).getValue());
    resultFields.push_back(error);
    auto completion = fallible
                          ? cast<LLVM::LLVMStructType>(cast<TypeAttr>(layoutResults[0]).getValue())
                          : record(b, resultFields);
    auto outcome = GloinResultType::get(b.getContext(), payload(fn));

    // Each call starts on a fresh native stack. Only the checked spill record
    // and executor-owned operation survive the return to the driver.
    auto callback = b.create<LLVM::LLVMFuncOp>(
        loc, ("gloin.deferred.step." + fn.getName()).str(),
        LLVM::LLVMFunctionType::get(b.getI32Type(), {ptr, ptr, ptr, ptr, ptr}, false),
        LLVM::Linkage::Internal);
    auto *dispatch = callback.addEntryBlock(b);
    auto &body = callback.getBody();
    auto *start = &fn.front();
    body.getBlocks().splice(body.end(), fn.getBody().getBlocks());
    Block *cleanup = nullptr;
    if (!plan.defers.empty()) {
        cleanup = new Block();
        body.push_back(cleanup);
        if (failed(lowerCleanups(b, dispatch, cleanup, saved, cleanupField, sites, completion)))
            return failure();
    }
    auto finish = [&](Location where) {
        if (cleanup)
            b.create<cf::BranchOp>(where, cleanup);
        else
            b.create<LLVM::ReturnOp>(
                where, ValueRange{b.create<LLVM::ConstantOp>(where, b.getI32Type(), 0)});
    };
    SmallVector<func::ReturnOp> returns;
    callback.walk([&](func::ReturnOp ret) { returns.push_back(ret); });
    for (auto ret : returns) {
        b.setInsertionPoint(ret);
        Value value;
        if (fallible)
            value = ret.getOperand(0);
        else
            value = b.create<ResultSuccessOp>(ret.getLoc(), outcome, ret.getOperands(),
                                              TypeAttr::get(completion));
        b.create<LLVM::StoreOp>(ret.getLoc(), as_layout(b, ret.getLoc(), value, completion),
                                dispatch->getArgument(1));
        finish(ret.getLoc());
        ret.erase();
    }

    bindFrameValues(b, dispatch, saved, plan.frame_values, firstField);
    Value tag;
    if (multiple) {
        b.setInsertionPointToEnd(dispatch);
        tag = b.create<LLVM::GEPOp>(
            loc, ptr, saved, dispatch->getArgument(2),
            ArrayRef<LLVM::GEPArg>{0, static_cast<int32_t>(spills.size() - 1)});
    }
    SmallVector<Block *> resumes;
    for (auto [index, wait] : llvm::enumerate(plan.waits)) {
        auto wloc = wait->getLoc();
        auto *suspend = wait->getBlock();
        resumes.push_back(suspend->splitBlock(Block::iterator(wait)));
        b.setInsertionPointToEnd(suspend);
        if (multiple) {
            auto site =
                b.create<LLVM::ConstantOp>(wloc, b.getI32Type(), static_cast<int32_t>(index));
            b.create<LLVM::StoreOp>(wloc, site, tag);
        }
        const bool write = isa<SuspendWriteOp>(wait);
        const bool into = isa<SuspendReadIntoOp>(wait);
        auto connection = wait->getOperand(0);
        auto until = wait->getOperands().back();
        auto instant = record(b, {b.getI64Type()});
        auto deadline = record(b, {instant, instant});
        auto request = record(b, {instant, deadline, b.getI64Type(), b.getI64Type()});
        Value req = b.create<LLVM::ZeroOp>(wloc, request);
        req = b.create<LLVM::InsertValueOp>(wloc, req, as_layout(b, wloc, connection, instant),
                                            ArrayRef<int64_t>{0});
        req = b.create<LLVM::InsertValueOp>(wloc, req, as_layout(b, wloc, until, deadline),
                                            ArrayRef<int64_t>{1});
        if (write || into)
            req = setRange(b, wloc, req, wait->getOperand(1), dispatch->getArgument(2),
                           plan.frame_io.contains(wait));
        b.create<LLVM::StoreOp>(wloc, req, dispatch->getArgument(3));
        auto code = write ? step_write : into ? step_read_into : step_read;
        auto pending = b.create<LLVM::ConstantOp>(wloc, b.getI32Type(), code);
        b.create<LLVM::ReturnOp>(wloc, ValueRange{pending});

        b.setInsertionPoint(wait);
        if (index == 0) {
            for (auto allocation : plan.resume_allocations) {
                for (auto *user : llvm::make_early_inc_range(allocation->getUsers()))
                    if (isa<ToLayoutOp>(user) && user->use_empty())
                        user->erase();
                allocation->moveBefore(wait);
            }
        }
        Value reply = b.create<LLVM::LoadOp>(wloc, replyType, dispatch->getArgument(4));
        if (write || into)
            reply = transferOutcome(b, wloc, reply, into ? readType : writeType, into);
        auto result = wait->getResult(0);
        result.replaceAllUsesWith(as_source(b, wloc, reply, result.getType()));
        wait->erase();
    }

    b.setInsertionPointToStart(dispatch);
    if (!args.empty()) {
        Value captured = b.create<LLVM::LoadOp>(loc, arguments, dispatch->getArgument(0));
        for (auto [i, arg] : llvm::enumerate(start->getArguments())) {
            auto v = b.create<LLVM::ExtractValueOp>(loc, captured,
                                                    ArrayRef<int64_t>{static_cast<int64_t>(i)});
            arg.replaceAllUsesWith(as_source(b, loc, v, arg.getType()));
        }
    }
    start->eraseArguments([](BlockArgument) { return true; });
    auto *enter = new Block();
    auto *cancelled = new Block();
    body.push_back(enter);
    body.push_back(cancelled);
    b.setInsertionPointToEnd(dispatch);
    auto missingRequest = b.create<LLVM::ICmpOp>(
        loc, LLVM::ICmpPredicate::eq, dispatch->getArgument(3), b.create<LLVM::ZeroOp>(loc, ptr));
    b.create<cf::CondBranchOp>(loc, missingRequest, cancelled, ValueRange{}, enter, ValueRange{});
    b.setInsertionPointToEnd(cancelled);
    auto failureReply = b.create<LLVM::LoadOp>(loc, replyType, dispatch->getArgument(4));
    auto detail = b.create<LLVM::ExtractValueOp>(loc, failureReply, ArrayRef<int64_t>{2});
    storeFailure(b, loc, completion, dispatch->getArgument(1), detail);
    finish(loc);
    b.setInsertionPointToEnd(enter);
    dispatchResume(b, loc, start, dispatch->getArgument(4), tag, resumes);
    return Adapter{callback, arguments, saved, completion};
}

LLVM::LLVMFuncOp runtime(ModuleOp module, StringRef name) {
    OpBuilder b(module.getContext());
    auto type = gloin::tasks::runtime_type(b.getContext(), name);
    if (auto *existing = module.lookupSymbol(name)) {
        auto fn = dyn_cast<LLVM::LLVMFuncOp>(existing);
        if (fn && fn.isExternal() && fn.getFunctionType() == type &&
            fn.getCConv() == LLVM::CConv::C && fn.getLinkage() == LLVM::Linkage::External)
            return fn;
        existing->emitError("conflicting executor runtime declaration");
        return {};
    }
    b.setInsertionPointToEnd(module.getBody());
    return b.create<LLVM::LLVMFuncOp>(module.getLoc(), name, type);
}
} // namespace

LLVM::LLVMFunctionType gloin::tasks::runtime_type(MLIRContext *ctx, StringRef name) {
    auto ptr = LLVM::LLVMPointerType::get(ctx);
    auto n = IntegerType::get(ctx, 64);
    auto v = LLVM::LLVMVoidType::get(ctx);
    if (name == schedule_name)
        return LLVM::LLVMFunctionType::get(v, {ptr, ptr, ptr, ptr, n, n, n}, false);
    if (name == defer_alloc_name || name == defer_free_name)
        return LLVM::LLVMFunctionType::get(v, {ptr, n}, false);
    if (name == cancel_name)
        return LLVM::LLVMFunctionType::get(v, {ptr, ptr}, false);
    assert(name == collect_name);
    return LLVM::LLVMFunctionType::get(v, {ptr, ptr, ptr, n}, false);
}

LogicalResult gloin::tasks::lower(ModuleOp module) {
    SmallVector<func::FuncOp> entries;
    for (auto fn : module.getOps<func::FuncOp>())
        if (fn->hasAttr("gloin.deferred"))
            entries.push_back(fn);
    if (entries.empty())
        return success();
    auto target = native_target_layout();
    if (!target)
        return module.emitError(llvm::toString(target.takeError()));
    auto dl = module->getAttrOfType<StringAttr>("llvm.data_layout");
    if (!dl || dl.getValue() != target->data_layout)
        return module.emitError("deferred frames require the native data layout");
    llvm::DataLayout layout(target->data_layout);
    OpBuilder b(module.getContext());
    auto ptr = LLVM::LLVMPointerType::get(b.getContext());
    auto string = LLVM::LLVMStructType::getIdentified(b.getContext(), "gloin.string");
    if (!string.isInitialized() && failed(string.setBody({ptr, b.getI64Type()}, false)))
        return module.emitError("cannot initialize executor error message layout");
    if (string.isOpaque() || string.isPacked() ||
        !llvm::equal(string.getBody(), ArrayRef<Type>{ptr, b.getI64Type()}))
        return module.emitError("invalid executor error message layout");
    auto error = record(b, {string, b.getI32Type(), b.getI32Type()});
    auto receipt = record(b, {b.getI1Type(), ptr, error});
    llvm::StringMap<Adapter> adapters;
    for (auto fn : entries) {
        auto a = outline(fn, error, layout);
        if (failed(a))
            return failure();
        adapters.try_emplace(fn.getName(), *a);
        fn.erase();
    }
    auto launch = runtime(module, schedule_name), join = runtime(module, collect_name);
    if (!launch || !join)
        return failure();
    auto size = [&](Operation *use, Type type) -> FailureOr<Value> {
        auto l = measure_type_layout(type, layout);
        if (!l) {
            use->emitError(llvm::toString(l.takeError()));
            return failure();
        }
        if (l->alignment > alignof(std::max_align_t)) {
            use->emitError("unsupported deferred frame alignment");
            return failure();
        }
        return integer(b, use->getLoc(), l->size);
    };
    llvm::DenseMap<Operation *, Type> expectedCompletion;
    module.walk([&](CollectOp op) {
        auto transfer = op.getHandle().getDefiningOp<ResultValueOp>();
        auto schedule = transfer.getOutcome().getDefiningOp<ScheduleOp>();
        expectedCompletion[op] = adapters.find(schedule.getCallee())->second.completion;
    });
    auto done = module.walk([&](Operation *use) -> WalkResult {
        auto loc = use->getLoc();
        if (auto schedule = dyn_cast<ScheduleOp>(use)) {
            auto it = adapters.find(schedule.getCallee());
            if (it == adapters.end())
                return schedule.emitOpError("missing deferred entry");
            auto &a = it->second;
            b.setInsertionPoint(use);
            auto n = size(use, a.arguments), s = size(use, a.saved), r = size(use, a.completion);
            if (failed(n) || failed(s) || failed(r))
                return WalkResult::interrupt();
            Value captured = b.create<LLVM::ZeroOp>(loc, a.arguments);
            for (auto [i, v] : llvm::enumerate(schedule.getInputs()))
                captured = b.create<LLVM::InsertValueOp>(
                    loc, captured, as_layout(b, loc, v, a.arguments.getBody()[i]),
                    ArrayRef<int64_t>{static_cast<int64_t>(i)});
            auto input = slot(b, use, a.arguments), out = slot(b, use, receipt);
            b.create<LLVM::StoreOp>(loc, captured, input);
            auto address = b.create<LLVM::AddressOfOp>(loc, a.step);
            b.create<LLVM::CallOp>(loc, launch,
                                   ValueRange{out, as_layout(b, loc, schedule.getExecutor(), ptr),
                                              address, input, *n, *s, *r});
            auto loaded = b.create<LLVM::LoadOp>(loc, receipt, out);
            schedule.getHandle().replaceAllUsesWith(
                as_source(b, loc, loaded, schedule.getHandle().getType()));
            schedule.erase();
        } else if (auto cancel = dyn_cast<CancelOp>(use)) {
            auto f = runtime(module, cancel_name);
            if (!f)
                return WalkResult::interrupt();
            b.setInsertionPoint(use);
            b.create<LLVM::CallOp>(loc, f,
                                   ValueRange{as_layout(b, loc, cancel.getExecutor(), ptr),
                                              as_layout(b, loc, cancel.getHandle(), ptr)});
            cancel.erase();
        } else if (auto collect = dyn_cast<CollectOp>(use)) {
            b.setInsertionPoint(use);
            auto completion = collect.getLayoutType();
            if (completion != expectedCompletion.lookup(use))
                return collect.emitOpError("collection must use the scheduled completion layout");
            auto n = size(use, completion);
            if (failed(n))
                return WalkResult::interrupt();
            auto out = slot(b, use, completion);
            b.create<LLVM::CallOp>(loc, join,
                                   ValueRange{as_layout(b, loc, collect.getExecutor(), ptr),
                                              as_layout(b, loc, collect.getHandle(), ptr), out,
                                              *n});
            auto loaded = b.create<LLVM::LoadOp>(loc, completion, out);
            collect.getResult().replaceAllUsesWith(
                as_source(b, loc, loaded, collect.getResult().getType()));
            collect.erase();
        }
        return WalkResult::advance();
    });
    return failure(done.wasInterrupted());
}
