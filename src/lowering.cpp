#include "lowering.h"
#include "aggregate_representation.h"
#include "c_abi.h"
#include "compilation_timings.h"
#include "deferred_lowering.h"
#include "dialect/GloinDialect.h"
#include "gir_float_batches.h"
#include "gir_float_checks.h"
#include "gir_range_proofs.h"
#include "mlir/Conversion/ArithToLLVM/ArithToLLVM.h"
#include "mlir/Conversion/ControlFlowToLLVM/ControlFlowToLLVM.h"
#include "mlir/Conversion/FuncToLLVM/ConvertFuncToLLVMPass.h"
#include "mlir/Conversion/MemRefToLLVM/MemRefToLLVM.h"
#include "mlir/Conversion/ReconcileUnrealizedCasts/ReconcileUnrealizedCasts.h"
#include "mlir/Conversion/SCFToControlFlow/SCFToControlFlow.h"
#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/Diagnostics.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Pass/Pass.h"
#include "mlir/Pass/PassManager.h"
#include "mlir/Transforms/GreedyPatternRewriteDriver.h"
#include "numeric.h"
#include "packed_ir.h"
#include "selection_lowering.h"
#include "target_layout.h"
#include "worker_lowering.h"
#include "llvm/ADT/APFloat.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include <iterator>
#include <limits>

namespace {
// Executables have a closed set of source function roots. Follow symbol uses,
// not just direct calls, so addresses and references in retained globals also
// keep their targets. Runtime declarations and non-function operations remain.
struct PruneGloinFunctionsPass
    : mlir::PassWrapper<PruneGloinFunctionsPass, mlir::OperationPass<mlir::ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(PruneGloinFunctionsPass)
    void runOnOperation() override {
        auto module = getOperation();
        if (!module->hasAttr("gloin.checked"))
            return;
        auto main = module.lookupSymbol<mlir::func::FuncOp>("main");
        if (!main || main.isExternal())
            return; // Entry validation still belongs to the consumer.
        bool nested_symbols = false;
        module.walk([&](mlir::Operation *op) {
            if (op != module.getOperation() && op->hasTrait<mlir::OpTrait::SymbolTable>())
                nested_symbols = true;
        });
        auto uses = mlir::SymbolTable::getSymbolUses(&module.getBodyRegion());
        auto module_uses = mlir::SymbolTable::getSymbolUses(module);
        if (nested_symbols || !uses || !module_uses)
            return; // An unanalysable symbol scope must not lose definitions.

        llvm::SmallPtrSet<mlir::Operation *, 32> candidates;
        llvm::SmallPtrSet<mlir::Operation *, 32> live;
        llvm::SmallVector<mlir::Operation *> worklist;
        llvm::DenseMap<mlir::Operation *, llvm::SmallVector<mlir::Operation *>> edges;
        mlir::SymbolTableCollection symbols;
        auto mark = [&](mlir::Operation *op) {
            if (live.insert(op).second)
                worklist.push_back(op);
        };
        for (auto function : module.getOps<mlir::func::FuncOp>()) {
            if (!function.isExternal() || function->hasAttr("gloin.extern_c"))
                candidates.insert(function);
            // Keep native entry collisions visible to the existing ABI check,
            // even if the offending source function is otherwise unused.
            if (function.getName() == "gloin_process_arguments_push" ||
                function.getName() == "gloin_process_arguments_pop")
                mark(function);
        }
        mark(main);
        auto record_use = [&](const mlir::SymbolTable::SymbolUse &use) {
            auto *target = symbols.lookupNearestSymbolFrom(
                use.getUser(), use.getSymbolRef());
            if (!candidates.contains(target))
                return;
            auto *owner = use.getUser();
            while (owner->getParentOp() && owner->getParentOp() != module.getOperation())
                owner = owner->getParentOp();
            if (candidates.contains(owner))
                edges[owner].push_back(target);
            else
                mark(target);
        };
        for (const auto &use : *module_uses) record_use(use);
        for (const auto &use : *uses) record_use(use);
        while (!worklist.empty()) {
            auto *function = worklist.pop_back_val();
            auto found = edges.find(function);
            if (found != edges.end())
                for (auto *callee : found->second)
                    mark(callee);
        }
        for (auto function : llvm::make_early_inc_range(module.getOps<mlir::func::FuncOp>()))
            if (candidates.contains(function) && !live.contains(function))
                function.erase();
    }
};

// Keep the captured SSA element at its original evaluation point. Only its
// repetition moves to the store, so aliases and intervening effects cannot
// change that value. Nested repeats share the same innermost captured value.
struct PrepareArrayStore : mlir::OpRewritePattern<gloin::StoreOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::StoreOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto repeat = op.getValue().getDefiningOp<gloin::RepeatArrayOp>();
        if (!repeat)
            return mlir::failure();
        auto layout = repeat.getLayoutType();
        auto element = repeat.getElement();
        auto element_source = mlir::cast<gloin::GloinArrayType>(
            repeat.getSourceType()).getElement();
        auto element_layout = mlir::cast<mlir::LLVM::LLVMArrayType>(
            layout).getElementType();
        while (auto nested = element.getDefiningOp<gloin::RepeatArrayOp>()) {
            element = nested.getElement();
            element_source = mlir::cast<gloin::GloinArrayType>(
                nested.getSourceType()).getElement();
            element_layout = mlir::cast<mlir::LLVM::LLVMArrayType>(
                nested.getLayoutType()).getElementType();
        }
        rewriter.replaceOpWithNewOp<gloin::ArrayFillOp>(
            op, op.getAddress(), element, op.getSourceTypeAttr(),
            mlir::TypeAttr::get(layout), mlir::TypeAttr::get(element_source),
            mlir::TypeAttr::get(element_layout));
        return mlir::success();
    }
};

// Fold only when the checked operation is proven not to trap. Replacing its
// result never removes the evaluation of effectful/trapping operand producers.
struct SimplifyCheckedIntegerBinary : mlir::OpRewritePattern<gloin::CheckedIntegerBinaryOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::CheckedIntegerBinaryOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto source = mlir::dyn_cast<gloin::GloinIntegerType>(op.getType());
        unsigned width = source ? source.getWidth()
                                : mlir::cast<mlir::IntegerType>(op.getType()).getWidth();
        auto integer = [](mlir::Value value) -> mlir::IntegerAttr {
            if (auto constant = value.getDefiningOp<gloin::ConstantOp>())
                return mlir::dyn_cast<mlir::IntegerAttr>(constant.getValueAttr());
            if (auto constant = value.getDefiningOp<mlir::arith::ConstantOp>())
                return mlir::dyn_cast<mlir::IntegerAttr>(constant.getValue());
            return {};
        };
        auto lhs = integer(op.getLhs());
        auto rhs = integer(op.getRhs());
        auto one = [&](mlir::IntegerAttr value) {
            return value && value.getValue().isOne() && (!op.getIsSigned() || width > 1);
        };
        auto kind = op.getKind();
        auto replace_constant = [&](const llvm::APInt &value) {
            rewriter.replaceOpWithNewOp<gloin::ConstantOp>(
                op, op.getResult().getType(), rewriter.getIntegerAttr(rewriter.getIntegerType(width), value));
        };
        if (lhs && rhs) {
            const auto &a = lhs.getValue();
            const auto &b = rhs.getValue();
            bool overflow = false;
            llvm::APInt result;
            if (kind == "+") result = op.getIsSigned() ? a.sadd_ov(b, overflow) : a.uadd_ov(b, overflow);
            else if (kind == "-") result = op.getIsSigned() ? a.ssub_ov(b, overflow) : a.usub_ov(b, overflow);
            else if (kind == "*") result = op.getIsSigned() ? a.smul_ov(b, overflow) : a.umul_ov(b, overflow);
            else {
                // Both signed division and remainder trap for minimum / -1.
                if (b.isZero() || (op.getIsSigned() && a.isMinSignedValue() && b.isAllOnes()))
                    return mlir::failure();
                if (kind == "/") result = op.getIsSigned() ? a.sdiv(b) : a.udiv(b);
                else result = op.getIsSigned() ? a.srem(b) : a.urem(b);
            }
            if (overflow) return mlir::failure();
            replace_constant(result);
            return mlir::success();
        }
        if ((rhs && rhs.getValue().isZero() && (kind == "+" || kind == "-")) ||
            (one(rhs) && (kind == "*" || kind == "/"))) {
            rewriter.replaceOp(op, op.getLhs());
            return mlir::success();
        }
        if (lhs && ((lhs.getValue().isZero() && kind == "+") || (one(lhs) && kind == "*"))) {
            rewriter.replaceOp(op, op.getRhs());
            return mlir::success();
        }
        if ((kind == "*" &&
             ((lhs && lhs.getValue().isZero()) || (rhs && rhs.getValue().isZero()))) ||
            (kind == "%" && one(rhs))) {
            replace_constant(llvm::APInt(width, 0));
            return mlir::success();
        }
        return mlir::failure();
    }
};

struct PrepareGloinValuesPass
    : mlir::PassWrapper<PrepareGloinValuesPass, mlir::OperationPass<mlir::ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(PrepareGloinValuesPass)
    void runOnOperation() override {
        mlir::RewritePatternSet patterns(&getContext());
        patterns.add<PrepareArrayStore, SimplifyCheckedIntegerBinary>(&getContext());
        // DCE removes unused pure repeats/bridges, keeping their effectful
        // element producers (including calls and trapping arithmetic).
        // Keep the checked CFG intact: generic region simplification can add
        // source-typed block arguments outside the signature-lowering contract.
        mlir::GreedyRewriteConfig config;
        config.setRegionSimplificationLevel(mlir::GreedySimplifyRegionLevel::Disabled);
        if (mlir::failed(mlir::applyPatternsGreedily(getOperation(), std::move(patterns), config)))
            signalPassFailure();
    }
};

// A materialized aggregate is copied as bytes. Keep source evaluation and all
// intervening effects intact; only representation bridges may separate the read
// and write. In particular this never forwards a stale load across a mutation.
struct PrepareAggregateCopy : mlir::OpRewritePattern<gloin::StoreOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::StoreOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        if (!mlir::isa<gloin::GloinStructType, gloin::GloinArrayType, gloin::GloinPackedArrayType,
                       gloin::GloinResultType>(op.getSourceType()))
            return mlir::failure();
        auto load = op.getValue().getDefiningOp<gloin::LoadOp>();
        if (!load || load.getSourceType() != op.getSourceType() || load->getBlock() != op->getBlock())
            return mlir::failure();
        auto *next = load->getNextNode();
        while (next && next != op.getOperation()) {
            if (!mlir::isa<gloin::FromLayoutOp, gloin::ToLayoutOp>(next))
                return mlir::failure();
            next = next->getNextNode();
        }
        if (!next)
            return mlir::failure();
        rewriter.replaceOpWithNewOp<gloin::CopyOp>(
            op, load.getAddress(), op.getAddress(), op.getSourceTypeAttr(), load.getLayoutTypeAttr());
        if (load.getValue().use_empty())
            rewriter.eraseOp(load);
        return mlir::success();
    }
};

