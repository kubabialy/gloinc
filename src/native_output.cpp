#include "native_output.h"
#include "compilation_timings.h"
#include "mlir/Target/LLVMIR/Dialect/Builtin/BuiltinToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Export.h"
#include "stdlib_abi.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/Analysis/InlineAdvisor.h"
#include "llvm/BinaryFormat/Magic.h"
#include "llvm/ExecutionEngine/Orc/JITTargetMachineBuilder.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Target/TargetMachine.h"
#include <cstdlib>
#include <unistd.h>

namespace {
// Avoid creating huge straight-line dependency chains by repeatedly inlining
// into an already large caller. LLVM's ordinary profitability model still
// decides below the budget; mandatory inlining is handled by InlineAdvisor.
class BoundedInlineAdvisor : public llvm::InlineAdvisor {
    llvm::DefaultInlineAdvisor fallback;
    std::unique_ptr<llvm::InlineAdvice> getAdviceImpl(llvm::CallBase &call) override {
        if (call.getCaller()->getInstructionCount() >= 2048)
            return std::make_unique<llvm::InlineAdvice>(this, call, getCallerORE(call), false);
        return fallback.getAdvice(call);
    }
public:
    BoundedInlineAdvisor(llvm::Module &module, llvm::FunctionAnalysisManager &functions,
                         llvm::InlineParams parameters, llvm::InlineContext context)
        : InlineAdvisor(module, functions, context),
          fallback(module, functions, parameters, context) {}
};

llvm::InlineAdvisor *bounded_inliner(llvm::Module &module,
                                    llvm::FunctionAnalysisManager &functions,
                                    llvm::InlineParams parameters, llvm::InlineContext context) {
    return new BoundedInlineAdvisor(module, functions, parameters, context);
}

void error(Diagnostics &diagnostics, const std::string &message) {
    diagnostics.error(DiagnosticStage::Execution, {}, message);
}

#if defined(__APPLE__) && defined(__aarch64__)
bool uses_runtime_group(const llvm::Module &module, StandardPrimitive first, StandardPrimitive last) {
    for (size_t i = static_cast<size_t>(first); i <= static_cast<size_t>(last); ++i) {
        const auto *function = module.getFunction(standard_runtime_names[i]);
        if (function && function->isDeclaration() && !function->use_empty())
            return true;
    }
    return false;
}

std::optional<llvm::VersionTuple> macos_deployment_target() {
    const char *setting = std::getenv("MACOSX_DEPLOYMENT_TARGET");
    if (!setting || !*setting) {
        constexpr unsigned minimum = __ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__;
        return llvm::VersionTuple(minimum / 10000, minimum / 100 % 100, minimum % 100);
    }

    // LC_BUILD_VERSION encodes the minimum as 16:8:8 bits. Parse before
    // narrowing so an oversized component cannot wrap to an older target.
    llvm::SmallVector<llvm::StringRef, 3> components;
    llvm::StringRef(setting).split(components, '.', 3);
    unsigned version[3]{};
    if (components.size() > 3)
        return std::nullopt;
    for (size_t i = 0; i < components.size(); ++i)
        if (components[i].getAsInteger(10, version[i]) || version[i] > (i == 0 ? 65535u : 255u))
            return std::nullopt;
    if (version[0] < 11)
        return std::nullopt;
    return llvm::VersionTuple(version[0], version[1], version[2]);
}
#endif

bool add_native_entry(llvm::Module &module, Diagnostics &diagnostics) {
    if (module.getFunction("gloin_process_arguments_push") ||
        module.getFunction("gloin_process_arguments_pop")) {
        error(diagnostics, "Source symbol conflicts with native process runtime");
        return false;
    }
    auto *program = module.getFunction("main");
    auto &context = module.getContext();
    auto *i32 = llvm::Type::getInt32Ty(context);
    if (!program || program->isDeclaration() || program->arg_size() != 0 ||
        program->getReturnType() != i32 || program->isVarArg()) {
        error(diagnostics, "Native output requires a defined main() -> i32");
        return false;
    }
    // Rename the checked source entry, preserving internal calls to it.
    program->setName("gloin.native.program.main");
    program->setLinkage(llvm::GlobalValue::InternalLinkage);
    auto *pointer = llvm::PointerType::getUnqual(context);
    auto *i64 = llvm::Type::getInt64Ty(context);
    auto *entry_type = llvm::FunctionType::get(i32, {i32, pointer}, false);
    auto *entry =
        llvm::Function::Create(entry_type, llvm::GlobalValue::ExternalLinkage, "main", module);
    auto *block = llvm::BasicBlock::Create(context, "entry", entry);
    llvm::IRBuilder<> builder(block);
    auto argc = entry->getArg(0);
    auto argv = entry->getArg(1);
    auto push = module.getOrInsertFunction("gloin_process_arguments_push",
                                           llvm::FunctionType::get(pointer, {i64, pointer}, false));
    auto pop = module.getOrInsertFunction("gloin_process_arguments_pop",
                                          llvm::FunctionType::get(i32, {pointer}, false));
    auto *scope = builder.CreateCall(push, {builder.CreateZExt(argc, i64), argv});
    auto *ready = llvm::BasicBlock::Create(context, "ready", entry);
    auto *failed = llvm::BasicBlock::Create(context, "failed", entry);
    builder.CreateCondBr(builder.CreateIsNotNull(scope), ready, failed);
    builder.SetInsertPoint(failed);
    builder.CreateRet(llvm::ConstantInt::get(i32, 1));
    builder.SetInsertPoint(ready);
    auto *result = builder.CreateCall(program);
    builder.CreateCall(pop, {scope});
    builder.CreateRet(result);
    return true;
}

bool temporary(const std::string &output, llvm::SmallString<256> &path, Diagnostics &diagnostics) {
    int fd = -1;
    if (auto ec = llvm::sys::fs::createUniqueFile(output + ".tmp-%%%%%%", fd, path)) {
        error(diagnostics, "Cannot create output beside '" + output + "': " + ec.message());
        return false;
    }
    ::close(fd);
    return true;
}
} // namespace

