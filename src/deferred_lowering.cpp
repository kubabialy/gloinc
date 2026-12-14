#include "deferred_lowering.h"
#include "dialect/GloinDialect.h"
#include "mlir/Analysis/Liveness.h"
#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/IR/Builders.h"
#include "target_layout.h"
#include "task_lowering_utils.h"
#include "llvm/ADT/DenseSet.h"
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

bool after(AwaitReadOp wait, OpOperand &use) {
    auto *ancestor = wait->getBlock()->findAncestorOpInBlock(*use.getOwner());
    return !ancestor || (ancestor != wait.getOperation() && wait->isBeforeInBlock(ancestor));
}
struct Suspension {
    AwaitReadOp wait;
    SmallVector<Value> saved;
    SmallVector<StackAllocOp> resume_allocations;
    SmallVector<Value> frame_values;
    bool in_cfg = false;
};

bool privateStorage(Value address) {
    for (auto &use : address.getUses()) {
        auto *op = use.getOwner();
        if (isa<LoadOp>(op) || (isa<StoreOp>(op) && use.getOperandNumber() == 1) ||
            (isa<ToLayoutOp>(op) && op->use_empty()))
            continue;
        if (isa<ArrayElementAddressOp>(op) && use.getOperandNumber() == 0 &&
            privateStorage(op->getResult(0)))
            continue;
        return false;
    }
    return true;
}

