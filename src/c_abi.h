#pragma once

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/LogicalResult.h"
#include <optional>
#include <string_view>

struct ValueType;
namespace mlir {
class ModuleOp;
}

namespace gloin::ffi {
inline bool reserved(std::string_view name) {
    return name == "main" || name == "malloc" || name == "free" || name.starts_with("gloin_") ||
           name.starts_with("_mlir_");
}
std::optional<llvm::StringRef> extension(const ValueType &type);
llvm::LogicalResult verify(mlir::ModuleOp module);
} // namespace gloin::ffi