// The front end keeps checked source types in function signatures.  This pass
// resolves their layout only once, immediately before the existing core pass.
struct LowerGloinSignaturesPass
    : mlir::PassWrapper<LowerGloinSignaturesPass, mlir::OperationPass<mlir::ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(LowerGloinSignaturesPass)
    void runOnOperation() override {
        auto module = getOperation();
        mlir::RewritePatternSet copies(&getContext());
        copies.add<PrepareAggregateCopy>(&getContext());
        mlir::GreedyRewriteConfig config;
        config.setRegionSimplificationLevel(mlir::GreedySimplifyRegionLevel::Disabled);
        if (mlir::failed(mlir::applyPatternsGreedily(module, std::move(copies), config))) {
            signalPassFailure();
            return;
        }
        bool failed = false;
        module.walk([](mlir::Operation *operation) {
            mlir::Type source;
            if (auto success = mlir::dyn_cast<gloin::ResultSuccessOp>(operation))
                source = success.getValue().getType();
            if (auto value = mlir::dyn_cast<gloin::ResultValueOp>(operation))
                source = value.getOutcome().getType();
            if (auto result = mlir::dyn_cast_or_null<gloin::GloinResultType>(source))
                operation->setAttr("gloin.payload_source", mlir::TypeAttr::get(result.getValueType()));
        });
        module.walk([](mlir::Operation *operation) {
            if (auto binary = mlir::dyn_cast<gloin::CheckedIntegerBinaryOp>(operation))
                if (auto integer = mlir::dyn_cast<gloin::GloinIntegerType>(binary.getType());
                    integer && integer.getWidth() != integer_storage_bits(integer.getWidth()))
                    operation->setAttr(
                        "gloin.logical_width",
                        mlir::IntegerAttr::get(mlir::IntegerType::get(operation->getContext(), 32),
                                               integer.getWidth()));
            for (auto result : operation->getResults())
                if (auto integer = mlir::dyn_cast<gloin::GloinIntegerType>(result.getType())) {
                    auto storage = mlir::IntegerType::get(operation->getContext(),
                                                          integer_storage_bits(integer.getWidth()));
                    if (auto constant = mlir::dyn_cast<gloin::ConstantOp>(operation)) {
                        auto value =
                            mlir::cast<mlir::IntegerAttr>(constant.getValueAttr()).getValue();
                        value = integer.getSignedness() == gloin::IntegerSignedness::Signed
                                    ? value.sextOrTrunc(storage.getWidth())
                                    : value.zextOrTrunc(storage.getWidth());
                        constant.setValueAttr(mlir::IntegerAttr::get(storage, value));
                    }
                    result.setType(storage);
                }
        });
        module.walk([&](mlir::func::FuncOp function) {
            if (function.isExternal()) {
                std::function<bool(mlir::Type, unsigned)> needs_adapter = [&](mlir::Type type,
                                                                              unsigned depth) {
                    if (depth > 64)
                        return true;
                    if (auto integer = mlir::dyn_cast<gloin::GloinIntegerType>(type))
                        return integer.getWidth() != integer_storage_bits(integer.getWidth());
                    if (mlir::isa<gloin::GloinPackedArrayType, gloin::GloinPackedSliceType>(type))
                        return true;
                    if (auto array = mlir::dyn_cast<gloin::GloinArrayType>(type))
                        return needs_adapter(array.getElement(), depth + 1);
                    if (auto result = mlir::dyn_cast<gloin::GloinResultType>(type))
                        return needs_adapter(result.getValueType(), depth + 1);
                    if (auto record = mlir::dyn_cast<gloin::GloinStructType>(type)) {
                        auto declaration =
                            module.lookupSymbol<gloin::StructDefinitionOp>(record.getName());
                        if (!declaration || declaration->hasAttr("packed_order"))
                            return true;
                        for (auto field : declaration.getFieldSourceTypes())
                            if (needs_adapter(mlir::cast<mlir::TypeAttr>(field).getValue(),
                                              depth + 1))
                                return true;
                    }
                    return false;
                };
                for (auto type : function.getFunctionType().getInputs())
                    if (needs_adapter(type, 0))
                        failed = true;
                for (auto type : function.getFunctionType().getResults())
                    if (needs_adapter(type, 0))
                        failed = true;
                if (failed) {
                    function.emitError("packed or custom-width values at a foreign ABI require an "
                                       "explicit adapter");
                    return;
                }
            }
            auto inputs = function->getAttrOfType<mlir::ArrayAttr>("gloin.layout_inputs");
            auto results = function->getAttrOfType<mlir::ArrayAttr>("gloin.layout_results");
            if (!inputs && !results)
                return;
            if (!inputs || !results ||
                inputs.size() != function.getFunctionType().getNumInputs() ||
                results.size() != function.getFunctionType().getNumResults()) {
                function.emitOpError("has an invalid checked layout signature");
                failed = true;
                return;
            }
            llvm::SmallVector<mlir::Type> input_types;
            llvm::SmallVector<mlir::Type> result_types;
            for (auto attr : inputs) {
                auto type = mlir::dyn_cast<mlir::TypeAttr>(attr);
                if (!type) {
                    failed = true;
                    break;
                }
                input_types.push_back(type.getValue());
            }
            for (auto attr : results) {
                auto type = mlir::dyn_cast<mlir::TypeAttr>(attr);
                if (!type) {
                    failed = true;
                    break;
                }
                result_types.push_back(type.getValue());
            }
            if (failed) {
                function.emitOpError("has a non-type checked layout entry");
                return;
            }
            function.setType(mlir::FunctionType::get(module.getContext(), input_types,
                                                     result_types));
            if (!function.isExternal())
                for (auto [argument, type] : llvm::zip(function.getBody().front().getArguments(),
                                                       input_types))
                    argument.setType(type);
            function->removeAttr("gloin.layout_inputs");
            function->removeAttr("gloin.layout_results");
        });
        if (failed) { signalPassFailure(); return; }
        module.walk([&](mlir::func::CallOp call) {
            auto callee = module.lookupSymbol<mlir::func::FuncOp>(call.getCallee());
            if (!callee)
                return;
            for (auto [result, type] : llvm::zip(call.getResults(),
                                                  callee.getFunctionType().getResults()))
                result.setType(type);
        });
        module.walk([](gloin::EnumConstantOp constant) {
            constant.getValue().setType(constant.getLayoutType());
        });
        module.walk(
            [](gloin::MatchOp matching) { matching.getValue().setType(matching.getLayoutType()); });
        module.walk([](gloin::ArrayLiteralOp literal) {
            literal.getValue().setType(literal.getLayoutType());
        });
        module.walk([](gloin::RepeatArrayOp repeat) {
            repeat.getValue().setType(repeat.getLayoutType());
        });
        module.walk([](gloin::StructLiteralOp literal) {
            literal.getValue().setType(literal.getLayoutType());
        });
        module.walk([](gloin::PackedArrayLiteralOp literal) {
            literal.getValue().setType(literal.getLayoutType());
        });
        module.walk([](gloin::PackedArrayRepeatOp repeat) {
            repeat.getValue().setType(repeat.getLayoutType());
        });
        module.walk([](gloin::PackedArraySelectOp select) {
            select.getSlot().setType(packed_slot_layout(select.getContext()));
        });
        module.walk([](gloin::PackedSlotAddressOp address) {
            address.getAddress().setType(mlir::LLVM::LLVMPointerType::get(address.getContext()));
        });
        module.walk([](gloin::PackedSliceSelectOp select) {
            select.getSlot().setType(packed_slot_layout(select.getContext()));
        });
        module.walk([](gloin::PackedSliceFromArrayOp view) {
            view.getValue().setType(packed_slice_layout(view.getContext()));
        });
        module.walk([](gloin::PackedSliceSubrangeOp view) {
            view.getValue().setType(packed_slice_layout(view.getContext()));
        });
        module.walk(
            [](gloin::CheckedPackedViewOp view) { view.getValue().setType(view.getLayoutType()); });
        module.walk(
            [](gloin::InitializeSliceOp view) { view.getValue().setType(view.getLayoutType()); });
        module.walk(
            [](gloin::PackedElementLoadOp load) { load.getValue().setType(load.getLayoutType()); });
        module.walk([](gloin::PackedLiteralOp literal) {
            literal.getValue().setType(literal.getLayoutType());
        });
        module.walk(
            [](gloin::PackedExtractOp field) { field.getValue().setType(field.getLayoutType()); });
        module.walk(
            [](gloin::PackedLoadOp field) { field.getValue().setType(field.getLayoutType()); });
        module.walk([](gloin::ZeroedArrayOp zeroed) {
            zeroed.getValue().setType(zeroed.getLayoutType());
        });
        module.walk([](gloin::StringLiteralOp literal) {
            literal.getValue().setType(literal.getLayoutType());
        });
        module.walk([](gloin::ErrorLiteralOp literal) {
            literal.getValue().setType(literal.getLayoutType());
        });
        module.walk([](gloin::ErrorMessageOp message) {
            message.getMessage().setType(message.getLayoutType());
        });
        module.walk([](gloin::IntegerConvertOp conversion) {
            conversion.getResult().setType(conversion.getLayoutType());
        });
        module.walk([](gloin::ResultSuccessOp success) {
            success.getValue().setType(success.getLayoutType());
        });
        module.walk([](gloin::ResultFailureOp failure) {
            failure.getValue().setType(failure.getLayoutType());
        });
        module.walk([](gloin::ResultValueOp value) {
            value.getValue().setType(value.getLayoutType());
        });
        module.walk([](gloin::ResultErrorOp error) {
            error.getError().setType(error.getLayoutType());
        });
        module.walk([](gloin::SliceFromArrayOp slice) {
            slice.getValue().setType(slice.getLayoutType());
        });
        module.walk([](gloin::SliceFromPointerOp slice) {
            slice.getValue().setType(slice.getLayoutType());
        });
        module.walk([](gloin::SliceSubrangeOp slice) {
            slice.getValue().setType(slice.getLayoutType());
        });
        module.walk([](gloin::ExtractFieldOp field) {
            auto record = mlir::cast<mlir::LLVM::LLVMStructType>(field.getLayoutType());
            field.getValue().setType(record.getBody()[field.getIndex()]);
        });
        auto pointer_layout = mlir::LLVM::LLVMPointerType::get(module.getContext());
        module.walk(
            [&](gloin::PackedAddressOp field) { field.getAddress().setType(pointer_layout); });
        module.walk([&](gloin::NullOp null_value) {
            null_value.getValue().setType(pointer_layout);
        });
        module.walk([&](gloin::ArenaTypedPointerOp allocation) {
            allocation.getPointer().setType(pointer_layout);
        });
        module.walk([&](gloin::RawPlaceOp placement) {
            placement.getPointer().setType(pointer_layout);
        });
        module.walk([&](gloin::RawReserveOp reservation) {
            reservation.getPointer().setType(pointer_layout);
        });
        module.walk([&](gloin::RawPackedPointerOp view) {
            view.getPointer().setType(pointer_layout);
        });
        module.walk([&](gloin::PointerOffsetOp offset) {
            offset.getAddress().setType(pointer_layout);
        });
        module.walk([&](gloin::RequireNonNullOp check) {
            check.getCheckedPointer().setType(pointer_layout);
        });
        module.walk([&](gloin::StackAllocOp allocation) {
            allocation.getAddress().setType(pointer_layout);
        });
        module.walk([&](gloin::FieldAddressOp field) {
            field.getAddress().setType(pointer_layout);
        });
        module.walk([&](gloin::ArrayElementAddressOp element) {
            element.getAddress().setType(pointer_layout);
        });
        module.walk([&](gloin::SliceElementAddressOp element) {
            element.getAddress().setType(pointer_layout);
        });
        module.walk([](gloin::LoadOp load) {
            load.getValue().setType(load.getLayoutType());
        });
        llvm::SmallVector<mlir::Operation *> bridges;
        module.walk([&](mlir::Operation *op) {
            if (mlir::isa<gloin::FromLayoutOp, gloin::ToLayoutOp>(op))
                bridges.push_back(op);
        });
        for (auto *op : bridges) {
            op->getResult(0).replaceAllUsesWith(op->getOperand(0));
            op->erase();
        }
        // Keep nominal layouts available to memory-operation verification.
        module->removeAttr("gloin.checked");
    }
};

bool enum_storage(mlir::Type type) {
    auto record = mlir::dyn_cast<mlir::LLVM::LLVMStructType>(type);
    return record && !record.isOpaque() && record.getBody().size() == 1 &&
           record.getBody().front().isInteger(32);
}

struct LowerAbiCall : mlir::OpRewritePattern<gloin::AbiCallOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::AbiCallOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto module = op->getParentOfType<mlir::ModuleOp>();
        auto function = module.lookupSymbol<mlir::LLVM::LLVMFuncOp>(op.getCallee());
        if (!function)
            return mlir::failure();
        auto call = rewriter.create<mlir::LLVM::CallOp>(op.getLoc(), function, op.getArgs());
        rewriter.replaceOp(op, call.getResults());
        return mlir::success();
    }
};

struct LowerEndianConvert : mlir::OpRewritePattern<gloin::EndianConvertOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::EndianConvertOp op,
                                        mlir::PatternRewriter &rewriter) const override {
        if (op.getInput().getType() != op.getResult().getType())
            return mlir::failure();
        rewriter.replaceOp(op, op.getInput());
        return mlir::success();
    }
};

struct LowerIntegerConvert : mlir::OpRewritePattern<gloin::IntegerConvertOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::IntegerConvertOp op,
                                        mlir::PatternRewriter &rewriter) const override {
        auto source = mlir::cast<gloin::GloinIntegerType>(op.getSourceType());
        auto target = mlir::cast<gloin::GloinIntegerType>(op.getTargetType());
        auto loc = op.getLoc();
        auto wide_type = rewriter.getIntegerType(65);
        mlir::Value wide =
            source.getSignedness() == gloin::IntegerSignedness::Signed
                ? mlir::Value(rewriter.create<mlir::arith::ExtSIOp>(loc, wide_type, op.getInput()))
                : mlir::Value(rewriter.create<mlir::arith::ExtUIOp>(loc, wide_type, op.getInput()));
        bool signed_target = target.getSignedness() == gloin::IntegerSignedness::Signed;
        auto minimum = signed_target ? llvm::APInt::getSignedMinValue(target.getWidth()).sext(65)
                                     : llvm::APInt(65, 0);
        auto maximum = signed_target ? llvm::APInt::getSignedMaxValue(target.getWidth()).zext(65)
                                     : llvm::APInt::getMaxValue(target.getWidth()).zext(65);
        auto low = rewriter.create<mlir::arith::ConstantOp>(
            loc, rewriter.getIntegerAttr(wide_type, minimum));
        auto high = rewriter.create<mlir::arith::ConstantOp>(
            loc, rewriter.getIntegerAttr(wide_type, maximum));
        auto above =
            rewriter.create<mlir::arith::CmpIOp>(loc, mlir::arith::CmpIPredicate::sge, wide, low);
        auto below =
            rewriter.create<mlir::arith::CmpIOp>(loc, mlir::arith::CmpIPredicate::sle, wide, high);
        auto within = rewriter.create<mlir::arith::AndIOp>(loc, above, below);
        auto conditional =
            rewriter.create<mlir::scf::IfOp>(loc, mlir::TypeRange{op.getType()}, within, true);
        {
            mlir::OpBuilder::InsertionGuard guard(rewriter);
            rewriter.setInsertionPointToStart(&conditional.getThenRegion().front());
            auto layout = mlir::cast<mlir::LLVM::LLVMStructType>(op.getLayoutType());
            auto converted = rewriter.create<mlir::arith::TruncIOp>(loc, layout.getBody()[1], wide);
            auto success = rewriter.create<gloin::ResultSuccessOp>(
                loc, op.getType(), mlir::ValueRange{converted},
                mlir::TypeAttr::get(op.getLayoutType()));
            success->setAttr("gloin.payload_source", mlir::TypeAttr::get(target));
            rewriter.create<mlir::scf::YieldOp>(loc, success.getResult());
            rewriter.setInsertionPointToStart(&conditional.getElseRegion().front());
            auto failure = rewriter.create<gloin::ResultFailureOp>(
                loc, op.getType(), op.getOverflowError(), mlir::TypeAttr::get(op.getLayoutType()));
            rewriter.create<mlir::scf::YieldOp>(loc, failure.getResult());
        }
        rewriter.replaceOp(op, conditional.getResults());
        return mlir::success();
    }
};

// Scalars are numeric SSA values. Aggregate SSA values already contain encoded
// fields: copying/loading/storing them never decodes or re-encodes their leaves.
// Construction and extraction cross the scalar/aggregate representation boundary.
struct IntegerRepresentation {
    bool little;
    mlir::Value convert(mlir::PatternRewriter &rewriter, mlir::Location loc, mlir::Value value,
                        mlir::Type source, bool decoding = false) const {
        auto integer = mlir::dyn_cast<gloin::GloinIntegerType>(source);
        if (integer && integer.getWidth() != integer_storage_bits(integer.getWidth())) {
            auto narrow = rewriter.create<mlir::arith::TruncIOp>(
                loc, rewriter.getIntegerType(integer.getWidth()), value);
            if (decoding && integer.getSignedness() == gloin::IntegerSignedness::Signed)
                return rewriter.create<mlir::arith::ExtSIOp>(loc, value.getType(), narrow);
            return rewriter.create<mlir::arith::ExtUIOp>(loc, value.getType(), narrow);
        }
        if (integer && integer.getWidth() > 8 &&
            integer.getEndianness() != gloin::Endianness::Native &&
            (integer.getEndianness() == gloin::Endianness::Little) != little)
            return rewriter.create<mlir::LLVM::ByteSwapOp>(loc, value);
        return value;
    }
};

struct LowerErrorLiteral : mlir::OpRewritePattern<gloin::ErrorLiteralOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::ErrorLiteralOp op,
                                        mlir::PatternRewriter &rewriter) const override {
        mlir::Value value = rewriter.create<mlir::LLVM::ZeroOp>(op.getLoc(), op.getLayoutType());
        value = rewriter.create<mlir::LLVM::InsertValueOp>(op.getLoc(), value, op.getMessage(),
                                                           llvm::ArrayRef<int64_t>{0});
        value = rewriter.create<mlir::LLVM::InsertValueOp>(op.getLoc(), value, op.getCode(),
                                                           llvm::ArrayRef<int64_t>{1});
        value = rewriter.create<mlir::LLVM::InsertValueOp>(op.getLoc(), value, op.getOsError(),
                                                           llvm::ArrayRef<int64_t>{2});
        rewriter.replaceOp(op, value);
        return mlir::success();
    }
};

