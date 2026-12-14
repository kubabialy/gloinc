#include "sema.h"

std::shared_ptr<Type> Sema::check_standard_primitive(const CallExpression *call,
                                                     StandardPrimitive kind) {
    if (kind == StandardPrimitive::HashmapWord || kind == StandardPrimitive::HashmapEqual ||
        kind == StandardPrimitive::HashmapString || kind == StandardPrimitive::HashmapStringEqual) {
        const bool equal = kind == StandardPrimitive::HashmapEqual ||
                           kind == StandardPrimitive::HashmapStringEqual;
        if (call->arguments.size() != (equal ? 2u : 1u)) {
            log_error("Incorrect number of hashmap primitive arguments");
            return nullptr;
        }
        auto key = check_expression(call->arguments[0].get());
        auto core = key ? resolve_core_type(key->to_string()) : std::nullopt;
        if (!core || !(core_type_info(*core).is_integer || *core == CoreType::Bool ||
                       *core == CoreType::String)) {
            log_error("HashMap keys must be integers, bool, or string");
            return nullptr;
        }
        if ((kind == StandardPrimitive::HashmapString || kind == StandardPrimitive::HashmapStringEqual) &&
            *core != CoreType::String) {
            log_error("Hashmap string primitive requires string keys");
            return nullptr;
        }
        if (equal) {
            auto other = check_typed_expression(call->arguments[1].get(), key);
            if (!other || !other->equals(*key)) {
                log_error("Hashmap equality requires matching key types");
                return nullptr;
            }
        }
        recording->standard_calls.emplace(call, *core == CoreType::String
            ? (equal ? StandardPrimitive::HashmapStringEqual : StandardPrimitive::HashmapString)
            : (equal ? StandardPrimitive::HashmapEqual : StandardPrimitive::HashmapWord));
        return get_builtin_type(equal ? "bool" : "i64");
    }
    auto reference = [&](const char *name) {
        return std::make_shared<PointerType>(get_builtin_type(name), false, false);
    };
    std::vector<std::shared_ptr<Type>> parameters;
    auto byte_pointer = std::make_shared<PointerType>(get_builtin_type("u8"), true, false);
    if (kind == StandardPrimitive::HashmapMask)
        parameters = {get_builtin_type("i64"), get_builtin_type("i64")};
    else if (kind == StandardPrimitive::TaskOpen)
        parameters = {reference("u64"), get_builtin_type("u16"), get_builtin_type("u64"),
                      get_builtin_type("u16")};
    else if (kind == StandardPrimitive::TaskClose)
        parameters = {reference("u64")};
    else if (kind == StandardPrimitive::TaskAccept || kind == StandardPrimitive::TaskDisconnect) {
        auto executor = standard_record("task", "Executor");
        if (!executor)
            return nullptr;
        parameters = {std::make_shared<PointerType>(executor, false, true)};
        if (kind == StandardPrimitive::TaskAccept)
            parameters.insert(parameters.end(),
                              {get_builtin_type("i32"), reference("u64"), reference("i32")});
        else
            parameters.push_back(get_builtin_type("u64"));
    } else if (kind == StandardPrimitive::TimeMonotonic)
        parameters = {reference("u64"), reference("i32")};
    else if (kind == StandardPrimitive::RandomSplitMix64)
        parameters = {reference("u64")};
    else if (kind >= StandardPrimitive::MathUnaryF32 && kind <= StandardPrimitive::MathBinaryF64) {
        const char *scalar =
            kind == StandardPrimitive::MathUnaryF32 || kind == StandardPrimitive::MathBinaryF32
                ? "f32"
                : "f64";
        parameters = {get_builtin_type("i32"), get_builtin_type(scalar)};
        if (kind == StandardPrimitive::MathBinaryF32 || kind == StandardPrimitive::MathBinaryF64)
            parameters.push_back(get_builtin_type(scalar));
        parameters.push_back(reference(scalar));
    } else if (kind == StandardPrimitive::FsMetadata)
        parameters = {get_builtin_type("string"), reference("i32"), reference("u64"),
                      reference("i32")};
    else if (kind == StandardPrimitive::FsMkdir || kind == StandardPrimitive::FsRemoveFile ||
             kind == StandardPrimitive::FsRemoveDir)
        parameters = {get_builtin_type("string"), reference("i32")};
    else if (kind == StandardPrimitive::FsRenameReplace || kind == StandardPrimitive::FsSymlink)
        parameters = {get_builtin_type("string"), get_builtin_type("string"), reference("i32")};
    else if (kind == StandardPrimitive::FsReplaceFile)
        parameters = {get_builtin_type("string"), get_builtin_type("string"), get_builtin_type("string"), reference("i32")};
    else if (kind == StandardPrimitive::FsReadLink || kind == StandardPrimitive::FsCanonicalPath ||
             kind == StandardPrimitive::FsTempDir)
        parameters = {get_builtin_type("string"), reference("u8"), get_builtin_type("u64"),
                      reference("u64"), reference("i32")};
    else if (kind == StandardPrimitive::FsDirOpen)
        parameters = {get_builtin_type("string"),
                      std::make_shared<PointerType>(byte_pointer, false, false), reference("i32")};
    else if (kind == StandardPrimitive::FsDirNext)
        parameters = {byte_pointer, reference("u64"), reference("i32"), reference("i32")};
    else if (kind == StandardPrimitive::FsDirClose)
        parameters = {byte_pointer, reference("i32")};
    else if (kind == StandardPrimitive::FsStringView)
        parameters = {byte_pointer, get_builtin_type("u64")};
    else if (kind == StandardPrimitive::ProcessCount || kind == StandardPrimitive::WorkerCapacity)
        parameters = {};
    else if (kind == StandardPrimitive::ProcessArg || kind == StandardPrimitive::ProcessEnv)
        parameters = {get_builtin_type(kind == StandardPrimitive::ProcessArg ? "u64" : "string"),
                      reference("u64"), reference("i32")};
    else if (kind == StandardPrimitive::ProcessCwd)
        parameters = {reference("u8"), get_builtin_type("u64"), reference("u64"), reference("i32")};
    else if (kind == StandardPrimitive::ProcessStart)
        parameters = {get_builtin_type("string"),
                      std::make_shared<PointerType>(get_builtin_type("string"), true, true),
                      get_builtin_type("u64"), reference("i64"), reference("i32")};
    else if (kind == StandardPrimitive::ProcessWait || kind == StandardPrimitive::ProcessObserve)
        parameters = {get_builtin_type("i64"), get_builtin_type("i32"), reference("i32"),
                      reference("i32"), reference("i32")};
    else if (kind == StandardPrimitive::ProcessSignal || kind == StandardPrimitive::ProcessGroupSignal)
        parameters = {get_builtin_type("i64"), get_builtin_type("i32"), reference("i32")};
    else if (kind == StandardPrimitive::ProcessStartPiped)
        parameters = {get_builtin_type("string"),
                      std::make_shared<PointerType>(get_builtin_type("string"), true, true),
                      get_builtin_type("u64"), reference("i64"), reference("i32"),
                      reference("i32"), reference("i32"), reference("i32")};
    else if (kind == StandardPrimitive::ProcessPipeRead || kind == StandardPrimitive::ProcessPipeWrite)
        parameters = {get_builtin_type("i32"),
                      std::make_shared<PointerType>(get_builtin_type("u8"), false,
                                                    kind == StandardPrimitive::ProcessPipeWrite),
                      get_builtin_type("u64"), reference("u64"), reference("i32")};
    else if (kind == StandardPrimitive::ProcessPipeClose)
        parameters = {get_builtin_type("i32"), reference("i32")};
    else if (kind == StandardPrimitive::ProcessPipeWait)
        parameters = {get_builtin_type("i32"), get_builtin_type("i32"), get_builtin_type("i32"),
                      get_builtin_type("i32"), reference("i32"), reference("i32")};
    else if (kind == StandardPrimitive::ProcessStartOptions)
        parameters = {get_builtin_type("string"), get_builtin_type("string"),
                      std::make_shared<PointerType>(get_builtin_type("string"), true, true), get_builtin_type("u64"),
                      std::make_shared<PointerType>(get_builtin_type("string"), true, true), get_builtin_type("u64"),
                      get_builtin_type("i32"), get_builtin_type("i32"), get_builtin_type("i32"),
                      get_builtin_type("u64"),
                      reference("i64"), reference("i32"), reference("i32"), reference("i32"), reference("i32")};
    else if (kind == StandardPrimitive::IoStandard)
        parameters = {get_builtin_type("i32")};
    else if (kind == StandardPrimitive::IoOpen)
        parameters = {get_builtin_type("string"), get_builtin_type("i32"), reference("i32"),
                      reference("i32")};
    else if (kind == StandardPrimitive::IoRead)
        parameters = {
            byte_pointer,     reference("u8"), get_builtin_type("u64"), get_builtin_type("i32"),
            reference("u64"), reference("i32")};
    else if (kind == StandardPrimitive::IoReadBytes)
        parameters = {byte_pointer, reference("u8"), get_builtin_type("u64"),
                      reference("u64"), reference("i32")};
    else if (kind == StandardPrimitive::IoWrite)
        parameters = {byte_pointer, get_builtin_type("string"), get_builtin_type("i32"),
                      reference("u64"), reference("i32")};
    else if (kind == StandardPrimitive::IoWriteBytes)
        parameters = {byte_pointer,
                      std::make_shared<PointerType>(get_builtin_type("u8"), false, true),
                      get_builtin_type("u64"), get_builtin_type("i32"), reference("u64"),
                      reference("i32")};
    else if (kind == StandardPrimitive::IoFlush || kind == StandardPrimitive::IoClose)
        parameters = {byte_pointer, reference("i32")};
    else if (kind == StandardPrimitive::IoErrorMessage)
        parameters = {get_builtin_type("i32"), reference("u8"), reference("u64")};
    else if (kind == StandardPrimitive::NetOpen)
        parameters = {reference("i32"), reference("i32")};
    else if (kind == StandardPrimitive::NetBind || kind == StandardPrimitive::NetConnect)
        parameters = {get_builtin_type("i32"), get_builtin_type("u32"),
                      get_builtin_type("u16"), reference("i32")};
    else if (kind == StandardPrimitive::NetReuseAddress)
        parameters = {get_builtin_type("i32"), get_builtin_type("i32"), reference("i32")};
    else if (kind == StandardPrimitive::NetListen)
        parameters = {get_builtin_type("i32"), get_builtin_type("i32"), reference("i32")};
    else if (kind == StandardPrimitive::NetAccept)
        parameters = {get_builtin_type("i32"), reference("i32"), reference("u32"),
                      reference("u16"), reference("i32")};
    else if (kind == StandardPrimitive::NetFinishConnect || kind == StandardPrimitive::NetClose ||
             kind == StandardPrimitive::NetShutdownWrite)
        parameters = {get_builtin_type("i32"), reference("i32")};
    else if (kind == StandardPrimitive::NetWait)
        parameters = {get_builtin_type("i32"), get_builtin_type("i32"),
                      get_builtin_type("i32"), reference("i32"), reference("i32")};
    else if (kind == StandardPrimitive::NetWaitMany)
        parameters = {reference("i32"),
                      std::make_shared<PointerType>(get_builtin_type("i32"), false, true),
                      reference("i32"), get_builtin_type("u64"), get_builtin_type("i32"),
                      reference("u64"), reference("i32")};
    else if (kind == StandardPrimitive::NetResolveIpv4)
        parameters = {get_builtin_type("string"), reference("u32"),
                      get_builtin_type("u64"), reference("u64"), reference("i32")};
    else if (kind == StandardPrimitive::NetRecv || kind == StandardPrimitive::NetSend)
        parameters = {get_builtin_type("i32"),
                      std::make_shared<PointerType>(get_builtin_type("u8"), false,
                                                    kind == StandardPrimitive::NetSend),
                      get_builtin_type("u64"), reference("u64"), reference("i32")};
    else if (kind == StandardPrimitive::NetSendText)
        parameters = {get_builtin_type("i32"), get_builtin_type("string"),
                      reference("u64"), reference("i32")};
    else if (kind == StandardPrimitive::NetLocal)
        parameters = {get_builtin_type("i32"), reference("u32"), reference("u16"),
                      reference("i32")};
    else if (kind == StandardPrimitive::NetTlsCreate)
        parameters = {get_builtin_type("i32"), get_builtin_type("string"),
                      get_builtin_type("string"),
                      std::make_shared<PointerType>(byte_pointer, false, false), reference("i32")};
    else if (kind == StandardPrimitive::NetTunOpen)
        parameters = {get_builtin_type("string"), reference("i32"), reference("i32"), reference("i32")};
    else if (kind == StandardPrimitive::NetPacketRead || kind == StandardPrimitive::NetPacketWrite)
        parameters = {get_builtin_type("i32"), get_builtin_type("i32"),
                      std::make_shared<PointerType>(get_builtin_type("u8"), false, kind == StandardPrimitive::NetPacketWrite),
                      get_builtin_type("u64"), reference("u64"), reference("i32")};
    else if (kind == StandardPrimitive::NetIsnSeed)
        parameters = {reference("u8")};
    else if (kind == StandardPrimitive::NetIsn6Next)
        parameters = {std::make_shared<PointerType>(get_builtin_type("u8"), false, true),
                      std::make_shared<PointerType>(get_builtin_type("u8"), false, true), get_builtin_type("u16"),
                      std::make_shared<PointerType>(get_builtin_type("u8"), false, true), get_builtin_type("u16"),
                      get_builtin_type("u64"), reference("u32")};
    else if (kind == StandardPrimitive::NetIsnNext)
        parameters = {std::make_shared<PointerType>(get_builtin_type("u8"), false, true),
                      get_builtin_type("u32"), get_builtin_type("u16"), get_builtin_type("u32"),
                      get_builtin_type("u16"), get_builtin_type("u64"), reference("u32")};
    else if (kind == StandardPrimitive::NetTlsBufferCreate)
        parameters = {get_builtin_type("u64"), get_builtin_type("string"), get_builtin_type("string"),
                      std::make_shared<PointerType>(byte_pointer, false, false), reference("i32")};
    else if (kind == StandardPrimitive::NetTlsBufferServerCreate)
        parameters = {get_builtin_type("u64"), byte_pointer,
                      std::make_shared<PointerType>(byte_pointer, false, false), reference("i32")};
    else if (kind == StandardPrimitive::NetTlsBufferFeed)
        parameters = {byte_pointer, std::make_shared<PointerType>(get_builtin_type("u8"), true, true),
                      get_builtin_type("u64"), get_builtin_type("i32"), reference("u64")};
    else if (kind == StandardPrimitive::NetTlsBufferDrain)
        parameters = {byte_pointer, reference("u8"), get_builtin_type("u64"), reference("u64")};
    else if (kind == StandardPrimitive::NetTlsServerConfig)
        parameters = {get_builtin_type("string"), get_builtin_type("string"),
                      std::make_shared<PointerType>(byte_pointer, false, false), reference("i32")};
    else if (kind == StandardPrimitive::NetTlsServerCreate)
        parameters = {get_builtin_type("i32"), byte_pointer,
                      std::make_shared<PointerType>(byte_pointer, false, false), reference("i32")};
    else if (kind == StandardPrimitive::NetTlsHandshake || kind == StandardPrimitive::NetTlsShutdown)
        parameters = {byte_pointer, reference("i32"), reference("i32")};
    else if (kind == StandardPrimitive::NetTlsRead || kind == StandardPrimitive::NetTlsWrite)
        parameters = {byte_pointer,
                      std::make_shared<PointerType>(get_builtin_type("u8"), false,
                                                    kind == StandardPrimitive::NetTlsWrite),
                      get_builtin_type("u64"), reference("u64"), reference("i32"),
                      reference("i32")};
    else if (kind == StandardPrimitive::NetTlsClose || kind == StandardPrimitive::NetTlsServerConfigClose)
        parameters = {byte_pointer};
    else if (auto spec = numeric_signature(kind)) {
        if (spec->group == NumericPrimitiveGroup::Parse)
            parameters = {get_builtin_type("string"), reference(spec->output)};
        else {
            parameters = {get_builtin_type(spec->input)};
            if (spec->group == NumericPrimitiveGroup::Fixed)
                parameters.push_back(get_builtin_type("u32"));
            if (spec->mode)
                parameters.push_back(get_builtin_type("i32"));
            if (spec->group != NumericPrimitiveGroup::Convert)
                parameters.push_back(reference("u8"));
            parameters.push_back(reference(spec->output));
        }
    } else if (kind == StandardPrimitive::ParseI32)
        parameters = {get_builtin_type("string"), reference("i32")};
    else if (kind == StandardPrimitive::FormatI32)
        parameters = {get_builtin_type("i32"), reference("u8"), reference("u64")};
    else if (kind == StandardPrimitive::Input)
        parameters = {reference("u8"), get_builtin_type("u64"), reference("u64")};
    else if (kind == StandardPrimitive::StringCopy)
        parameters = {get_builtin_type("string"), reference("u8")};
    else if (kind == StandardPrimitive::StringLength)
        parameters = {get_builtin_type("string")};
    else if (kind == StandardPrimitive::StringByte)
        parameters = {get_builtin_type("string"), get_builtin_type("u64")};
    else if (kind == StandardPrimitive::StringSlice)
        parameters = {get_builtin_type("string"), get_builtin_type("u64"), get_builtin_type("u64")};
    else if (kind == StandardPrimitive::StringStore || kind == StandardPrimitive::StringWrite)
        parameters = {std::make_shared<PointerType>(get_builtin_type("u8"), true, false),
                      get_builtin_type("u64"), get_builtin_type("u64"),
                      get_builtin_type(kind == StandardPrimitive::StringStore ? "u8" : "string")};
    else
        parameters = {std::make_shared<PointerType>(get_builtin_type("u8"), true, true),
                      get_builtin_type("u64")};
    if (call->arguments.size() != parameters.size()) {
        log_error("Incorrect number of standard-library primitive arguments");
        return nullptr;
    }
    for (size_t i = 0; i < parameters.size(); ++i) {
        auto actual = check_typed_expression(call->arguments[i].get(), parameters[i]);
        if (!actual)
            return nullptr;
        if (!actual->equals(*parameters[i])) {
            log_error("Standard-library primitive argument type mismatch");
            return nullptr;
        }
    }
    recording->standard_calls.emplace(call, kind);
    if (kind == StandardPrimitive::IoStandard || kind == StandardPrimitive::IoOpen ||
        kind == StandardPrimitive::ProcessArg || kind == StandardPrimitive::ProcessEnv ||
        kind == StandardPrimitive::FsDirNext)
        return byte_pointer;
    if (kind == StandardPrimitive::WorkerCapacity)
        return get_builtin_type("u32");
    return get_builtin_type(
        (kind == StandardPrimitive::StringLength || kind == StandardPrimitive::ProcessCount ||
         kind == StandardPrimitive::RandomSplitMix64)
            ? "u64"
        : kind == StandardPrimitive::HashmapMask ? "i64"
        : kind == StandardPrimitive::StringByte ? "u8"
        : kind == StandardPrimitive::StringCopy || kind == StandardPrimitive::StringSlice ||
                kind == StandardPrimitive::StringView ||
                kind == StandardPrimitive::StringBufferView ||
                kind == StandardPrimitive::IoStringView ||
                kind == StandardPrimitive::ProcessStringView ||
                kind == StandardPrimitive::FsStringView
            ? "string"
        : kind == StandardPrimitive::FormatI32 || kind == StandardPrimitive::StringStore ||
                kind == StandardPrimitive::StringWrite
            ? "void"
            : "i32");
}