bool emit_native(mlir::ModuleOp module, const std::string &output, NativeOutput kind,
                 NativeOptimization optimization, const std::string &compiler_path,
                 Diagnostics &diagnostics, CompilationTimings *timings,
                 const std::vector<std::string> &link_inputs) {
#if !((defined(__APPLE__) && defined(__aarch64__)) || \
      (defined(__linux__) && (defined(__aarch64__) || defined(__x86_64__))))
    error(diagnostics, "Native output requires Apple Silicon macOS or 64-bit Linux");
    return false;
#else
    if (kind != NativeOutput::Executable && !link_inputs.empty()) {
        error(diagnostics, "Object emission cannot link additional files");
        return false;
    }
    // Absolute paths cannot become driver options or response files. Reject
    // source inputs rather than letting the compiler driver compile them.
    std::vector<std::string> libraries;
    for (const auto &input : link_inputs) {
        llvm::SmallString<256> path(input);
        llvm::file_magic magic;
        if (input.contains('\0') || llvm::sys::fs::make_absolute(path) ||
            !llvm::sys::fs::is_regular_file(path) || llvm::identify_magic(path, magic)) {
            error(diagnostics, "Cannot read link input '" + input + "'");
            return false;
        }
        using Magic = llvm::file_magic;
        if (magic != Magic::archive && magic != Magic::elf_relocatable &&
            magic != Magic::elf_shared_object && magic != Magic::macho_object &&
            magic != Magic::macho_dynamically_linked_shared_lib &&
            magic != Magic::macho_universal_binary) {
            error(diagnostics, "Expected a native object or library for --link '" + input + "'");
            return false;
        }
        if (llvm::sys::fs::equivalent(path, output)) {
            error(diagnostics, "Output path must differ from link input '" + input + "'");
            return false;
        }
        libraries.push_back(path.str().str());
    }
    CompilationTimings::Stage target_setup(timings, "native_target_setup");
    if (llvm::InitializeNativeTarget() || llvm::InitializeNativeTargetAsmPrinter()) {
        error(diagnostics, "Cannot initialize native target");
        return false;
    }
    auto builder = llvm::orc::JITTargetMachineBuilder::detectHost();
    if (!builder) {
        error(diagnostics, llvm::toString(builder.takeError()));
        return false;
    }