struct LowerErrorMessage : mlir::OpRewritePattern<gloin::ErrorMessageOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::ErrorMessageOp op,
                                        mlir::PatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<mlir::LLVM::ExtractValueOp>(op, op.getError(),
                                                                llvm::ArrayRef<int64_t>{0});
        return mlir::success();
    }
};

template <typename Op, int Index> struct LowerErrorCode : mlir::OpRewritePattern<Op> {
    using mlir::OpRewritePattern<Op>::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(Op op, mlir::PatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<mlir::LLVM::ExtractValueOp>(op, op.getError(),
                                                                llvm::ArrayRef<int64_t>{Index});
        return mlir::success();
    }
};

struct LowerResultSuccess : mlir::OpRewritePattern<gloin::ResultSuccessOp> {
    const IntegerRepresentation &representation;
    LowerResultSuccess(mlir::MLIRContext *context, const IntegerRepresentation &representation)
        : OpRewritePattern(context), representation(representation) {}
    mlir::LogicalResult matchAndRewrite(gloin::ResultSuccessOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto zero = rewriter.create<mlir::LLVM::ZeroOp>(op.getLoc(), op.getLayoutType());
        if (op.getPayload().empty()) {
            rewriter.replaceOp(op, zero.getResult());
            return mlir::success();
        }
        mlir::Value payload = op.getPayload()[0];
        if (auto source = op->getAttrOfType<mlir::TypeAttr>("gloin.payload_source"))
            payload = representation.convert(rewriter, op.getLoc(), payload, source.getValue());
        auto value = rewriter.create<mlir::LLVM::InsertValueOp>(
            op.getLoc(), zero.getResult(), payload, llvm::ArrayRef<int64_t>{1});
        rewriter.replaceOp(op, value.getResult());
        return mlir::success();
    }
};

struct LowerResultFailure : mlir::OpRewritePattern<gloin::ResultFailureOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::ResultFailureOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto zero = rewriter.create<mlir::LLVM::ZeroOp>(op.getLoc(), op.getLayoutType());
        auto tag = rewriter.create<mlir::arith::ConstantIntOp>(op.getLoc(), 1, 1);
        auto tagged = rewriter.create<mlir::LLVM::InsertValueOp>(
            op.getLoc(), zero.getResult(), tag.getResult(), llvm::ArrayRef<int64_t>{0});
        auto layout = mlir::cast<mlir::LLVM::LLVMStructType>(op.getLayoutType());
        auto value = rewriter.create<mlir::LLVM::InsertValueOp>(
            op.getLoc(), tagged.getResult(), op.getError(),
            llvm::ArrayRef<int64_t>{static_cast<int64_t>(layout.getBody().size() - 1)});
        rewriter.replaceOp(op, value.getResult());
        return mlir::success();
    }
};

struct LowerResultIsError : mlir::OpRewritePattern<gloin::ResultIsErrorOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::ResultIsErrorOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<mlir::LLVM::ExtractValueOp>(
            op, op.getValue(), llvm::ArrayRef<int64_t>{0});
        return mlir::success();
    }
};

struct LowerResultValue : mlir::OpRewritePattern<gloin::ResultValueOp> {
    const IntegerRepresentation &representation;
    LowerResultValue(mlir::MLIRContext *context, const IntegerRepresentation &representation)
        : OpRewritePattern(context), representation(representation) {}
    mlir::LogicalResult matchAndRewrite(gloin::ResultValueOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto tag = rewriter.create<mlir::LLVM::ExtractValueOp>(
            op.getLoc(), op.getOutcome(), llvm::ArrayRef<int64_t>{0});
        auto false_value = rewriter.create<mlir::arith::ConstantIntOp>(op.getLoc(), 0, 1);
        auto success = rewriter.create<mlir::arith::CmpIOp>(
            op.getLoc(), mlir::arith::CmpIPredicate::eq, tag, false_value);
        rewriter.create<gloin::AssertOp>(op.getLoc(), success);
        mlir::Value payload = rewriter.create<mlir::LLVM::ExtractValueOp>(
            op.getLoc(), op.getOutcome(), llvm::ArrayRef<int64_t>{1});
        if (auto source = op->getAttrOfType<mlir::TypeAttr>("gloin.payload_source"))
            payload =
                representation.convert(rewriter, op.getLoc(), payload, source.getValue(), true);
        rewriter.replaceOp(op, payload);
        return mlir::success();
    }
};

struct LowerResultError : mlir::OpRewritePattern<gloin::ResultErrorOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::ResultErrorOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto layout = mlir::cast<mlir::LLVM::LLVMStructType>(op.getOutcome().getType());
        auto tag = rewriter.create<mlir::LLVM::ExtractValueOp>(
            op.getLoc(), op.getOutcome(), llvm::ArrayRef<int64_t>{0});
        rewriter.create<gloin::AssertOp>(op.getLoc(), tag);
        rewriter.replaceOpWithNewOp<mlir::LLVM::ExtractValueOp>(
            op, op.getOutcome(),
            llvm::ArrayRef<int64_t>{static_cast<int64_t>(layout.getBody().size() - 1)});
        return mlir::success();
    }
};

struct LowerEnumConstant : mlir::OpRewritePattern<gloin::EnumConstantOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::EnumConstantOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        if (!enum_storage(op.getValue().getType()))
            return mlir::failure();
        auto zero = rewriter.create<mlir::LLVM::ZeroOp>(op.getLoc(), op.getValue().getType());
        auto tag = rewriter.create<mlir::arith::ConstantIntOp>(
            op.getLoc(), op.getTagAttr().getInt(), 32);
        auto value = rewriter.create<mlir::LLVM::InsertValueOp>(
            op.getLoc(), zero, tag, llvm::ArrayRef<int64_t>{0});
        rewriter.replaceOp(op, value);
        return mlir::success();
    }
};

struct LowerGloinConstant : mlir::OpRewritePattern<gloin::ConstantOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::ConstantOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto value = mlir::dyn_cast<mlir::TypedAttr>(op.getValueAttr());
        if (!value || !mlir::isa<mlir::IntegerAttr, mlir::FloatAttr>(value) ||
            value.getType() != op.getResult().getType())
            return mlir::failure();
        rewriter.replaceOpWithNewOp<mlir::arith::ConstantOp>(
            op, op.getResult().getType(), value);
        return mlir::success();
    }
};

struct LowerGloinAssert : mlir::OpRewritePattern<gloin::AssertOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::AssertOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto *block = op->getBlock();
        auto *success = rewriter.splitBlock(block, std::next(op->getIterator()));
        auto *failure = rewriter.createBlock(block->getParent(), success->getIterator());
        rewriter.setInsertionPointToEnd(block);
        rewriter.create<mlir::cf::CondBranchOp>(
            op.getLoc(), op.getCondition(), success, mlir::ValueRange{}, failure,
            mlir::ValueRange{});
        rewriter.setInsertionPointToStart(failure);
        rewriter.create<mlir::LLVM::Trap>(op.getLoc());
        rewriter.create<mlir::LLVM::UnreachableOp>(op.getLoc());
        rewriter.eraseOp(op);
        return mlir::success();
    }
};

struct LowerExactIntegerWiden : mlir::OpRewritePattern<gloin::ExactIntegerWidenOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::ExactIntegerWidenOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        if (op.getIsSigned())
            rewriter.replaceOpWithNewOp<mlir::arith::ExtSIOp>(
                op, op.getResult().getType(), op.getInput());
        else
            rewriter.replaceOpWithNewOp<mlir::arith::ExtUIOp>(
                op, op.getResult().getType(), op.getInput());
        return mlir::success();
    }
};

struct LowerCheckedIntegerBinary : mlir::OpRewritePattern<gloin::CheckedIntegerBinaryOp> {
    const GloinRangeProofs &proofs;
    LowerCheckedIntegerBinary(mlir::MLIRContext *context, const GloinRangeProofs &proofs)
        : OpRewritePattern(context), proofs(proofs) {}
    mlir::LogicalResult matchAndRewrite(gloin::CheckedIntegerBinaryOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto lhs = op.getLhs();
        auto rhs = op.getRhs();
        auto type = mlir::cast<mlir::IntegerType>(lhs.getType());
        if (auto width = op->getAttrOfType<mlir::IntegerAttr>("gloin.logical_width")) {
            auto narrow = rewriter.getIntegerType(width.getInt());
            auto a = rewriter.create<mlir::arith::TruncIOp>(loc, narrow, lhs);
            auto b = rewriter.create<mlir::arith::TruncIOp>(loc, narrow, rhs);
            auto checked = rewriter.create<gloin::CheckedIntegerBinaryOp>(
                loc, narrow, a, b, op.getKindAttr(), op.getIsSignedAttr());
            if (op.getIsSigned())
                rewriter.replaceOpWithNewOp<mlir::arith::ExtSIOp>(op, type, checked);
            else
                rewriter.replaceOpWithNewOp<mlir::arith::ExtUIOp>(op, type, checked);
            return mlir::success();
        }
        auto kind = op.getKind();
        if (proofs.arithmetic.contains(op)) {
            if (kind == "+") rewriter.replaceOpWithNewOp<mlir::arith::AddIOp>(op, lhs, rhs);
            else if (kind == "-") rewriter.replaceOpWithNewOp<mlir::arith::SubIOp>(op, lhs, rhs);
            else if (kind == "*") rewriter.replaceOpWithNewOp<mlir::arith::MulIOp>(op, lhs, rhs);
            else if (kind == "/") rewriter.replaceOpWithNewOp<mlir::arith::DivUIOp>(op, lhs, rhs);
            else rewriter.replaceOpWithNewOp<mlir::arith::RemUIOp>(op, lhs, rhs);
            return mlir::success();
        }
        auto constant = [&](llvm::APInt value) -> mlir::Value {
            return rewriter.create<mlir::arith::ConstantOp>(
                loc, type, rewriter.getIntegerAttr(type, value));
        };
        auto assert_condition = [&](mlir::Value condition) {
            rewriter.create<gloin::AssertOp>(loc, condition);
        };

        if (kind == "/" || kind == "%") {
            auto zero = constant(llvm::APInt(type.getWidth(), 0));
            assert_condition(rewriter.create<mlir::arith::CmpIOp>(
                loc, mlir::arith::CmpIPredicate::ne, rhs, zero));
            if (op.getIsSigned()) {
                auto minimum = constant(llvm::APInt::getSignedMinValue(type.getWidth()));
                auto minus_one = constant(llvm::APInt::getAllOnes(type.getWidth()));
                auto not_minimum = rewriter.create<mlir::arith::CmpIOp>(
                    loc, mlir::arith::CmpIPredicate::ne, lhs, minimum);
                auto not_minus_one = rewriter.create<mlir::arith::CmpIOp>(
                    loc, mlir::arith::CmpIPredicate::ne, rhs, minus_one);
                assert_condition(rewriter.create<mlir::arith::OrIOp>(
                    loc, not_minimum, not_minus_one));
            }
            mlir::Value result;
            if (kind == "/")
                result = op.getIsSigned()
                             ? mlir::Value(rewriter.create<mlir::arith::DivSIOp>(loc, lhs, rhs))
                             : mlir::Value(rewriter.create<mlir::arith::DivUIOp>(loc, lhs, rhs));
            else
                result = op.getIsSigned()
                             ? mlir::Value(rewriter.create<mlir::arith::RemSIOp>(loc, lhs, rhs))
                             : mlir::Value(rewriter.create<mlir::arith::RemUIOp>(loc, lhs, rhs));
            rewriter.replaceOp(op, result);
            return mlir::success();
        }

        // Keep the source width and ask LLVM for the exact overflow bit. In
        // particular, i64 arithmetic must not expand into i128 arithmetic and
        // truncate/extend comparisons that the optimizer has to reconstruct.
        auto outcome_type = mlir::LLVM::LLVMStructType::getLiteral(
            op.getContext(), {type, rewriter.getI1Type()});
        mlir::Value outcome;
        if (kind == "+")
            outcome = op.getIsSigned()
                          ? mlir::Value(rewriter.create<mlir::LLVM::SAddWithOverflowOp>(
                                loc, outcome_type, lhs, rhs))
                          : mlir::Value(rewriter.create<mlir::LLVM::UAddWithOverflowOp>(
                                loc, outcome_type, lhs, rhs));
        else if (kind == "-")
            outcome = op.getIsSigned()
                          ? mlir::Value(rewriter.create<mlir::LLVM::SSubWithOverflowOp>(
                                loc, outcome_type, lhs, rhs))
                          : mlir::Value(rewriter.create<mlir::LLVM::USubWithOverflowOp>(
                                loc, outcome_type, lhs, rhs));
        else
            outcome = op.getIsSigned()
                          ? mlir::Value(rewriter.create<mlir::LLVM::SMulWithOverflowOp>(
                                loc, outcome_type, lhs, rhs))
                          : mlir::Value(rewriter.create<mlir::LLVM::UMulWithOverflowOp>(
                                loc, outcome_type, lhs, rhs));
        auto result = rewriter.create<mlir::LLVM::ExtractValueOp>(
            loc, outcome, llvm::ArrayRef<int64_t>{0});
        auto overflow = rewriter.create<mlir::LLVM::ExtractValueOp>(
            loc, outcome, llvm::ArrayRef<int64_t>{1});
        auto truth = rewriter.create<mlir::arith::ConstantIntOp>(loc, 1, 1);
        assert_condition(rewriter.create<mlir::arith::XOrIOp>(loc, overflow, truth));
        rewriter.replaceOp(op, result);
        return mlir::success();
    }
};

struct LowerRequireFinite : mlir::OpRewritePattern<gloin::RequireFiniteOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::RequireFiniteOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto type = op.getValue().getType();
        const auto &semantics = type.isF32() ? llvm::APFloat::IEEEsingle()
                                           : llvm::APFloat::IEEEdouble();
        auto largest = llvm::APFloat::getLargest(semantics);
        auto upper = rewriter.create<mlir::arith::ConstantOp>(
            op.getLoc(), type, rewriter.getFloatAttr(type, largest));
        largest.changeSign();
        auto lower = rewriter.create<mlir::arith::ConstantOp>(
            op.getLoc(), type, rewriter.getFloatAttr(type, largest));
        auto above_lower = rewriter.create<mlir::arith::CmpFOp>(
            op.getLoc(), mlir::arith::CmpFPredicate::OGE, op.getValue(), lower);
        auto below_upper = rewriter.create<mlir::arith::CmpFOp>(
            op.getLoc(), mlir::arith::CmpFPredicate::OLE, op.getValue(), upper);
        auto finite = rewriter.create<mlir::arith::AndIOp>(op.getLoc(), above_lower, below_upper);
        rewriter.replaceOpWithNewOp<gloin::AssertOp>(op, finite);
        return mlir::success();
    }
};

