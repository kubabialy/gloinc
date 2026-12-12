#pragma once
#include "dialect/GloinDialect.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"

namespace gloin::task_lowering {
using namespace mlir;
inline Value integer(OpBuilder &b, Location loc, uint64_t n) {
    return b.create<LLVM::ConstantOp>(loc, b.getI64Type(), b.getI64IntegerAttr(n));
}

// The caller needs these slots only during the runtime call. Put them in the
// entry block so repeated launches in a loop use a constant amount of stack.
inline Value slot(OpBuilder &b, Operation *use, Type type) {
    OpBuilder::InsertionGuard guard(b);
    b.setInsertionPointToStart(&use->getParentOfType<func::FuncOp>().getBody().front());
    return b.create<LLVM::AllocaOp>(use->getLoc(), LLVM::LLVMPointerType::get(b.getContext()), type,
                                    integer(b, use->getLoc(), 1), 0);
}

inline Value as_layout(OpBuilder &b, Location loc, Value value, Type layout) {
    if (value.getType() == layout)
        return value;
    return b.create<ToLayoutOp>(loc, layout, value);
}

inline Value as_source(OpBuilder &b, Location loc, Value value, Type source) {
    if (value.getType() == source)
        return value;
    return b.create<FromLayoutOp>(loc, source, value);
}

} // namespace gloin::task_lowering
