#pragma once

#include "checked_program.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"

// Gloin targets the host. Darwin arm64 and SysV x86-64 extend sub-int
// arguments and results at the caller/callee boundary. AAPCS64 Linux does
// not. Preserve source signedness before integers become signless in GIR.
inline std::optional<llvm::StringRef> c_extension(const ValueType &type) {
#if defined(__APPLE__) || defined(__x86_64__)
    if (type == CoreType::I8 || type == CoreType::I16)
        return mlir::LLVM::LLVMDialect::getSExtAttrName();
    if (type == CoreType::U8 || type == CoreType::U16)
        return mlir::LLVM::LLVMDialect::getZExtAttrName();
#endif
    return std::nullopt;
}