struct LowerCheckedFloatBinary : mlir::OpRewritePattern<gloin::CheckedFloatBinaryOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::CheckedFloatBinaryOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto lhs = op.getLhs();
        auto rhs = op.getRhs();
        auto type = lhs.getType();
        auto kind = op.getKind();
        const auto &semantics = type.isF32() ? llvm::APFloat::IEEEsingle()
                                              : llvm::APFloat::IEEEdouble();
        auto constant = [&](llvm::APFloat value) -> mlir::Value {
            return rewriter.create<mlir::arith::ConstantOp>(
                loc, type, rewriter.getFloatAttr(type, value));
        };
        if (kind == "/") {
            auto zero = constant(llvm::APFloat::getZero(semantics));
            auto nonzero = rewriter.create<mlir::arith::CmpFOp>(
                loc, mlir::arith::CmpFPredicate::ONE, rhs, zero);
            rewriter.create<gloin::AssertOp>(loc, nonzero);
        }
        mlir::Value result;
        if (kind == "+")
            result = rewriter.create<mlir::arith::AddFOp>(loc, lhs, rhs);
        else if (kind == "-")
            result = rewriter.create<mlir::arith::SubFOp>(loc, lhs, rhs);
        else if (kind == "*")
            result = rewriter.create<mlir::arith::MulFOp>(loc, lhs, rhs);
        else
            result = rewriter.create<mlir::arith::DivFOp>(loc, lhs, rhs);
        rewriter.create<gloin::RequireFiniteOp>(loc, result);
        rewriter.replaceOp(op, result);
        return mlir::success();
    }
};

struct LowerCheckedIntegerCompare
    : mlir::OpRewritePattern<gloin::CheckedIntegerCompareOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(
        gloin::CheckedIntegerCompareOp op,
        mlir::PatternRewriter &rewriter) const override {
        using Predicate = mlir::arith::CmpIPredicate;
        const auto kind = op.getKind();
        Predicate predicate = Predicate::eq;
        if (kind == "!=")
            predicate = Predicate::ne;
        else if (kind == "<")
            predicate = op.getIsSigned() ? Predicate::slt : Predicate::ult;
        else if (kind == "<=")
            predicate = op.getIsSigned() ? Predicate::sle : Predicate::ule;
        else if (kind == ">")
            predicate = op.getIsSigned() ? Predicate::sgt : Predicate::ugt;
        else if (kind == ">=")
            predicate = op.getIsSigned() ? Predicate::sge : Predicate::uge;
        rewriter.replaceOpWithNewOp<mlir::arith::CmpIOp>(
            op, predicate, op.getLhs(), op.getRhs());
        return mlir::success();
    }
};

struct LowerCheckedFloatCompare
    : mlir::OpRewritePattern<gloin::CheckedFloatCompareOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(
        gloin::CheckedFloatCompareOp op,
        mlir::PatternRewriter &rewriter) const override {
        using Predicate = mlir::arith::CmpFPredicate;
        const auto kind = op.getKind();
        Predicate predicate = Predicate::OEQ;
        if (kind == "!=")
            predicate = Predicate::UNE;
        else if (kind == "<")
            predicate = Predicate::OLT;
        else if (kind == "<=")
            predicate = Predicate::OLE;
        else if (kind == ">")
            predicate = Predicate::OGT;
        else if (kind == ">=")
            predicate = Predicate::OGE;
        rewriter.replaceOpWithNewOp<mlir::arith::CmpFOp>(
            op, predicate, op.getLhs(), op.getRhs());
        return mlir::success();
    }
};

struct LowerArrayLiteral : mlir::OpRewritePattern<gloin::ArrayLiteralOp> {
    const IntegerRepresentation &representation;
    LowerArrayLiteral(mlir::MLIRContext *context, const IntegerRepresentation &representation)
        : OpRewritePattern(context), representation(representation) {}
    mlir::LogicalResult matchAndRewrite(gloin::ArrayLiteralOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        mlir::Value value = rewriter.create<mlir::LLVM::ZeroOp>(
            op.getLoc(), op.getValue().getType());
        auto element_source = mlir::cast<gloin::GloinArrayType>(op.getSourceType()).getElement();
        for (auto [index, element] : llvm::enumerate(op.getElements()))
            value = rewriter.create<mlir::LLVM::InsertValueOp>(
                op.getLoc(), value, representation.convert(rewriter, op.getLoc(), element, element_source),
                llvm::ArrayRef<int64_t>{static_cast<int64_t>(index)});
        rewriter.replaceOp(op, value);
        return mlir::success();
    }
};

struct LowerRepeatArray : mlir::OpRewritePattern<gloin::RepeatArrayOp> {
    const IntegerRepresentation &representation;
    LowerRepeatArray(mlir::MLIRContext *context, const IntegerRepresentation &representation)
        : OpRewritePattern(context), representation(representation) {}
    mlir::LogicalResult matchAndRewrite(gloin::RepeatArrayOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto array = mlir::cast<mlir::LLVM::LLVMArrayType>(op.getLayoutType());
        auto element = representation.convert(rewriter, op.getLoc(), op.getElement(),
            mlir::cast<gloin::GloinArrayType>(op.getSourceType()).getElement());
        auto one = rewriter.create<mlir::arith::ConstantIntOp>(op.getLoc(), 1, 64);
        auto zero = rewriter.create<mlir::arith::ConstantIntOp>(op.getLoc(), 0, 64);
        auto count = rewriter.create<mlir::arith::ConstantIntOp>(
            op.getLoc(), array.getNumElements(), 64);
        auto function = op->getParentOfType<mlir::func::FuncOp>();
        if (!function)
            return mlir::failure();
        mlir::Value address;
        {
            mlir::OpBuilder::InsertionGuard guard(rewriter);
            rewriter.setInsertionPointToStart(&function.getBody().front());
            auto one_entry = rewriter.create<mlir::arith::ConstantIntOp>(op.getLoc(), 1, 64);
            address = rewriter.create<mlir::LLVM::AllocaOp>(
                op.getLoc(), mlir::LLVM::LLVMPointerType::get(op.getContext()),
                op.getLayoutType(), one_entry, 0);
        }
        auto loop = rewriter.create<mlir::scf::ForOp>(op.getLoc(), zero, count, one);
        {
            mlir::OpBuilder::InsertionGuard guard(rewriter);
            rewriter.setInsertionPointToStart(loop.getBody());
            auto slot = rewriter.create<mlir::LLVM::GEPOp>(
                op.getLoc(), address.getType(), op.getLayoutType(), address,
                llvm::ArrayRef<mlir::LLVM::GEPArg>{0, loop.getInductionVar()});
            rewriter.create<mlir::LLVM::StoreOp>(op.getLoc(), element, slot);
        }
        rewriter.replaceOpWithNewOp<mlir::LLVM::LoadOp>(
            op, op.getLayoutType(), address);
        return mlir::success();
    }
};

struct LowerArrayFill : mlir::OpRewritePattern<gloin::ArrayFillOp> {
    const IntegerRepresentation &representation;
    LowerArrayFill(mlir::MLIRContext *context, const IntegerRepresentation &representation)
        : OpRewritePattern(context), representation(representation) {}
    mlir::LogicalResult matchAndRewrite(gloin::ArrayFillOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        // Derive the repetition count from the verified array dimensions.
        // Check zero dimensions first so even enormous empty shapes stay empty.
        llvm::SmallVector<uint64_t> dimensions;
        auto type = op.getLayoutType();
        do {
            auto array = mlir::cast<mlir::LLVM::LLVMArrayType>(type);
            if (array.getNumElements() == 0) {
                rewriter.eraseOp(op);
                return mlir::success();
            }
            dimensions.push_back(array.getNumElements());
            type = array.getElementType();
        } while (type != op.getElementType());
        uint64_t count = 1;
        for (auto dimension : dimensions) {
            if (dimension > static_cast<uint64_t>(INT64_MAX) / count)
                return op.emitOpError("flattened repetition count exceeds the signed index range");
            count *= dimension;
        }
        auto length = rewriter.create<mlir::arith::ConstantIntOp>(op.getLoc(), count, 64);
        auto element = representation.convert(rewriter, op.getLoc(), op.getElement(),
                                               op.getElementSourceType());
        // Only a byte element is a byte pattern. Wider integers, floats,
        // booleans, pointers and records use typed stores with the proper stride.
        if (op.getElementType().isInteger(8)) {
            rewriter.create<mlir::LLVM::MemsetOp>(
                op.getLoc(), op.getAddress(), op.getElement(), length, false);
        } else {
            auto zero = rewriter.create<mlir::arith::ConstantIntOp>(op.getLoc(), 0, 64);
            auto one = rewriter.create<mlir::arith::ConstantIntOp>(op.getLoc(), 1, 64);
            auto loop = rewriter.create<mlir::scf::ForOp>(op.getLoc(), zero, length, one);
            mlir::OpBuilder::InsertionGuard guard(rewriter);
            rewriter.setInsertionPointToStart(loop.getBody());
            auto address = rewriter.create<mlir::LLVM::GEPOp>(
                op.getLoc(), op.getAddress().getType(), op.getElementType(),
                op.getAddress(), llvm::ArrayRef<mlir::LLVM::GEPArg>{loop.getInductionVar()});
            rewriter.create<mlir::LLVM::StoreOp>(op.getLoc(), element, address);
        }
        rewriter.eraseOp(op);
        return mlir::success();
    }
};

struct LowerStructLiteral : mlir::OpRewritePattern<gloin::StructLiteralOp> {
    const IntegerRepresentation &representation;
    LowerStructLiteral(mlir::MLIRContext *context, const IntegerRepresentation &representation)
        : OpRewritePattern(context), representation(representation) {}
    mlir::LogicalResult matchAndRewrite(gloin::StructLiteralOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        mlir::Value value = rewriter.create<mlir::LLVM::ZeroOp>(
            op.getLoc(), op.getValue().getType());
        for (auto [field, index, source] : llvm::zip(op.getFields(), op.getIndicesAttr().asArrayRef(),
                                                   op.getFieldSourceTypes()))
            value = rewriter.create<mlir::LLVM::InsertValueOp>(
                op.getLoc(), value,
                representation.convert(rewriter, op.getLoc(), field,
                                       mlir::cast<mlir::TypeAttr>(source).getValue()),
                llvm::ArrayRef<int64_t>{index});
        rewriter.replaceOp(op, value);
        return mlir::success();
    }
};

struct LowerZeroedArray : mlir::OpRewritePattern<gloin::ZeroedArrayOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::ZeroedArrayOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<mlir::LLVM::ZeroOp>(
            op, op.getValue().getType());
        return mlir::success();
    }
};

struct LowerStringLiteral : mlir::OpRewritePattern<gloin::StringLiteralOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::StringLiteralOp op,
                                        mlir::PatternRewriter &rewriter) const override {
        auto undef = rewriter.create<mlir::LLVM::UndefOp>(op.getLoc(), op.getLayoutType());
        auto data = rewriter.create<mlir::LLVM::InsertValueOp>(
            op.getLoc(), undef, op.getData(), llvm::ArrayRef<int64_t>{0});
        rewriter.replaceOpWithNewOp<mlir::LLVM::InsertValueOp>(
            op, data, op.getLength(), llvm::ArrayRef<int64_t>{1});
        return mlir::success();
    }
};

struct LowerNull : mlir::OpRewritePattern<gloin::NullOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::NullOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<mlir::LLVM::ZeroOp>(
            op, op.getValue().getType());
        return mlir::success();
    }
};

struct LowerArenaTypedPointer : mlir::OpRewritePattern<gloin::ArenaTypedPointerOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::ArenaTypedPointerOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto target = mlir::cast<gloin::GloinPointerType>(op.getSourceType());
        if (!target.getNullable()) {
            auto zero = rewriter.create<mlir::LLVM::ZeroOp>(
                op.getLoc(), op.getStorage().getType());
            auto nonnull = rewriter.create<mlir::LLVM::ICmpOp>(
                op.getLoc(), mlir::LLVM::ICmpPredicate::ne, op.getStorage(), zero);
            rewriter.create<gloin::AssertOp>(op.getLoc(), nonnull);
        }
        rewriter.replaceOp(op, op.getStorage());
        return mlir::success();
    }
};

struct LowerRawPackedPointer : mlir::OpRewritePattern<gloin::RawPackedPointerOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::RawPackedPointerOp op,
                                       mlir::PatternRewriter &rewriter) const override {
        rewriter.replaceOp(op, op.getStorage());
        return mlir::success();
    }
};

struct LowerRawReserve : mlir::OpRewritePattern<gloin::RawReserveOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::RawReserveOp op,
                                        mlir::PatternRewriter &rewriter) const override {
        auto target = native_target_layout();
        if (!target)
            return op.emitError(llvm::toString(target.takeError()));
        auto layout =
            measure_type_layout(op.getElementType(), llvm::DataLayout(target->data_layout));
        if (!layout)
            return op.emitError(llvm::toString(layout.takeError()));
        if (layout->size > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
            return op.emitError("raw element size exceeds the signed range");
        const auto loc = op.getLoc();
        auto null = rewriter.create<mlir::LLVM::ZeroOp>(loc, op.getStorage().getType());
        auto zero = rewriter.create<mlir::arith::ConstantIntOp>(loc, 0, 64);
        auto nonnull = rewriter.create<mlir::LLVM::ICmpOp>(loc, mlir::LLVM::ICmpPredicate::ne,
                                                           op.getStorage(), null);
        auto count_valid = rewriter.create<mlir::arith::CmpIOp>(
            loc, mlir::arith::CmpIPredicate::sge, op.getCount(), zero);
        auto bytes_valid = rewriter.create<mlir::arith::CmpIOp>(
            loc, mlir::arith::CmpIPredicate::sge, op.getAvailable(), zero);
        mlir::Value enough = rewriter.create<mlir::arith::AndIOp>(loc, count_valid, bytes_valid);
        if (layout->size != 0) {
            auto size = rewriter.create<mlir::arith::ConstantIntOp>(loc, layout->size, 64);
            // Divide the byte budget, avoiding overflow in count * element_size.
            auto capacity = rewriter.create<mlir::arith::DivUIOp>(loc, op.getAvailable(), size);
            auto fits = rewriter.create<mlir::arith::CmpIOp>(loc, mlir::arith::CmpIPredicate::ule,
                                                             op.getCount(), capacity);
            enough = rewriter.create<mlir::arith::AndIOp>(loc, enough, fits);
        }
        auto address =
            rewriter.create<mlir::LLVM::PtrToIntOp>(loc, rewriter.getI64Type(), op.getStorage());
        auto alignment = rewriter.create<mlir::arith::ConstantIntOp>(loc, layout->alignment, 64);
        auto remainder = rewriter.create<mlir::arith::RemUIOp>(loc, address, alignment);
        auto aligned = rewriter.create<mlir::arith::CmpIOp>(loc, mlir::arith::CmpIPredicate::eq,
                                                            remainder, zero);
        auto valid = rewriter.create<mlir::arith::AndIOp>(
            loc, rewriter.create<mlir::arith::AndIOp>(loc, nonnull, enough), aligned);
        rewriter.replaceOpWithNewOp<mlir::arith::SelectOp>(op, valid, op.getStorage(), null);
        return mlir::success();
    }
};

