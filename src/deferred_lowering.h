#pragma once
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/BuiltinOps.h"
namespace gloin::tasks {
inline constexpr llvm::StringLiteral schedule_name = "gloin_task_schedule";
inline constexpr llvm::StringLiteral cancel_name = "gloin_task_cancel";
inline constexpr llvm::StringLiteral collect_name = "gloin_task_join";
inline constexpr llvm::StringLiteral defer_alloc_name = "gloin_task_defer_alloc";
inline constexpr llvm::StringLiteral defer_free_name = "gloin_task_defer_free";
mlir::LLVM::LLVMFunctionType runtime_type(mlir::MLIRContext *, llvm::StringRef);
mlir::LogicalResult verify(mlir::ModuleOp);
mlir::LogicalResult lower(mlir::ModuleOp);
} // namespace gloin::tasks