// The resume edge bypasses definitions that ran on the previous native stack.
// Keep live scalar values and private, transfer-safe local storage in the frame.
// Captured function arguments already have stable executor-owned storage.
LogicalResult inspectCFG(func::FuncOp fn, Suspension &plan) {
    Liveness analysis(fn);
    auto *info = analysis.getLiveness(plan.wait->getBlock());
    auto live = info->currentlyLiveValues(plan.wait);
    auto check = [&](Value v) -> LogicalResult {
        if (v == plan.wait.getReply() || !live.contains(v) ||
            (!info->isLiveOut(v) && analysis.isDeadAfter(v, plan.wait)))
            return success();
        if (auto allocation = v.getDefiningOp<StackAllocOp>()) {
            llvm::SmallDenseSet<Type> seen;
            if (copyable(allocation.getSourceType(), fn->getParentOfType<ModuleOp>(), seen) &&
                privateStorage(v)) {
                plan.frame_values.push_back(v);
                return success();
            }
        } else if (isa<IntegerType, FloatType>(v.getType())) {
            plan.frame_values.push_back(v);
            return success();
        }
        return plan.wait.emitOpError("unsupported value or borrowed storage live across await");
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

LogicalResult inspect(func::FuncOp fn, Suspension &plan) {
    auto module = fn->getParentOfType<ModuleOp>();
    llvm::SmallDenseSet<Type> ancestors;
    auto copied = [&](Type type) { return copyable(type, module, ancestors); };
    if (!fn->hasAttrOfType<UnitAttr>("gloin.deferred") || fn.isExternal() ||
        fn.getFunctionType().getNumResults() > 1 || fn->hasAttr("gloin.spawnable") ||
        fn.getName() == "main" || !llvm::all_of(fn.getFunctionType().getInputs(), copied) ||
        !copied(payload(fn)))
        return fn.emitOpError("invalid deferred signature or borrowed storage");
    if (fn.walk([](Operation *op) -> WalkResult {
              if (isa<SpawnOp, WorkerSlotsOp, ScheduleOp, DeferOp>(op))
                  return op->emitOpError(
                      "nested launches and defer cleanup are unsupported in a deferred frame");
              return WalkResult::advance();
          }).wasInterrupted())
        return failure();
    auto waits = fn.walk([&](AwaitReadOp op) -> WalkResult {
        if (plan.wait || op->getParentRegion() != &fn.getBody())
            return op.emitOpError(
                "a deferred body supports one lexical await in its control-flow graph");
        plan.wait = op;
        return WalkResult::advance();
    });
    if (waits.wasInterrupted())
        return failure();
    if (!plan.wait)
        return success();
    plan.in_cfg = plan.wait->getBlock() != &fn.front();
    if (plan.in_cfg)
        return inspectCFG(fn, plan);
    auto inspect_value = [&](Value v) -> LogicalResult {
        if (!llvm::any_of(v.getUses(), [&](OpOperand &use) { return after(plan.wait, use); }))
            return success();
        if (auto alloca = v.getDefiningOp<StackAllocOp>();
            alloca && llvm::all_of(v.getUses(), [&](OpOperand &use) {
                return after(plan.wait, use) ||
                       (isa<ToLayoutOp>(use.getOwner()) && use.getOwner()->use_empty());
            })) {
            plan.resume_allocations.push_back(alloca);
            return success();
        }

        if (!isa<IntegerType, FloatType>(v.getType()))
            return plan.wait.emitOpError(
                       "only immutable native scalars may remain live across await, found ")
                   << v;
        plan.saved.push_back(v);
        return success();
    };
    for (Value arg : fn.getArguments())
        if (failed(inspect_value(arg)))
            return failure();
    for (auto &op : fn.getBody().front()) {
        if (&op == plan.wait.getOperation())
            break;
        for (auto v : op.getResults())
            if (failed(inspect_value(v)))
                return failure();
    }
    return success();
}
} // namespace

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
LogicalResult gloin::AwaitReadOp::verify() {
    auto fn = (*this)->getParentOfType<func::FuncOp>();
    auto ctx = getContext();
    auto i64 = IntegerType::get(ctx, 64);
    auto rec = [&](ArrayRef<Type> ts) { return LLVM::LLVMStructType::getLiteral(ctx, ts); };
    auto instant = rec({i64});
    auto chunk = rec({i64, LLVM::LLVMArrayType::get(IntegerType::get(ctx, 8), 256)});
    if (!fn || !fn->hasAttrOfType<UnitAttr>("gloin.deferred") ||
        !named(getConnection().getType(), "net.ConnectionKey") ||
        !named(getDeadline().getType(), "time.Deadline") ||
        !named(getReply().getType().getValueType(), "net.ReadChunk") ||
        !matchesSourceStorage(*this, getConnection().getType(), instant) ||
        !matchesSourceStorage(*this, getDeadline().getType(), rec({instant, instant})) ||
        !matchesSourceStorage(*this, getReply().getType().getValueType(), chunk))
        return emitOpError(
            "requires a checked connection, deadline and owned read chunk in a deferred body");
    return success();
}

LogicalResult gloin::tasks::verify(ModuleOp module) {
    for (auto fn : module.getOps<func::FuncOp>()) {
        if (!fn->hasAttr("gloin.deferred"))
            continue;
        Suspension plan;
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

FailureOr<Adapter> outline(func::FuncOp fn, Type error) {
    Suspension plan;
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
    SmallVector<Type> spills;
    for (auto v : plan.saved)
        spills.push_back(v.getType());
    for (auto v : plan.frame_values) {
        auto a = v.getDefiningOp<StackAllocOp>();
        spills.push_back(a ? a.getElementType() : v.getType());
    }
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
        auto zero = b.create<LLVM::ConstantOp>(ret.getLoc(), b.getI32Type(), 0);
        b.create<LLVM::ReturnOp>(ret.getLoc(), ValueRange{zero});
        ret.erase();
    }

    Block *resume = nullptr;
    if (auto wait = plan.wait) {
        auto wloc = wait.getLoc();
        auto *suspend = wait->getBlock();
        resume = suspend->splitBlock(Block::iterator(wait));
        for (auto [i, v] : llvm::enumerate(plan.frame_values)) {
            b.setInsertionPointToEnd(dispatch);
            Value field = b.create<LLVM::GEPOp>(wloc, ptr, saved, dispatch->getArgument(2),
                                                ArrayRef<LLVM::GEPArg>{0, static_cast<int32_t>(i)});
            if (auto allocation = v.getDefiningOp<StackAllocOp>()) {
                v.replaceAllUsesWith(as_source(b, wloc, field, v.getType()));
                allocation.erase();
            } else {
                for (auto &use : llvm::make_early_inc_range(v.getUses())) {
                    b.setInsertionPoint(use.getOwner());
                    use.set(b.create<LLVM::LoadOp>(wloc, v.getType(), field));
                }
                if (auto *definition = v.getDefiningOp())
                    b.setInsertionPointAfter(definition);
                else
                    b.setInsertionPointToStart(cast<BlockArgument>(v).getOwner());
                b.create<LLVM::StoreOp>(wloc, v, field);
            }
        }
        b.setInsertionPointToEnd(suspend);
        Value savedValues = b.create<LLVM::ZeroOp>(wloc, saved);
        for (auto [i, v] : llvm::enumerate(plan.saved))
            savedValues = b.create<LLVM::InsertValueOp>(wloc, savedValues, v,
                                                        ArrayRef<int64_t>{static_cast<int64_t>(i)});
        if (!plan.saved.empty())
            b.create<LLVM::StoreOp>(wloc, savedValues, dispatch->getArgument(2));
        auto instant = record(b, {b.getI64Type()});
        auto deadline = record(b, {instant, instant});
        auto request = record(b, {instant, deadline});
        Value req = b.create<LLVM::ZeroOp>(wloc, request);
        req = b.create<LLVM::InsertValueOp>(
            wloc, req, as_layout(b, wloc, wait.getConnection(), instant), ArrayRef<int64_t>{0});
        req = b.create<LLVM::InsertValueOp>(
            wloc, req, as_layout(b, wloc, wait.getDeadline(), deadline), ArrayRef<int64_t>{1});
        b.create<LLVM::StoreOp>(wloc, req, dispatch->getArgument(3));
        auto pending = b.create<LLVM::ConstantOp>(wloc, b.getI32Type(), 1);
        b.create<LLVM::ReturnOp>(wloc, ValueRange{pending});

        b.setInsertionPoint(wait);
        if (!plan.saved.empty()) {
            Value snapshot = b.create<LLVM::LoadOp>(wloc, saved, dispatch->getArgument(2));
            for (auto [i, v] : llvm::enumerate(plan.saved)) {
                Value restored = b.create<LLVM::ExtractValueOp>(
                    wloc, snapshot, ArrayRef<int64_t>{static_cast<int64_t>(i)});
                v.replaceUsesWithIf(restored, [&](OpOperand &use) {
                    return !start->findAncestorOpInBlock(*use.getOwner());
                });
            }
        }
        for (auto allocation : plan.resume_allocations) {
            for (auto *user : llvm::make_early_inc_range(allocation->getUsers()))
                if (isa<ToLayoutOp>(user) && user->use_empty())
                    user->erase();
            allocation->moveBefore(wait);
        }
        auto chunk = record(b, {b.getI64Type(), LLVM::LLVMArrayType::get(b.getI8Type(), 256)});
        auto reply = record(b, {b.getI1Type(), chunk, error});
        auto loaded = b.create<LLVM::LoadOp>(wloc, reply, dispatch->getArgument(4));
        wait.getReply().replaceAllUsesWith(as_source(b, wloc, loaded, wait.getReply().getType()));
        wait.erase();
    }

    b.setInsertionPointToStart(plan.in_cfg ? dispatch : start);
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
    auto chunkType = record(b, {b.getI64Type(), LLVM::LLVMArrayType::get(b.getI8Type(), 256)});
    auto replyType = record(b, {b.getI1Type(), chunkType, error});
    auto failureReply = b.create<LLVM::LoadOp>(loc, replyType, dispatch->getArgument(4));
    auto detail = b.create<LLVM::ExtractValueOp>(loc, failureReply, ArrayRef<int64_t>{2});
    Value failed = b.create<LLVM::ZeroOp>(loc, completion);
    failed = b.create<LLVM::InsertValueOp>(
        loc, failed, b.create<LLVM::ConstantOp>(loc, b.getI1Type(), 1), ArrayRef<int64_t>{0});
    failed = b.create<LLVM::InsertValueOp>(
        loc, failed, detail,
        ArrayRef<int64_t>{static_cast<int64_t>(completion.getBody().size() - 1)});
    b.create<LLVM::StoreOp>(loc, failed, dispatch->getArgument(1));
    b.create<LLVM::ReturnOp>(loc, ValueRange{b.create<LLVM::ConstantOp>(loc, b.getI32Type(), 0)});
    b.setInsertionPointToEnd(enter);
    if (resume) {
        auto null = b.create<LLVM::ZeroOp>(loc, ptr);
        auto fresh =
            b.create<LLVM::ICmpOp>(loc, LLVM::ICmpPredicate::eq, dispatch->getArgument(4), null);
        b.create<cf::CondBranchOp>(loc, fresh, start, ValueRange{}, resume, ValueRange{});
    } else
        b.create<cf::BranchOp>(loc, start);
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
        auto a = outline(fn, error);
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