struct LowerRawIsAligned : mlir::OpRewritePattern<gloin::RawIsAlignedOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::RawIsAlignedOp op,
                                        mlir::PatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto zero = rewriter.create<mlir::arith::ConstantIntOp>(loc, 0, 64);
        auto one = rewriter.create<mlir::arith::ConstantIntOp>(loc, 1, 64);
        auto mask = rewriter.create<mlir::arith::SubIOp>(loc, op.getAlignment(), one);
        auto power_bits = rewriter.create<mlir::arith::AndIOp>(loc, op.getAlignment(), mask);
        auto power = rewriter.create<mlir::arith::CmpIOp>(loc, mlir::arith::CmpIPredicate::eq,
                                                          power_bits, zero);
        auto positive = rewriter.create<mlir::arith::CmpIOp>(loc, mlir::arith::CmpIPredicate::sgt,
                                                             op.getAlignment(), zero);
        auto address =
            rewriter.create<mlir::LLVM::PtrToIntOp>(loc, rewriter.getI64Type(), op.getStorage());
        auto nonnull = rewriter.create<mlir::arith::CmpIOp>(loc, mlir::arith::CmpIPredicate::ne,
                                                            address, zero);
        auto bits = rewriter.create<mlir::arith::AndIOp>(loc, address, mask);
        auto aligned =
            rewriter.create<mlir::arith::CmpIOp>(loc, mlir::arith::CmpIPredicate::eq, bits, zero);
        auto valid = rewriter.create<mlir::arith::AndIOp>(loc, power, positive);
        auto present = rewriter.create<mlir::arith::AndIOp>(loc, nonnull, aligned);
        rewriter.replaceOpWithNewOp<mlir::arith::AndIOp>(op, valid, present);
        return mlir::success();
    }
};

struct LowerRawPlace : mlir::OpRewritePattern<gloin::RawPlaceOp> {
    const IntegerRepresentation &representation;
    LowerRawPlace(mlir::MLIRContext *context, const IntegerRepresentation &representation)
        : OpRewritePattern(context), representation(representation) {}
    mlir::LogicalResult matchAndRewrite(gloin::RawPlaceOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto target = native_target_layout();
        if (!target) {
            op.emitError(llvm::toString(target.takeError()));
            return mlir::failure();
        }
        auto layout = measure_type_layout(op.getElementType(),
                                          llvm::DataLayout(target->data_layout));
        if (!layout || layout->size > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
            if (!layout)
                op.emitError(llvm::toString(layout.takeError()));
            else
                op.emitError("raw element size exceeds the signed range");
            return mlir::failure();
        }
        auto null = rewriter.create<mlir::LLVM::ZeroOp>(op.getLoc(),
                                                       op.getStorage().getType());
        auto nonnull = rewriter.create<mlir::LLVM::ICmpOp>(
            op.getLoc(), mlir::LLVM::ICmpPredicate::ne, op.getStorage(), null);
        auto bytes = rewriter.create<mlir::arith::ConstantIntOp>(
            op.getLoc(), layout->size, 64);
        auto enough = rewriter.create<mlir::arith::CmpIOp>(
            op.getLoc(), mlir::arith::CmpIPredicate::sge, op.getAvailable(), bytes);
        auto address = rewriter.create<mlir::LLVM::PtrToIntOp>(
            op.getLoc(), rewriter.getI64Type(), op.getStorage());
        auto alignment = rewriter.create<mlir::arith::ConstantIntOp>(
            op.getLoc(), layout->alignment, 64);
        auto remainder = rewriter.create<mlir::arith::RemUIOp>(
            op.getLoc(), address, alignment);
        auto zero = rewriter.create<mlir::arith::ConstantIntOp>(op.getLoc(), 0, 64);
        auto aligned = rewriter.create<mlir::arith::CmpIOp>(
            op.getLoc(), mlir::arith::CmpIPredicate::eq, remainder, zero);
        auto valid = rewriter.create<mlir::arith::AndIOp>(
            op.getLoc(), rewriter.create<mlir::arith::AndIOp>(op.getLoc(), nonnull, enough),
            aligned);
        auto selected = rewriter.create<mlir::arith::SelectOp>(
            op.getLoc(), valid, op.getStorage(), null);
        auto conditional = rewriter.create<mlir::scf::IfOp>(op.getLoc(), valid, false);
        {
            mlir::OpBuilder::InsertionGuard guard(rewriter);
            rewriter.setInsertionPointToStart(conditional.thenBlock());
            auto initial = representation.convert(rewriter, op.getLoc(), op.getInitial(),
                                                   op.getElementSourceType());
            rewriter.create<mlir::LLVM::StoreOp>(op.getLoc(), initial, selected);
        }
        rewriter.replaceOp(op, selected);
        return mlir::success();
    }
};

struct LowerRawPadding : mlir::OpRewritePattern<gloin::RawPaddingOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::RawPaddingOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto target = native_target_layout();
        if (!target) {
            op.emitError(llvm::toString(target.takeError()));
            return mlir::failure();
        }
        auto layout = measure_type_layout(op.getElementType(),
                                          llvm::DataLayout(target->data_layout));
        if (!layout) {
            op.emitError(llvm::toString(layout.takeError()));
            return mlir::failure();
        }
        auto alignment = rewriter.create<mlir::arith::ConstantIntOp>(
            op.getLoc(), layout->alignment, 64);
        auto address = rewriter.create<mlir::LLVM::PtrToIntOp>(
            op.getLoc(), rewriter.getI64Type(), op.getStorage());
        auto remainder = rewriter.create<mlir::arith::RemUIOp>(
            op.getLoc(), address, alignment);
        auto difference = rewriter.create<mlir::arith::SubIOp>(
            op.getLoc(), alignment, remainder);
        rewriter.replaceOpWithNewOp<mlir::arith::RemUIOp>(
            op, difference, alignment);
        return mlir::success();
    }
};

struct LowerPointerOffset : mlir::OpRewritePattern<gloin::PointerOffsetOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::PointerOffsetOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto null = rewriter.create<mlir::LLVM::ZeroOp>(op.getLoc(), op.getBase().getType());
        auto nonnull = rewriter.create<mlir::LLVM::ICmpOp>(
            op.getLoc(), mlir::LLVM::ICmpPredicate::ne, op.getBase(), null);
        rewriter.create<gloin::AssertOp>(op.getLoc(), nonnull);
        rewriter.replaceOpWithNewOp<mlir::LLVM::GEPOp>(
            op, op.getAddress().getType(), op.getElementType(), op.getBase(),
            llvm::ArrayRef<mlir::LLVM::GEPArg>{op.getOffset()});
        return mlir::success();
    }
};

struct LowerRequireNonNull : mlir::OpRewritePattern<gloin::RequireNonNullOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::RequireNonNullOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto null = rewriter.create<mlir::LLVM::ZeroOp>(op.getLoc(), op.getPointer().getType());
        auto nonnull = rewriter.create<mlir::LLVM::ICmpOp>(
            op.getLoc(), mlir::LLVM::ICmpPredicate::ne, op.getPointer(), null);
        rewriter.create<gloin::AssertOp>(op.getLoc(), nonnull);
        rewriter.replaceOp(op, op.getPointer());
        return mlir::success();
    }
};

struct LowerPointerCompare : mlir::OpRewritePattern<gloin::PointerCompareOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::PointerCompareOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<mlir::LLVM::ICmpOp>(
            op, op.getNotEqual() ? mlir::LLVM::ICmpPredicate::ne
                                : mlir::LLVM::ICmpPredicate::eq,
            op.getLhs(), op.getRhs());
        return mlir::success();
    }
};

struct LowerCopyBackward : mlir::OpRewritePattern<gloin::CopyBackwardOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::CopyBackwardOp op,
                                        mlir::PatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<mlir::LLVM::ICmpOp>(op, mlir::LLVM::ICmpPredicate::ugt,
                                                        op.getDestination(), op.getSource());
        return mlir::success();
    }
};

struct LowerArrayElementAddress : mlir::OpRewritePattern<gloin::ArrayElementAddressOp> {
    const GloinRangeProofs &proofs;
    LowerArrayElementAddress(mlir::MLIRContext *context, const GloinRangeProofs &proofs)
        : OpRewritePattern(context), proofs(proofs) {}
    mlir::LogicalResult matchAndRewrite(gloin::ArrayElementAddressOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto array = mlir::cast<mlir::LLVM::LLVMArrayType>(op.getArrayType());
        auto length = rewriter.create<mlir::arith::ConstantIntOp>(
            op.getLoc(), array.getNumElements(), 64);
        auto in_bounds = rewriter.create<mlir::arith::CmpIOp>(
            op.getLoc(), mlir::arith::CmpIPredicate::ult, op.getIndex(), length);
        if (!proofs.bounds.contains(op))
            rewriter.create<gloin::AssertOp>(op.getLoc(), in_bounds);
        rewriter.replaceOpWithNewOp<mlir::LLVM::GEPOp>(
            op, op.getAddress().getType(), op.getArrayType(), op.getBase(),
            llvm::ArrayRef<mlir::LLVM::GEPArg>{0, op.getIndex()});
        return mlir::success();
    }
};

mlir::Value checked_slice_range(mlir::PatternRewriter &rewriter, mlir::Location location,
                                mlir::Value start, mlir::Value end, mlir::Value length) {
    auto ordered = rewriter.create<mlir::arith::CmpIOp>(
        location, mlir::arith::CmpIPredicate::ule, start, end);
    auto bounded = rewriter.create<mlir::arith::CmpIOp>(
        location, mlir::arith::CmpIPredicate::ule, end, length);
    rewriter.create<gloin::AssertOp>(location, ordered);
    rewriter.create<gloin::AssertOp>(location, bounded);
    return rewriter.create<mlir::arith::SubIOp>(location, end, start);
}

mlir::Value slice_descriptor(mlir::PatternRewriter &rewriter, mlir::Location location,
                             mlir::Type type, mlir::Value pointer, mlir::Value length) {
    auto zero = rewriter.create<mlir::LLVM::ZeroOp>(location, type);
    auto with_pointer = rewriter.create<mlir::LLVM::InsertValueOp>(
        location, zero, pointer, llvm::ArrayRef<int64_t>{0});
    return rewriter.create<mlir::LLVM::InsertValueOp>(
        location, with_pointer, length, llvm::ArrayRef<int64_t>{1});
}

struct LowerSliceFromArray : mlir::OpRewritePattern<gloin::SliceFromArrayOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::SliceFromArrayOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto array = mlir::cast<mlir::LLVM::LLVMArrayType>(op.getArrayType());
        auto capacity = rewriter.create<mlir::arith::ConstantIntOp>(
            op.getLoc(), array.getNumElements(), 64);
        auto length = checked_slice_range(rewriter, op.getLoc(), op.getStart(), op.getEnd(),
                                          capacity);
        auto pointer = rewriter.create<mlir::LLVM::GEPOp>(
            op.getLoc(), mlir::LLVM::LLVMPointerType::get(op.getContext()), op.getArrayType(),
            op.getBase(), llvm::ArrayRef<mlir::LLVM::GEPArg>{0, op.getStart()});
        rewriter.replaceOp(op, slice_descriptor(rewriter, op.getLoc(), op.getLayoutType(),
                                                pointer, length));
        return mlir::success();
    }
};

struct LowerSliceSubrange : mlir::OpRewritePattern<gloin::SliceSubrangeOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::SliceSubrangeOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto zero = rewriter.create<mlir::arith::ConstantIntOp>(op.getLoc(), 0, 64);
        for (auto [bound, is_signed] : {std::pair{op.getStart(), op.getStartSigned()},
                                        std::pair{op.getEnd(), op.getEndSigned()}}) {
            if (is_signed)
                rewriter.create<gloin::AssertOp>(
                    op.getLoc(), rewriter.create<mlir::arith::CmpIOp>(
                                     op.getLoc(), mlir::arith::CmpIPredicate::sge, bound, zero));
        }
        auto pointer = rewriter.create<mlir::LLVM::ExtractValueOp>(
            op.getLoc(), op.getBase(), llvm::ArrayRef<int64_t>{0});
        auto capacity = rewriter.create<mlir::LLVM::ExtractValueOp>(
            op.getLoc(), op.getBase(), llvm::ArrayRef<int64_t>{1});
        auto length = checked_slice_range(rewriter, op.getLoc(), op.getStart(), op.getEnd(),
                                          capacity);
        auto first = rewriter.create<mlir::LLVM::GEPOp>(
            op.getLoc(), pointer.getType(), op.getElementType(), pointer,
            llvm::ArrayRef<mlir::LLVM::GEPArg>{op.getStart()});
        rewriter.replaceOp(op, slice_descriptor(rewriter, op.getLoc(), op.getLayoutType(),
                                                first, length));
        return mlir::success();
    }
};

struct LowerSliceFromPointer : mlir::OpRewritePattern<gloin::SliceFromPointerOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::SliceFromPointerOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto zero = rewriter.create<mlir::arith::ConstantIntOp>(op.getLoc(), 0, 64);
        auto nonnegative = rewriter.create<mlir::arith::CmpIOp>(
            op.getLoc(), mlir::arith::CmpIPredicate::sge, op.getStart(), zero);
        rewriter.create<gloin::AssertOp>(op.getLoc(), nonnegative);
        auto end_nonnegative = rewriter.create<mlir::arith::CmpIOp>(
            op.getLoc(), mlir::arith::CmpIPredicate::sge, op.getEnd(), zero);
        rewriter.create<gloin::AssertOp>(op.getLoc(), end_nonnegative);
        auto ordered = rewriter.create<mlir::arith::CmpIOp>(
            op.getLoc(), mlir::arith::CmpIPredicate::ule, op.getStart(), op.getEnd());
        rewriter.create<gloin::AssertOp>(op.getLoc(), ordered);
        auto length = rewriter.create<mlir::arith::SubIOp>(
            op.getLoc(), op.getEnd(), op.getStart());
        auto null_pointer = rewriter.create<mlir::LLVM::ZeroOp>(op.getLoc(),
                                                               op.getBase().getType());
        auto nonnull = rewriter.create<mlir::LLVM::ICmpOp>(
            op.getLoc(), mlir::LLVM::ICmpPredicate::ne, op.getBase(), null_pointer);
        auto empty = rewriter.create<mlir::arith::CmpIOp>(
            op.getLoc(), mlir::arith::CmpIPredicate::eq, length, zero);
        rewriter.create<gloin::AssertOp>(
            op.getLoc(), rewriter.create<mlir::arith::OrIOp>(op.getLoc(), nonnull, empty));
        auto first = rewriter.create<mlir::LLVM::GEPOp>(
            op.getLoc(), op.getBase().getType(), op.getElementType(), op.getBase(),
            llvm::ArrayRef<mlir::LLVM::GEPArg>{op.getStart()});
        rewriter.replaceOp(op, slice_descriptor(rewriter, op.getLoc(), op.getLayoutType(),
                                                first, length));
        return mlir::success();
    }
};