#if defined(__APPLE__)
    const auto minimum = macos_deployment_target();
    if (!minimum) {
        error(diagnostics, "Invalid MACOSX_DEPLOYMENT_TARGET for Apple Silicon macOS");
        return false;
    }
    const auto deployment_version = minimum->getAsString();
    builder->getTargetTriple().setOSName("macosx" + deployment_version);
#elif defined(__linux__)
    // Linux toolchains link PIE executables by default. The emitted object must
    // also work when users link --emit-object with their ordinary compiler.
    builder->setRelocationModel(llvm::Reloc::PIC_);
#endif
    const auto codegen_level = optimization == NativeOptimization::O2
                                   ? llvm::CodeGenOptLevel::Default
                                   : llvm::CodeGenOptLevel::None;
    // Reuse host CPU/features, but emit an ordinary linked object. The JIT
    // builder creates target machines with JIT=true, selecting the large code
    // model on AArch64/x86-64 and turning known calls into indirect calls.
    std::string target_error;
    const auto *target = llvm::TargetRegistry::lookupTarget(builder->getTargetTriple(), target_error);
    if (!target) {
        error(diagnostics, target_error);
        return false;
    }
    auto machine = std::unique_ptr<llvm::TargetMachine>(target->createTargetMachine(
        builder->getTargetTriple(), builder->getCPU(), builder->getFeatures().getString(),
        llvm::TargetOptions{}, builder->getRelocationModel(), std::nullopt,
        codegen_level, /*JIT=*/false));
    if (!machine) {
        error(diagnostics, "Cannot create native target machine");
        return false;
    }
    target_setup.stop();
    CompilationTimings::Stage translation(timings, "llvm_translation");
    auto &mlir_context = *module.getContext();
    mlir::registerBuiltinDialectTranslation(mlir_context);
    mlir::registerLLVMDialectTranslation(mlir_context);
    llvm::LLVMContext llvm_context;
    auto translated = mlir::translateModuleToLLVMIR(module, llvm_context);
    if (!translated) {
        error(diagnostics, "Cannot translate verified LLVM-dialect module");
        return false;
    }
    translated->setTargetTriple(machine->getTargetTriple());
    translated->setDataLayout(machine->createDataLayout());
    if (!add_native_entry(*translated, diagnostics))
        return false;
    std::string verification;
    llvm::raw_string_ostream report(verification);
    if (llvm::verifyModule(*translated, &report)) {
        error(diagnostics, "Invalid native LLVM IR: " + verification);
        return false;
    }
    translation.stop();
    if (timings)
        timings->snapshot("llvm_ir", *translated);
    if (optimization == NativeOptimization::O2) {
        CompilationTimings::Stage optimization_time(timings, "llvm_optimization");
        llvm::LoopAnalysisManager loops;
        llvm::FunctionAnalysisManager functions;
        llvm::CGSCCAnalysisManager call_graphs;
        llvm::ModuleAnalysisManager modules;
        llvm::PassBuilder pass_builder(machine.get());
        modules.registerPass([] { return llvm::PluginInlineAdvisorAnalysis(bounded_inliner); });
        pass_builder.registerModuleAnalyses(modules);
        pass_builder.registerCGSCCAnalyses(call_graphs);
        pass_builder.registerFunctionAnalyses(functions);
        pass_builder.registerLoopAnalyses(loops);
        pass_builder.crossRegisterProxies(loops, functions, call_graphs, modules);
        auto pipeline = pass_builder.buildPerModuleDefaultPipeline(llvm::OptimizationLevel::O2);
        pipeline.run(*translated, modules);
        std::string optimized_verification;
        llvm::raw_string_ostream optimized_report(optimized_verification);
        if (llvm::verifyModule(*translated, &optimized_report)) {
            error(diagnostics, "Invalid optimized native LLVM IR: " + optimized_verification);
            return false;
        }
    }
    if (timings)
        timings->snapshot("optimized_llvm_ir", *translated);
