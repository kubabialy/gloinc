#include "c_abi.h"
#include "checked_program.h"
#include "dialect/GloinDialect.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/SymbolTable.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"

namespace gloin::ffi {
using namespace mlir;
namespace {
// Gloin targets the host. Darwin arm64 and SysV x86-64 extend sub-int
// arguments and results at the call boundary. AAPCS64 Linux leaves them narrow.
#if defined(__APPLE__) || defined(__x86_64__)
constexpr bool extend_small = true;
#else
constexpr bool extend_small = false;
#endif

bool native_integer(mlir::Type type) {
    return type.isSignlessInteger(8) || type.isSignlessInteger(16) || type.isSignlessInteger(32) ||
           type.isSignlessInteger(64);
}

bool supported(mlir::Type type, bool lowered) {
    if (native_integer(type) || type.isF32() || type.isF64())
        return true;
    if (lowered)
        return type == LLVM::LLVMPointerType::get(type.getContext());
    auto pointer = dyn_cast<GloinPointerType>(type);
    if (!pointer || !pointer.getNullable())
        return false;
    if (auto opaque = dyn_cast<GloinOpaqueCType>(pointer.getPointee()))
        return !opaque.getName().empty();
    return native_integer(pointer.getPointee());
}

bool valid_types(ArrayRef<mlir::Type> types, ArrayAttr attributes, bool lowered) {
    if (attributes && attributes.size() != types.size())
        return false;
    for (auto [i, type] : llvm::enumerate(types)) {
        if (!supported(type, lowered))
            return false;
        auto attrs = attributes ? dyn_cast<DictionaryAttr>(attributes[i]) : DictionaryAttr{};
        if (attributes && !attrs)
            return false;
        if (extend_small && (type.isInteger(8) || type.isInteger(16))) {
            if (!attrs || attrs.size() != 1 ||
                !(attrs.getAs<UnitAttr>("llvm.signext") || attrs.getAs<UnitAttr>("llvm.zeroext")))
                return false;
        } else if (attrs && !attrs.empty()) {
            return false;
        }
    }
    return true;
}
} // namespace

std::optional<llvm::StringRef> extension(const ValueType &type) {
    if (!extend_small)
        return std::nullopt;
    if (type == CoreType::I8 || type == CoreType::I16)
        return LLVM::LLVMDialect::getSExtAttrName();
    if (type == CoreType::U8 || type == CoreType::U16)
        return LLVM::LLVMDialect::getZExtAttrName();
    return std::nullopt;
}

LogicalResult verify(ModuleOp module) {
    llvm::StringMap<Operation *> imports;
    for (auto &op : module.getBody()->getOperations()) {
        if (!op.hasAttr("gloin.extern_c"))
            continue;
        if (!op.hasAttrOfType<UnitAttr>("gloin.extern_c"))
            return op.emitOpError("invalid C import marker");
        if (auto fn = dyn_cast<func::FuncOp>(op)) {
            auto sig = fn.getFunctionType();
            if (!fn.isExternal() || fn.getNumResults() > 1 || op.hasAttr("gloin.spawnable") ||
                op.hasAttr("gloin.deferred") ||
                !valid_types(sig.getInputs(), fn.getArgAttrsAttr(), false) ||
                !valid_types(sig.getResults(), fn.getResAttrsAttr(), false))
                return op.emitOpError("invalid C import signature");
        } else if (auto fn = dyn_cast<LLVM::LLVMFuncOp>(op)) {
            auto sig = fn.getFunctionType();
            const auto results = isa<LLVM::LLVMVoidType>(sig.getReturnType())
                                     ? ArrayRef<mlir::Type>{}
                                     : sig.getReturnTypes();
            if (!fn.isExternal() || sig.isVarArg() || fn.getCConv() != LLVM::CConv::C ||
                fn.getLinkage() != LLVM::Linkage::External ||
                !valid_types(sig.getParams(), fn.getArgAttrsAttr(), true) ||
                !valid_types(results, fn.getResAttrsAttr(), true))
                return op.emitOpError("invalid lowered C import signature");
        } else {
            return op.emitOpError("C imports require function declarations");
        }
        auto name = SymbolTable::getSymbolName(&op).getValue();
        if (name.empty() || reserved(name) || llvm::isDigit(name.front()) ||
            !llvm::all_of(name, [](char c) { return llvm::isAlnum(c) || c == '_'; }))
            return op.emitOpError("invalid or reserved C import name");
        imports[name] = &op;
    }
    if (imports.empty())
        return success();

    // The ordinary call verifier checks operand types, but not a mismatch
    // between sign/zero extension attributes on the call and its declaration.
    auto uses = SymbolTable::getSymbolUses(&module.getBodyRegion());
    if (!uses)
        return module.emitError("cannot establish C import uses");
    for (const auto &use : *uses) {
        auto *fn = imports.lookup(use.getSymbolRef().getRootReference().getValue());
        if (!fn)
            continue;
        auto *op = use.getUser();
        auto call = dyn_cast<LLVM::CallOp>(op);
        if ((!isa<func::CallOp>(op) && (!call || call.getCConv() != LLVM::CConv::C)) ||
            op->getAttr("callee") != use.getSymbolRef() ||
            op->getAttr("arg_attrs") != fn->getAttr("arg_attrs") ||
            op->getAttr("res_attrs") != fn->getAttr("res_attrs"))
            return op->emitOpError("C imports require a direct call with matching ABI attributes");
    }
    return success();
}
} // namespace gloin::ffi