struct LowerSliceElementAddress : mlir::OpRewritePattern<gloin::SliceElementAddressOp> {
    const GloinRangeProofs &proofs;
    LowerSliceElementAddress(mlir::MLIRContext *context, const GloinRangeProofs &proofs)
        : OpRewritePattern(context), proofs(proofs) {}
    mlir::LogicalResult matchAndRewrite(gloin::SliceElementAddressOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto pointer = rewriter.create<mlir::LLVM::ExtractValueOp>(
            op.getLoc(), op.getBase(), llvm::ArrayRef<int64_t>{0});
        auto length = rewriter.create<mlir::LLVM::ExtractValueOp>(
            op.getLoc(), op.getBase(), llvm::ArrayRef<int64_t>{1});
        auto in_bounds = rewriter.create<mlir::arith::CmpIOp>(
            op.getLoc(), mlir::arith::CmpIPredicate::ult, op.getIndex(), length);
        // An unsigned bounds proof alone does not reject a negative signed
        // index when a zero-sized element slice has more than INT64_MAX slots.
        if (op.getIndexSigned()) {
            auto zero = rewriter.create<mlir::arith::ConstantIntOp>(op.getLoc(), 0, 64);
            rewriter.create<gloin::AssertOp>(
                op.getLoc(),
                rewriter.create<mlir::arith::CmpIOp>(op.getLoc(), mlir::arith::CmpIPredicate::sge,
                                                     op.getIndex(), zero));
        }
        if (!proofs.bounds.contains(op))
            rewriter.create<gloin::AssertOp>(op.getLoc(), in_bounds);
        rewriter.replaceOpWithNewOp<mlir::LLVM::GEPOp>(
            op, op.getAddress().getType(), op.getElementType(), pointer,
            llvm::ArrayRef<mlir::LLVM::GEPArg>{op.getIndex()});
        return mlir::success();
    }
};

struct LowerSliceLength : mlir::OpRewritePattern<gloin::SliceLengthOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::SliceLengthOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        const int64_t field = mlir::isa<gloin::GloinPackedSliceType>(op.getSourceType()) ? 2 : 1;
        rewriter.replaceOpWithNewOp<mlir::LLVM::ExtractValueOp>(op, op.getBase(),
                                                                llvm::ArrayRef<int64_t>{field});
        return mlir::success();
    }
};

struct LowerInitializeSlice : mlir::OpRewritePattern<gloin::InitializeSliceOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::InitializeSliceOp op,
                                        mlir::PatternRewriter &rewriter) const override {
        auto source = mlir::dyn_cast<gloin::GloinSliceType>(op.getSourceType());
        if (!source)
            return mlir::failure(); // Packed storage has a separate representation lowering.
        auto target = native_target_layout();
        if (!target)
            return op.emitError(llvm::toString(target.takeError()));
        auto layout =
            measure_type_layout(op.getElementType(), llvm::DataLayout(target->data_layout));
        if (!layout)
            return op.emitError(llvm::toString(layout.takeError()));
        if (layout->size > INT64_MAX)
            return op.emitError("slice element size exceeds the signed byte range");
        auto loc = op.getLoc();
        auto zero = rewriter.create<mlir::arith::ConstantIntOp>(loc, 0, 64);
        auto bytes_valid = rewriter.create<mlir::arith::CmpIOp>(
            loc, mlir::arith::CmpIPredicate::sge, op.getAvailable(), zero);
        rewriter.create<gloin::AssertOp>(loc, bytes_valid);
        auto alignment = rewriter.create<mlir::arith::ConstantIntOp>(loc, layout->alignment, 64);
        auto aligned = rewriter.create<gloin::RawIsAlignedOp>(loc, rewriter.getI1Type(),
                                                              op.getStorage(), alignment);
        rewriter.create<gloin::AssertOp>(loc, aligned);
        // Empty values have no representation bytes. Their captured initializer
        // has already run, even when count spans the full unsigned range.
        if (layout->size != 0) {
            auto size = rewriter.create<mlir::arith::ConstantIntOp>(loc, layout->size, 64);
            auto capacity = rewriter.create<mlir::arith::DivUIOp>(loc, op.getAvailable(), size);
            auto enough = rewriter.create<mlir::arith::CmpIOp>(loc, mlir::arith::CmpIPredicate::ule,
                                                               op.getCount(), capacity);
            rewriter.create<gloin::AssertOp>(loc, enough);
            auto pointer =
                gloin::GloinPointerType::get(op.getContext(), source.getElement(), false, false);
            rewriter.create<gloin::ArenaFillOp>(
                loc, op.getStorage(), op.getFill(), op.getCount(), mlir::TypeAttr::get(pointer),
                mlir::TypeAttr::get(source.getElement()), op.getElementTypeAttr());
        }
        rewriter.replaceOp(op, slice_descriptor(rewriter, loc, op.getLayoutType(), op.getStorage(),
                                                op.getCount()));
        return mlir::success();
    }
};

struct LowerArenaFill : mlir::OpRewritePattern<gloin::ArenaFillOp> {
    const IntegerRepresentation &representation;
    LowerArenaFill(mlir::MLIRContext *context, const IntegerRepresentation &representation)
        : OpRewritePattern(context), representation(representation) {}
    mlir::LogicalResult matchAndRewrite(gloin::ArenaFillOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto fill = representation.convert(rewriter, op.getLoc(), op.getFill(),
                                            op.getElementSourceType());
        auto zero = rewriter.create<mlir::arith::ConstantIntOp>(op.getLoc(), 0, 64);
        auto one = rewriter.create<mlir::arith::ConstantIntOp>(op.getLoc(), 1, 64);
        auto loop = rewriter.create<mlir::scf::ForOp>(op.getLoc(), zero, op.getCount(), one);
        {
            mlir::OpBuilder::InsertionGuard guard(rewriter);
            rewriter.setInsertionPointToStart(loop.getBody());
            auto address = rewriter.create<mlir::LLVM::GEPOp>(
                op.getLoc(), op.getBase().getType(), op.getElementType(), op.getBase(),
                llvm::ArrayRef<mlir::LLVM::GEPArg>{loop.getInductionVar()});
            rewriter.create<mlir::LLVM::StoreOp>(op.getLoc(), fill, address);
        }
        rewriter.eraseOp(op);
        return mlir::success();
    }
};

struct LowerStackAlloc : mlir::OpRewritePattern<gloin::StackAllocOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::StackAllocOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto one = rewriter.create<mlir::LLVM::ConstantOp>(
            op.getLoc(), rewriter.getI64Type(), rewriter.getI64IntegerAttr(1));
        rewriter.replaceOpWithNewOp<mlir::LLVM::AllocaOp>(
            op, op.getAddress().getType(), op.getElementType(), one, 0);
        return mlir::success();
    }
};

struct LowerCopy : mlir::OpRewritePattern<gloin::CopyOp> {
    const llvm::DataLayout &layout;
    LowerCopy(mlir::MLIRContext *context, const llvm::DataLayout &layout)
        : OpRewritePattern(context), layout(layout) {}
    mlir::LogicalResult matchAndRewrite(gloin::CopyOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto measured = measure_type_layout(op.getLayoutType(), layout);
        if (!measured)
            return op.emitOpError(llvm::toString(measured.takeError()));
        auto bytes = rewriter.create<mlir::arith::ConstantIntOp>(op.getLoc(), measured->size, 64);
        rewriter.create<mlir::LLVM::MemmoveOp>(
            op.getLoc(), op.getDestination(), op.getSource(), bytes, false);
        rewriter.eraseOp(op);
        return mlir::success();
    }
};

struct LowerLoad : mlir::OpRewritePattern<gloin::LoadOp> {
    const IntegerRepresentation &representation;
    LowerLoad(mlir::MLIRContext *context, const IntegerRepresentation &representation)
        : OpRewritePattern(context), representation(representation) {}
    mlir::LogicalResult matchAndRewrite(gloin::LoadOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto loaded = rewriter.create<mlir::LLVM::LoadOp>(
            op.getLoc(), op.getValue().getType(), op.getAddress());
        rewriter.replaceOp(
            op, representation.convert(rewriter, op.getLoc(), loaded, op.getSourceType(), true));
        return mlir::success();
    }
};

bool is_zero_array_initializer(mlir::Value value) {
    return mlir::isa<mlir::LLVM::LLVMArrayType>(value.getType()) && value.getDefiningOp() &&
           mlir::isa<gloin::ZeroedArrayOp, mlir::LLVM::ZeroOp>(value.getDefiningOp());
}

struct LowerStore : mlir::OpRewritePattern<gloin::StoreOp> {
    const IntegerRepresentation &representation;
    LowerStore(mlir::MLIRContext *context, const IntegerRepresentation &representation)
        : OpRewritePattern(context), representation(representation) {}
    mlir::LogicalResult matchAndRewrite(gloin::StoreOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        // Do not ask SelectionDAG to split large zero aggregates into thousands
        // of scalar stores. Zeroed arrays have all-zero physical representations
        // (including null pointers and empty counted strings) on our targets.
        auto value = op.getValue();
        // A verified literal initializes every field. Its padding starts at
        // zero too. Materialized struct copies still preserve all source bytes.
        auto literal = value.getDefiningOp<gloin::StructLiteralOp>();
        if (is_zero_array_initializer(value) ||
            (literal && !literal.getFields().empty() &&
             llvm::all_of(literal.getFields(), is_zero_array_initializer))) {
            auto target = native_target_layout();
            if (!target) {
                op.emitError(llvm::toString(target.takeError()));
                return mlir::failure();
            }
            auto layout = measure_type_layout(value.getType(), llvm::DataLayout(target->data_layout));
            if (!layout) {
                op.emitError(llvm::toString(layout.takeError()));
                return mlir::failure();
            }
            auto zero = rewriter.create<mlir::arith::ConstantIntOp>(op.getLoc(), 0, 8);
            auto bytes = rewriter.create<mlir::arith::ConstantIntOp>(op.getLoc(), layout->size, 64);
            rewriter.create<mlir::LLVM::MemsetOp>(op.getLoc(), op.getAddress(), zero, bytes, false);
            rewriter.eraseOp(op);
            return mlir::success();
        }
        auto encoded = representation.convert(rewriter, op.getLoc(), op.getValue(),
                                                op.getSourceType());
        rewriter.create<mlir::LLVM::StoreOp>(op.getLoc(), encoded, op.getAddress());
        rewriter.eraseOp(op);
        return mlir::success();
    }
};

struct LowerFieldAddress : mlir::OpRewritePattern<gloin::FieldAddressOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::FieldAddressOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<mlir::LLVM::GEPOp>(
            op, op.getAddress().getType(), op.getStructType(), op.getBase(),
            llvm::ArrayRef<mlir::LLVM::GEPArg>{0, static_cast<int32_t>(op.getIndex())});
        return mlir::success();
    }
};

struct LowerExtractField : mlir::OpRewritePattern<gloin::ExtractFieldOp> {
    const IntegerRepresentation &representation;
    LowerExtractField(mlir::MLIRContext *context, const IntegerRepresentation &representation)
        : OpRewritePattern(context), representation(representation) {}
    mlir::LogicalResult matchAndRewrite(gloin::ExtractFieldOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        auto field = rewriter.create<mlir::LLVM::ExtractValueOp>(
            op.getLoc(), op.getAggregate(),
            llvm::ArrayRef<int64_t>{static_cast<int64_t>(op.getIndex())});
        rewriter.replaceOp(op, representation.convert(rewriter, op.getLoc(), field,
                                                      op.getFieldSourceType(), true));
        return mlir::success();
    }
};

struct LowerEnumCompare : mlir::OpRewritePattern<gloin::EnumCompareOp> {
    using OpRewritePattern::OpRewritePattern;
    mlir::LogicalResult matchAndRewrite(gloin::EnumCompareOp op,
                                         mlir::PatternRewriter &rewriter) const override {
        if (op.getLhs().getType() != op.getRhs().getType() ||
            !enum_storage(op.getLhs().getType()))
            return mlir::failure();
        auto left = rewriter.create<mlir::LLVM::ExtractValueOp>(
            op.getLoc(), op.getLhs(), llvm::ArrayRef<int64_t>{0});
        auto right = rewriter.create<mlir::LLVM::ExtractValueOp>(
            op.getLoc(), op.getRhs(), llvm::ArrayRef<int64_t>{0});
        auto predicate = op.getNotEqual() ? mlir::arith::CmpIPredicate::ne
                                         : mlir::arith::CmpIPredicate::eq;
        rewriter.replaceOpWithNewOp<mlir::arith::CmpIOp>(op, predicate, left, right);
        return mlir::success();
    }
};

struct LowerGloinCorePass
    : mlir::PassWrapper<LowerGloinCorePass, mlir::OperationPass<mlir::ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(LowerGloinCorePass)
    void runOnOperation() override {
        auto module = getOperation();
        auto layout = module->getAttrOfType<mlir::StringAttr>("llvm.data_layout");
        std::string layout_text;
        if (layout) {
            layout_text = layout.getValue().str();
        } else {
            auto target = native_target_layout();
            if (!target) {
                module.emitError(llvm::toString(target.takeError()));
                signalPassFailure();
                return;
            }
            layout_text = target->data_layout;
        }
        auto data_layout = llvm::DataLayout::parse(layout_text);
        if (!data_layout) {
            module.emitError(llvm::toString(data_layout.takeError()));
            signalPassFailure();
            return;
        }
        const IntegerRepresentation representation{data_layout->isLittleEndian()};
        auto proofs = prove_gloin_ranges(getOperation());
        promote_gloin_float_locals(getOperation());
        remove_proven_gloin_float_checks(getOperation());
        combine_gloin_float_checks(getOperation());
        version_gloin_float_batches(getOperation(), proofs);
        // Rewriting can erase a proven operation and allocate a new checked
        // operation at the same address (notably exact-width arithmetic).
        // Never let the new operation inherit the old operation's proof.
        struct ProofListener : mlir::RewriterBase::Listener {
            GloinRangeProofs &proofs;
            explicit ProofListener(GloinRangeProofs &proofs) : proofs(proofs) {}
            void notifyOperationErased(mlir::Operation *op) override {
                proofs.arithmetic.erase(op);
                proofs.bounds.erase(op);
            }
            void notifyOperationModified(mlir::Operation *op) override {
                notifyOperationErased(op);
            }
        } listener(proofs);
        mlir::RewritePatternSet patterns(&getContext());
        populate_selection_lowering(patterns);
        populate_packed_lowering(patterns, data_layout->isLittleEndian(), proofs);
        patterns.add<LowerCheckedIntegerBinary, LowerArrayElementAddress,
                     LowerSliceElementAddress>(&getContext(), proofs);
        patterns.add<LowerInitializeSlice>(&getContext());
        patterns.add<LowerLoad, LowerStore, LowerArrayFill, LowerArenaFill,
                     LowerRawPlace, LowerResultSuccess, LowerResultValue,
                     LowerArrayLiteral, LowerRepeatArray, LowerStructLiteral,
                     LowerExtractField>(&getContext(), representation);
        patterns.add<LowerCopy>(&getContext(), *data_layout);
        patterns
            .add<LowerAbiCall, LowerErrorLiteral, LowerErrorMessage,
                 LowerErrorCode<gloin::ErrorCodeOp, 1>, LowerErrorCode<gloin::ErrorOsErrorOp, 2>,
                 LowerResultFailure, LowerResultIsError, LowerResultError, LowerGloinConstant,
                 LowerGloinAssert, LowerExactIntegerWiden, LowerEndianConvert, LowerIntegerConvert,
                 LowerCheckedFloatBinary, LowerRequireFinite, LowerCheckedIntegerCompare,
                 LowerCheckedFloatCompare, LowerZeroedArray, LowerStringLiteral, LowerNull,
                 LowerArenaTypedPointer, LowerRawReserve, LowerRawPackedPointer, LowerRawPadding,
                 LowerRawIsAligned, LowerPointerOffset, LowerRequireNonNull, LowerPointerCompare,
                 LowerCopyBackward, LowerSliceFromArray, LowerSliceFromPointer, LowerSliceSubrange,
                 LowerSliceLength, LowerStackAlloc, LowerFieldAddress, LowerEnumConstant,
                 LowerEnumCompare>(&getContext());
        mlir::GreedyRewriteConfig config;
        config.setListener(&listener);
        if (mlir::failed(mlir::applyPatternsGreedily(getOperation(), std::move(patterns), config)))
            signalPassFailure();
        for (auto definition : llvm::make_early_inc_range(module.getOps<gloin::StructDefinitionOp>()))
            definition.erase();
    }
};