#if defined(__APPLE__)
    // Darwin checks dylib minimum versions before stripping unused libraries.
    // Only the TLS and packet runtime archive members need OpenSSL.
    const bool uses_tls = uses_runtime_group(*translated, StandardPrimitive::NetTlsCreate,
                                             StandardPrimitive::NetTlsBufferDrain);
    const bool uses_packets = uses_runtime_group(*translated, StandardPrimitive::NetTunOpen,
                                                 StandardPrimitive::NetIsn6Next);
#endif
    CompilationTimings::Stage emission(timings, "object_emission");
    llvm::SmallString<256> object_path;
    const std::string object_output = kind == NativeOutput::Object ? output : output + ".o";
    if (!temporary(object_output, object_path, diagnostics))
        return false;
    llvm::FileRemover object_cleanup(object_path);
    std::error_code ec;
    llvm::raw_fd_ostream object(object_path, ec, llvm::sys::fs::OF_None);
    if (ec) {
        error(diagnostics, "Cannot write native object: " + ec.message());
        return false;
    }
    llvm::legacy::PassManager passes;
    if (machine->addPassesToEmitFile(passes, object, nullptr,
                                        llvm::CodeGenFileType::ObjectFile)) {
        error(diagnostics, "Native target cannot emit object files");
        return false;
    }
    passes.run(*translated);
    object.flush();
    if (object.has_error()) {
        error(diagnostics, "Cannot write native object");
        return false;
    }
    object.close();
    if (kind == NativeOutput::Object) {
        if (auto rename_error = llvm::sys::fs::rename(object_path, output)) {
            error(diagnostics, "Cannot place native object: " + rename_error.message());
            return false;
        }
        return true;
    }
    emission.stop();
    CompilationTimings::Stage linking(timings, "linking");
    llvm::SmallString<256> executable_path;
    if (!temporary(output, executable_path, diagnostics))
        return false;
    llvm::FileRemover executable_cleanup(executable_path);
    llvm::SmallString<256> runtime(compiler_path);
    llvm::sys::path::remove_filename(runtime);
    llvm::sys::path::append(runtime, "libgloin_runtime.a");
    if (!llvm::sys::fs::exists(runtime)) {
        llvm::sys::path::remove_filename(runtime);
        llvm::sys::path::append(runtime, "..", "lib", "libgloin_runtime.a");
    }
    if (!llvm::sys::fs::exists(runtime)) {
        error(diagnostics, "Cannot find libgloin_runtime.a beside the compiler installation");
        return false;
    }
    const std::string linker = GLOIN_NATIVE_LINKER;
    const std::string object_arg = object_path.str().str();
    const std::string runtime_arg = runtime.str().str();
    const std::string output_arg = executable_path.str().str();
    const std::string ssl_arg = GLOIN_OPENSSL_SSL_LIBRARY;
    const std::string crypto_arg = GLOIN_OPENSSL_CRYPTO_LIBRARY;
    llvm::SmallVector<llvm::StringRef> args{linker, object_arg};
    for (const auto &library : libraries)
        args.push_back(library);
    args.push_back(runtime_arg);
#if defined(__APPLE__)
    const std::string deployment_arg = "-mmacosx-version-min=" + deployment_version;
    args.push_back(deployment_arg);
    if (uses_tls)
        args.push_back(ssl_arg);
    if (uses_tls || uses_packets)
        args.push_back(crypto_arg);
    args.push_back("-Wl,-dead_strip_dylibs");
#elif defined(__linux__)
    args.push_back("-pthread");
    args.push_back("-Wl,--as-needed");
    args.push_back(ssl_arg);
    args.push_back(crypto_arg);
    args.push_back("-Wl,--no-as-needed");
#endif
#if GLOIN_NATIVE_SANITIZED
    args.push_back("-fsanitize=address,undefined");
#endif
    args.push_back("-o");
    args.push_back(output_arg);
    std::string message;
    bool launch_failed = false;
    int status =
        llvm::sys::ExecuteAndWait(linker, args, std::nullopt, {}, 0, 0, &message, &launch_failed);
    if (launch_failed || status != 0) {
        error(diagnostics,
              "Native link failed" + (message.empty() ? std::string{} : ": " + message));
        return false;
    }
    if (auto rename_error = llvm::sys::fs::rename(executable_path, output)) {
        error(diagnostics, "Cannot place executable: " + rename_error.message());
        return false;
    }
    return true;
#endif
}