void record_error(Diagnostics &diagnostics, DiagnosticStage stage, mlir::Location location,
                  std::string message, const std::shared_ptr<const SourceFile> &source) {
    SourceSpan span;
    std::optional<DiagnosticPosition> position;
    if (auto file = location->findInstanceOf<mlir::FileLineColLoc>()) {
        position = DiagnosticPosition{file.getFilename().str(), file.getLine(), file.getColumn()};
        if (source && source->name == position->filename && position->line > 0 &&
            position->line <= source->line_starts.size() && position->column > 0) {
            auto offset = source->line_starts[position->line - 1] + position->column - 1;
            if (offset <= source->text.size())
                span = {source, offset, offset};
        }
    }
    diagnostics.error(stage, std::move(span), std::move(message), std::move(position));
}

bool check_legality(mlir::ModuleOp module, bool final) {
    bool valid = true;
    const bool checked_module = !final && module->hasAttr("gloin.checked");
    if (!final)
        module.walk([&](mlir::func::FuncOp function) {
            auto inputs = function->getAttrOfType<mlir::ArrayAttr>("gloin.layout_inputs");
            auto results = function->getAttrOfType<mlir::ArrayAttr>("gloin.layout_results");
            const auto signature = function.getFunctionType();
            bool has_source_types = false;
            for (auto type : signature.getInputs())
                has_source_types |= type.getDialect().getNamespace() == "gloin";
            for (auto type : signature.getResults())
                has_source_types |= type.getDialect().getNamespace() == "gloin";
            if (!inputs && !results && !has_source_types)
                return;
            if (!inputs || !results || inputs.size() != signature.getNumInputs() ||
                results.size() != signature.getNumResults()) {
                function.emitOpError("checked source types require a complete layout signature");
                valid = false;
                return;
            }
            auto check_entry = [&](mlir::Type source, mlir::Attribute attribute) {
                auto layout = mlir::dyn_cast<mlir::TypeAttr>(attribute);
                if (!layout || !gloin::matchesSourceStorage(function, source, layout.getValue()) ||
                    !mlir::LLVM::isCompatibleType(layout.getValue())) {
                    function.emitOpError("source type disagrees with its checked layout signature");
                    valid = false;
                }
            };
            for (auto [source, layout] : llvm::zip(signature.getInputs(), inputs))
                check_entry(source, layout);
            for (auto [source, layout] : llvm::zip(signature.getResults(), results))
                check_entry(source, layout);
        });
    module.walk([&](mlir::Operation *op) {
        const auto dialect = op->getName().getDialectNamespace();
        if (checked_module && mlir::isa<mlir::LLVM::CallOp>(op)) {
            op->emitError("checked source must call runtime functions through gloin.abi_call");
            valid = false;
        }
        if (checked_module) {
            if (auto constant = mlir::dyn_cast<gloin::EnumConstantOp>(op);
                constant && constant.getValue().getType() != constant.getSourceType()) {
                op->emitError("checked enum construction must produce a nominal SSA value");
                valid = false;
            }
            if (auto compare = mlir::dyn_cast<gloin::EnumCompareOp>(op);
                compare && (compare.getLhs().getType() != compare.getSourceType() ||
                            compare.getRhs().getType() != compare.getSourceType())) {
                op->emitError("checked enum comparison requires nominal SSA operands");
                valid = false;
            }
            if (auto literal = mlir::dyn_cast<gloin::ArrayLiteralOp>(op);
                literal && literal.getValue().getType() != literal.getSourceType()) {
                op->emitError("checked array literal requires a source-typed result");
                valid = false;
            }
            if (auto repeat = mlir::dyn_cast<gloin::RepeatArrayOp>(op);
                repeat && repeat.getValue().getType() != repeat.getSourceType()) {
                op->emitError("checked repeated array requires a source-typed result");
                valid = false;
            }
            if (auto literal = mlir::dyn_cast<gloin::StructLiteralOp>(op);
                literal && literal.getValue().getType() != literal.getSourceType()) {
                op->emitError("checked struct literal requires a nominal SSA result");
                valid = false;
            }
            if (auto zeroed = mlir::dyn_cast<gloin::ZeroedArrayOp>(op);
                zeroed && zeroed.getValue().getType() != zeroed.getSourceType()) {
                op->emitError("checked zeroed array requires a source-typed result");
                valid = false;
            }
            if (auto literal = mlir::dyn_cast<gloin::StringLiteralOp>(op);
                literal && literal.getValue().getType() != literal.getSourceType()) {
                op->emitError("checked string literal requires a source-typed result");
                valid = false;
            }
            if (auto field = mlir::dyn_cast<gloin::ExtractFieldOp>(op);
                field && (field.getAggregate().getType() != field.getSourceType() ||
                          field.getValue().getType() != field.getFieldSourceType())) {
                op->emitError("checked field extraction requires source-typed operands and result");
                valid = false;
            }
            if (auto null_value = mlir::dyn_cast<gloin::NullOp>(op);
                null_value && null_value.getValue().getType() != null_value.getSourceType()) {
                op->emitError("checked null construction requires a source pointer result");
                valid = false;
            }
            if (auto allocation = mlir::dyn_cast<gloin::ArenaTypedPointerOp>(op);
                allocation &&
                    (allocation.getPointer().getType() != allocation.getSourceType() ||
                     !mlir::isa<gloin::GloinPointerType>(
                         allocation.getStorage().getType()))) {
                op->emitError("checked arena allocation requires typed raw storage and result");
                valid = false;
            }
            if (auto placement = mlir::dyn_cast<gloin::RawPlaceOp>(op);
                placement &&
                    (placement.getPointer().getType() != placement.getSourceType() ||
                     !mlir::isa<gloin::GloinPointerType>(
                         placement.getStorage().getType()))) {
                op->emitError("checked raw placement requires typed storage and result");
                valid = false;
            }
            if (auto view = mlir::dyn_cast<gloin::RawPackedPointerOp>(op);
                view && (view.getPointer().getType() != view.getSourceType() ||
                         !mlir::isa<gloin::GloinPointerType>(view.getStorage().getType()))) {
                op->emitError("checked packed byte access requires typed storage and result");
                valid = false;
            }
            if (auto reservation = mlir::dyn_cast<gloin::RawReserveOp>(op);
                reservation &&
                (reservation.getPointer().getType() != reservation.getSourceType() ||
                 !mlir::isa<gloin::GloinPointerType>(reservation.getStorage().getType()))) {
                op->emitError("checked raw reservation requires typed byte storage and result");
                valid = false;
            }
            if (auto padding = mlir::dyn_cast<gloin::RawPaddingOp>(op);
                padding && !mlir::isa<gloin::GloinPointerType>(
                               padding.getStorage().getType())) {
                op->emitError("checked raw padding requires source-typed byte storage");
                valid = false;
            }
            if (auto offset = mlir::dyn_cast<gloin::PointerOffsetOp>(op);
                offset && (offset.getBase().getType() != offset.getSourceType() ||
                           offset.getAddress().getType() != offset.getSourceType())) {
                op->emitError("checked pointer offset requires source-typed operands and result");
                valid = false;
            }
            if (auto check = mlir::dyn_cast<gloin::RequireNonNullOp>(op);
                check && (check.getPointer().getType() != check.getSourceType() ||
                          !mlir::isa<gloin::GloinPointerType>(
                              check.getCheckedPointer().getType()))) {
                op->emitError("checked non-null guard requires source-typed input and result");
                valid = false;
            }
            if (auto compare = mlir::dyn_cast<gloin::PointerCompareOp>(op);
                compare && (compare.getLhs().getType() != compare.getSourceType() ||
                            compare.getRhs().getType() != compare.getSourceType())) {
                op->emitError("checked pointer comparison requires matching source operands");
                valid = false;
            }
            if (auto direction = mlir::dyn_cast<gloin::CopyBackwardOp>(op);
                direction && (direction.getDestination().getType() != direction.getSourceType() ||
                              direction.getSource().getType() != direction.getSourceType())) {
                op->emitError("checked copy direction requires matching source operands");
                valid = false;
            }
            if (auto allocation = mlir::dyn_cast<gloin::StackAllocOp>(op);
                allocation && !mlir::isa<gloin::GloinPointerType>(
                                  allocation.getAddress().getType())) {
                op->emitError("checked stack allocation requires a source-typed address");
                valid = false;
            }
            if (auto field = mlir::dyn_cast<gloin::FieldAddressOp>(op);
                field && (!mlir::isa<gloin::GloinPointerType>(field.getBase().getType()) ||
                          !mlir::isa<gloin::GloinPointerType>(field.getAddress().getType()))) {
                op->emitError("checked field address requires source-typed base and result");
                valid = false;
            }
            if (auto element = mlir::dyn_cast<gloin::ArrayElementAddressOp>(op);
                element && (!mlir::isa<gloin::GloinPointerType>(element.getBase().getType()) ||
                            !mlir::isa<gloin::GloinPointerType>(
                                element.getAddress().getType()))) {
                op->emitError("checked array element address requires source-typed base and result");
                valid = false;
            }
            if (auto slice = mlir::dyn_cast<gloin::SliceFromArrayOp>(op);
                slice && (!mlir::isa<gloin::GloinPointerType>(slice.getBase().getType()) ||
                          slice.getValue().getType() != slice.getSourceType())) {
                op->emitError("checked array slice requires a source-typed borrow and result");
                valid = false;
            }
            if (auto slice = mlir::dyn_cast<gloin::SliceSubrangeOp>(op);
                slice && (slice.getBase().getType() != slice.getSourceType() ||
                          slice.getValue().getType() != slice.getSourceType())) {
                op->emitError("checked subslice requires source-typed operands and result");
                valid = false;
            }
            if (auto slice = mlir::dyn_cast<gloin::SliceFromPointerOp>(op);
                slice && (!mlir::isa<gloin::GloinPointerType>(slice.getBase().getType()) ||
                          slice.getValue().getType() != slice.getSourceType())) {
                op->emitError("checked pointer slice requires source-typed operands and result");
                valid = false;
            }
            if (auto element = mlir::dyn_cast<gloin::SliceElementAddressOp>(op);
                element && (element.getBase().getType() != element.getSourceType() ||
                            !mlir::isa<gloin::GloinPointerType>(
                                element.getAddress().getType()))) {
                op->emitError("checked slice element requires a source-typed slice and address");
                valid = false;
            }
            if (auto length = mlir::dyn_cast<gloin::SliceLengthOp>(op);
                length && length.getBase().getType() != length.getSourceType()) {
                op->emitError("checked slice length requires a source-typed slice");
                valid = false;
            }
            if (auto fill = mlir::dyn_cast<gloin::ArenaFillOp>(op);
                fill && (fill.getBase().getType() != fill.getSourceType() ||
                         fill.getFill().getType() != fill.getElementSourceType())) {
                op->emitError("checked arena fill requires source-typed storage and value");
                valid = false;
            }
            if (auto load = mlir::dyn_cast<gloin::LoadOp>(op);
                load && (load.getValue().getType() != load.getSourceType() ||
                         !mlir::isa<gloin::GloinPointerType>(load.getAddress().getType()))) {
                op->emitError("checked load requires source-typed address and value");
                valid = false;
            }
            if (auto selection = mlir::dyn_cast<gloin::SwitchOp>(op);
                selection && selection.getSubject().getType() != selection.getSourceType()) {
                op->emitError("checked switch requires a source-typed subject");
                valid = false;
            }
            if (auto selection = mlir::dyn_cast<gloin::MatchOp>(op);
                selection && (selection.getSubject().getType() != selection.getSourceType() ||
                              selection.getValue().getType() != selection.getValueType())) {
                op->emitError("checked match requires a source-typed subject and result");
                valid = false;
            }
            if (auto test = mlir::dyn_cast<gloin::CaseTestOp>(op);
                test && test.getSubject().getType() != test.getSourceType()) {
                op->emitError("checked case test requires a source-typed subject");
                valid = false;
            }
            if (auto literal = mlir::dyn_cast<gloin::ErrorLiteralOp>(op);
                literal && (!mlir::isa<gloin::GloinStringType>(literal.getMessage().getType()) ||
                            !mlir::isa<gloin::GloinErrorType>(literal.getValue().getType()))) {
                op->emitError("checked error construction requires source-typed values");
                valid = false;
            }
            if (auto success = mlir::dyn_cast<gloin::ResultSuccessOp>(op);
                success && !mlir::isa<gloin::GloinResultType>(success.getValue().getType())) {
                op->emitError("checked result success requires a source-typed result");
                valid = false;
            }
            if (mlir::isa<gloin::ErrorMessageOp, gloin::ErrorCodeOp, gloin::ErrorOsErrorOp>(op) &&
                !mlir::isa<gloin::GloinErrorType>(op->getOperand(0).getType())) {
                op->emitError("checked error access requires a source-typed error");
                valid = false;
            }
            if (auto failure = mlir::dyn_cast<gloin::ResultFailureOp>(op);
                failure && (!mlir::isa<gloin::GloinResultType>(failure.getValue().getType()) ||
                            !mlir::isa<gloin::GloinErrorType>(failure.getError().getType()))) {
                op->emitError("checked result failure requires a source-typed error");
                valid = false;
            }
            if (auto inspect = mlir::dyn_cast<gloin::ResultIsErrorOp>(op);
                inspect && !mlir::isa<gloin::GloinResultType>(inspect.getValue().getType())) {
                op->emitError("checked result inspection requires a source-typed result");
                valid = false;
            }
            if (auto value = mlir::dyn_cast<gloin::ResultValueOp>(op);
                value && !mlir::isa<gloin::GloinResultType>(value.getOutcome().getType())) {
                op->emitError("checked result value access requires a source-typed result");
                valid = false;
            }
            if (auto error = mlir::dyn_cast<gloin::ResultErrorOp>(op);
                error && !mlir::isa<gloin::GloinResultType>(error.getOutcome().getType())) {
                op->emitError("checked result error access requires a source-typed result");
                valid = false;
            }
            if (auto store = mlir::dyn_cast<gloin::StoreOp>(op);
                store && (store.getValue().getType() != store.getSourceType() ||
                          !mlir::isa<gloin::GloinPointerType>(store.getAddress().getType()))) {
                op->emitError("checked store requires source-typed address and value");
                valid = false;
            }
            if (auto copy = mlir::dyn_cast<gloin::CopyOp>(op);
                copy && (!mlir::isa<gloin::GloinPointerType>(copy.getSource().getType()) ||
                         !mlir::isa<gloin::GloinPointerType>(copy.getDestination().getType()))) {
                op->emitError("checked copy requires source-typed addresses");
                valid = false;
            }
            if (auto fill = mlir::dyn_cast<gloin::ArrayFillOp>(op);
                fill && (!mlir::isa<gloin::GloinPointerType>(fill.getAddress().getType()) ||
                         fill.getElement().getType() != fill.getElementSourceType())) {
                op->emitError("checked array fill requires source-typed address and element");
                valid = false;
            }
        }
        if (checked_module) {
            if (mlir::isa<gloin::EndianConvertOp, gloin::IntegerConvertOp>(op)) {
                auto matches = [](mlir::Type actual, mlir::Type descriptor) {
                    auto integer = mlir::cast<gloin::GloinIntegerType>(descriptor);
                    return integer.getEndianness() == gloin::Endianness::Native &&
                                   integer.getWidth() == integer_storage_bits(integer.getWidth())
                               ? actual.isSignlessInteger(integer.getWidth())
                               : actual == descriptor;
                };
                bool result_matches;
                if (auto conversion = mlir::dyn_cast<gloin::IntegerConvertOp>(op)) {
                    auto result = mlir::dyn_cast<gloin::GloinResultType>(conversion.getType());
                    result_matches =
                        result && matches(result.getValueType(), conversion.getTargetType()) &&
                        mlir::isa<gloin::GloinErrorType>(conversion.getOverflowError().getType());
                } else {
                    result_matches =
                        matches(op->getResult(0).getType(),
                                op->getAttrOfType<mlir::TypeAttr>("target_type").getValue());
                }
                if (!matches(op->getOperand(0).getType(),
                             op->getAttrOfType<mlir::TypeAttr>("source_type").getValue()) ||
                    !result_matches) {
                    op->emitError(
                        "checked integer conversion requires source-typed operands and result");
                    valid = false;
                }
            }
        }
        bool allowed =
            op == module.getOperation() || (op->getName().isRegistered() && dialect == "llvm");
        if (!final)
            allowed |=
                mlir::isa<mlir::UnrealizedConversionCastOp>(op) ||
                mlir::isa<
                    gloin::StructDefinitionOp, gloin::FromLayoutOp, gloin::ToLayoutOp,
                    gloin::ScheduleOp, gloin::CollectOp, gloin::CancelOp, gloin::AwaitReadOp, gloin::SpawnOp,
                    gloin::JoinOp, gloin::WorkerSlotsOp, gloin::WorkerPutOp, gloin::WorkerTakeOp,
                    gloin::WorkerSlotsEndOp, gloin::AbiCallOp, gloin::SwitchOp, gloin::MatchOp,
                    gloin::MatchYieldOp, gloin::CaseTestOp, gloin::ConstantOp, gloin::AssertOp,
                    gloin::ExactIntegerWidenOp, gloin::EndianConvertOp, gloin::IntegerConvertOp,
                    gloin::CheckedIntegerBinaryOp, gloin::CheckedFloatBinaryOp,
                    gloin::RequireFiniteOp, gloin::CheckedIntegerCompareOp,
                    gloin::CheckedFloatCompareOp, gloin::ArrayLiteralOp, gloin::RepeatArrayOp,
                    gloin::ArrayFillOp, gloin::StructLiteralOp, gloin::ZeroedArrayOp,
                    gloin::PackedArrayLiteralOp, gloin::PackedArrayRepeatOp,
                    gloin::PackedArraySelectOp, gloin::PackedElementLoadOp,
                    gloin::PackedElementStoreOp, gloin::PackedSlotAddressOp,
                    gloin::PackedSliceFromArrayOp, gloin::PackedSliceSubrangeOp,
                    gloin::PackedSliceSelectOp, gloin::PackedSliceBitOffsetOp,
                    gloin::PackedSliceCopyOp, gloin::CheckedPackedViewOp, gloin::InitializeSliceOp,
                    gloin::PackedLiteralOp, gloin::PackedExtractOp, gloin::PackedLoadOp,
                    gloin::PackedStoreOp, gloin::PackedAddressOp, gloin::StringLiteralOp,
                    gloin::NullOp, gloin::ErrorLiteralOp, gloin::ErrorMessageOp, gloin::ErrorCodeOp,
                    gloin::ErrorOsErrorOp, gloin::ResultSuccessOp, gloin::ResultFailureOp,
                    gloin::ResultIsErrorOp, gloin::ResultValueOp, gloin::ResultErrorOp,
                    gloin::ArenaTypedPointerOp, gloin::RawReserveOp, gloin::RawPackedPointerOp,
                    gloin::RawPlaceOp, gloin::RawIsAlignedOp, gloin::RawPaddingOp,
                    gloin::PointerOffsetOp, gloin::ArrayElementAddressOp, gloin::SliceFromArrayOp,
                    gloin::SliceFromPointerOp, gloin::SliceSubrangeOp, gloin::SliceElementAddressOp,
                    gloin::SliceLengthOp, gloin::ArenaFillOp, gloin::RequireNonNullOp,
                    gloin::PointerCompareOp, gloin::CopyBackwardOp, gloin::StackAllocOp,
                    gloin::LoadOp, gloin::StoreOp, gloin::CopyOp, gloin::FieldAddressOp,
                    gloin::ExtractFieldOp, gloin::EnumConstantOp, gloin::EnumCompareOp>(op) ||
                (op->getName().isRegistered() &&
                 (dialect == "func" || dialect == "arith" || dialect == "cf" || dialect == "scf" ||
                  dialect == "memref"));
        if (!allowed) {
            op->emitError(final ? "Operation is not legal at LLVM export: "
                                : "No supported lowering for operation: ")
                << op->getName();
            valid = false;
        }
        auto check_type = [&](mlir::Type type) {
            // The opaque marker is legal only as the immediate pointee of a
            // nullable handle. Never give it a by-value lowering of its own.
            if (!final) {
                if (auto pointer = mlir::dyn_cast<gloin::GloinPointerType>(type);
                    pointer && pointer.getNullable()) {
                    if (auto opaque = mlir::dyn_cast<gloin::GloinOpaqueCType>(pointer.getPointee());
                        opaque && !opaque.getName().empty())
                        return mlir::WalkResult::skip();
                }
            }
            const auto ns = type.getDialect().getNamespace();
            const bool legal =
                final ? mlir::LLVM::isCompatibleOuterType(type)
                      : ns == "builtin" || ns == "llvm" ||
                            mlir::isa<gloin::GloinIntegerType, gloin::GloinPointerType,
                                      gloin::GloinArrayType, gloin::GloinSliceType,
                                      gloin::GloinPackedArrayType, gloin::GloinPackedSlotType,
                                      gloin::GloinPackedSliceType, gloin::GloinEnumType,
                                      gloin::GloinStructType, gloin::GloinStringType,
                                      gloin::GloinErrorType, gloin::GloinResultType,
                                      gloin::GloinSpawnType, gloin::GloinDeferredType>(type);
            if (!legal) {
                op->emitError(final ? "Type is not legal at LLVM export: "
                                    : "No supported lowering for type: ")
                    << type;
                valid = false;
            }
            return mlir::WalkResult::advance();
        };
        for (auto type : op->getOperandTypes())
            type.walk<mlir::WalkOrder::PreOrder>(check_type);
        for (auto type : op->getResultTypes())
            type.walk<mlir::WalkOrder::PreOrder>(check_type);
        for (auto &region : op->getRegions())
            for (auto &block : region)
                for (auto argument : block.getArguments())
                    argument.getType().walk<mlir::WalkOrder::PreOrder>(check_type);
        for (auto named : op->getAttrs()) {
            const auto name = named.getName().getValue();
            auto attr = named.getValue();
            if (!final && name == "source_type" &&
                mlir::isa<
                    gloin::NullOp, gloin::PointerOffsetOp, gloin::RequireNonNullOp,
                    gloin::PointerCompareOp, gloin::CopyBackwardOp, gloin::ArenaTypedPointerOp,
                    gloin::RawReserveOp, gloin::RawPackedPointerOp, gloin::RawPlaceOp,
                    gloin::EnumConstantOp, gloin::EnumCompareOp, gloin::ArrayLiteralOp,
                    gloin::RepeatArrayOp, gloin::ArrayFillOp, gloin::ZeroedArrayOp,
                    gloin::StringLiteralOp, gloin::ArrayElementAddressOp, gloin::StructLiteralOp,
                    gloin::SliceFromArrayOp, gloin::SliceFromPointerOp, gloin::SliceSubrangeOp,
                    gloin::SliceElementAddressOp, gloin::SliceLengthOp, gloin::ArenaFillOp,
                    gloin::FieldAddressOp, gloin::ExtractFieldOp, gloin::StackAllocOp,
                    gloin::LoadOp, gloin::StoreOp>(op))
                continue;
            // LLVM's memref/index conversions retain index-typed integer
            // payloads in llvm.mlir.constant with a concrete integer result.
            if (final && name == "value" && mlir::isa<mlir::LLVM::ConstantOp>(op)) {
                if (auto integer = mlir::dyn_cast<mlir::IntegerAttr>(attr);
                    integer && integer.getType().isIndex())
                    continue;
            }
            attr.walk<mlir::WalkOrder::PreOrder>(
                [](mlir::Attribute) { return mlir::WalkResult::advance(); }, check_type);
        }
    });
    return valid;
}
} // namespace

bool verify_module(mlir::ModuleOp module, Diagnostics &diagnostics,
                   std::shared_ptr<const SourceFile> source) {
    if (diagnostics.has_errors())
        return false;
    if (!module) {
        diagnostics.error(DiagnosticStage::Verification, {}, "Cannot verify a null module");
        return false;
    }
    mlir::ScopedDiagnosticHandler handler(module.getContext(), [&](mlir::Diagnostic &diagnostic) {
        if (diagnostic.getSeverity() == mlir::DiagnosticSeverity::Error)
            record_error(diagnostics, DiagnosticStage::Verification, diagnostic.getLocation(),
                         diagnostic.str(), source);
        return mlir::success();
    });
    auto result = mlir::verify(module);
    if (mlir::succeeded(result))
        result = gloin::verifyThreadOwnership(module);
    if (mlir::succeeded(result))
        result = gloin::tasks::verify(module);
    if (mlir::succeeded(result))
        result = gloin::ffi::verify(module);
    if (mlir::failed(result) && !diagnostics.has_errors())
        record_error(diagnostics, DiagnosticStage::Verification, module.getLoc(),
                     "Module verification failed", source);
    return mlir::succeeded(result) && !diagnostics.has_errors();
}

mlir::OwningOpRef<mlir::ModuleOp> lower_to_llvm(mlir::OwningOpRef<mlir::ModuleOp> module,
                                                Diagnostics &diagnostics,
                                                std::shared_ptr<const SourceFile> source,
                                                CompilationTimings *timings,
                                                CompilationMode mode) {
    CompilationTimings::Stage verification(timings, "ir_verification");
    if (!verify_module(module.get(), diagnostics, source))
        return {};
    verification.stop();
    mlir::ScopedDiagnosticHandler handler(module->getContext(), [&](mlir::Diagnostic &diagnostic) {
        if (diagnostic.getSeverity() == mlir::DiagnosticSeverity::Error)
            record_error(diagnostics, DiagnosticStage::Lowering, diagnostic.getLocation(),
                         diagnostic.str(), source);
        return mlir::success();
    });
    {
        CompilationTimings::Stage legality(timings, "lowering");
        if (!check_legality(*module, false))
            return {};
    }
    if (mode == CompilationMode::Executable && (*module)->hasAttr("gloin.checked")) {
        CompilationTimings::Stage reachability(timings, "gir_reachability");
        mlir::PassManager preparation(module->getContext());
        preparation.enableVerifier(true);
        preparation.addPass(std::make_unique<PruneGloinFunctionsPass>());
        if (mlir::failed(preparation.run(*module)) || diagnostics.has_errors())
            return {};
        reachability.stop();
        if (timings)
            timings->snapshot("reachable_gir", *module);
    }
    CompilationTimings::Stage lowering(timings, "lowering");
    const bool preserve_padding = (*module)->hasAttr("gloin.checked");
    if (mlir::failed(gloin::tasks::lower(*module)) ||
        mlir::failed(gloin::workers::lower_launches(*module)))
        return {};
    mlir::PassManager passes(module->getContext());
    passes.enableVerifier(true);
    passes.addPass(std::make_unique<PrepareGloinValuesPass>());
    passes.addPass(std::make_unique<LowerGloinSignaturesPass>());
    passes.addPass(std::make_unique<LowerGloinCorePass>());
    passes.addPass(mlir::createSCFToControlFlowPass());
    passes.addPass(mlir::createConvertControlFlowToLLVMPass());
    passes.addPass(mlir::createArithToLLVMConversionPass());
    passes.addPass(mlir::createConvertFuncToLLVMPass());
    passes.addPass(mlir::createFinalizeMemRefToLLVMConversionPass());
    passes.addPass(mlir::createReconcileUnrealizedCastsPass());
    if (mlir::failed(passes.run(*module)) ||
        (preserve_padding && mlir::failed(preserve_aggregate_bytes(*module))) ||
        !check_legality(*module, true) ||
        mlir::failed(mlir::verify(*module)) || mlir::failed(gloin::ffi::verify(*module)) ||
        diagnostics.has_errors()) {
        if (!diagnostics.has_errors())
            record_error(diagnostics, DiagnosticStage::Lowering, module->getLoc(),
                         "LLVM lowering failed", source);
        return {};
    }
    lowering.stop();
    if (timings)
        timings->snapshot("llvm_dialect", *module);
    return module;
}
