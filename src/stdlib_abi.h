#pragma once
#include <array>
#include <optional>
#include <string_view>

// Native operations precede descriptor-only operations: indices match both tables.
enum class StandardPrimitive {
    ParseI32,
    FormatI32,
    Input,
    StringCopy,
    ParseI64,
    ParseU64,
    ParseF32,
    ParseF64,
    ParseBool,
    FormatI64,
    FormatU64,
    FormatU16,
    FormatI8,
    FormatI16,
    FormatU8,
    FormatU32,
    FormatF32,
    FormatF64,
    FormatF32Fixed,
    FormatF64Fixed,
    I32ToI64,
    I64ToI32,
    I64ToU64,
    U64ToI64,
    I64ToF64,
    U64ToF64,
    F64ToI64,
    F64ToU64,
    F32ToF64,
    F64ToF32,
    IoStandard,
    IoOpen,
    IoRead,
    IoWrite,
    IoReadBytes,
    IoWriteBytes,
    IoFlush,
    IoClose,
    IoErrorMessage,
    NetOpen,
    NetBind,
    NetReuseAddress,
    NetListen,
    NetAccept,
    NetConnect,
    NetFinishConnect,
    NetWait,
    NetWaitMany,
    NetShutdownWrite,
    NetResolveIpv4,
    NetRecv,
    NetSend,
    NetSendText,
    NetLocal,
    NetTlsCreate,
    NetTlsHandshake,
    NetTlsRead,
    NetTlsWrite,
    NetTlsClose,
    NetTlsServerConfig,
    NetTlsServerConfigClose,
    NetTlsServerCreate,
    NetTlsShutdown,
    NetTlsBufferCreate,
    NetTlsBufferServerCreate,
    NetTlsBufferFeed,
    NetTlsBufferDrain,
    NetTunOpen,
    NetPacketRead,
    NetPacketWrite,
    NetIsnSeed,
    NetIsnNext,
    NetIsn6Next,
    NetClose,
    FsMetadata,
    FsMkdir,
    FsRemoveFile,
    FsRenameReplace,
    FsDirOpen,
    FsDirNext,
    FsDirClose,
    FsSymlink,
    FsReadLink,
    FsCanonicalPath,
    FsTempDir,
    FsRemoveDir,
    FsReplaceFile,
    ProcessCount,
    ProcessArg,
    ProcessEnv,
    ProcessCwd,
    ProcessStart,
    ProcessWait,
    ProcessSignal,
    ProcessStartPiped,
    ProcessPipeRead,
    ProcessPipeWrite,
    ProcessPipeClose,
    ProcessPipeWait,
    ProcessStartOptions,
    ProcessObserve,
    ProcessGroupSignal,
    MathUnaryF32,
    MathUnaryF64,
    MathBinaryF32,
    MathBinaryF64,
    WorkerCapacity,
    TaskOpen,
    TaskClose,
    TaskAccept,
    TaskDisconnect,
    TimeMonotonic,
    RandomSplitMix64,
    HashmapWord,
    HashmapString,
    HashmapStringEqual,
    ProcessStringView,
    FsStringView,
    IoStringView,
    StringView,
    StringLength,
    StringByte,
    StringSlice,
    StringBufferView,
    StringStore,
    StringWrite,
    HashmapEqual,
    HashmapMask
};
inline constexpr std::array<std::string_view, 128> standard_primitive_names{"__std_parse_i32",
                                                                           "__std_format_i32",
                                                                           "__std_input",
                                                                           "__strings_copy",
                                                                           "__std_parse_i64",
                                                                           "__std_parse_u64",
                                                                           "__std_parse_f32",
                                                                           "__std_parse_f64",
                                                                           "__std_parse_bool",
                                                                           "__std_format_i64",
                                                                           "__std_format_u64",
                                                                           "__std_format_u16",
                                                                           "__std_format_i8",
                                                                           "__std_format_i16",
                                                                           "__std_format_u8",
                                                                           "__std_format_u32",
                                                                           "__std_format_f32",
                                                                           "__std_format_f64",
                                                                           "__std_format_f32_fixed",
                                                                           "__std_format_f64_fixed",
                                                                           "__std_i64_from_i32",
                                                                           "__std_i32_from_i64",
                                                                           "__std_u64_from_i64",
                                                                           "__std_i64_from_u64",
                                                                           "__std_f64_from_i64",
                                                                           "__std_f64_from_u64",
                                                                           "__std_i64_from_f64",
                                                                           "__std_u64_from_f64",
                                                                           "__std_f64_from_f32",
                                                                           "__std_f32_from_f64",
                                                                           "__io_standard",
                                                                           "__io_open",
                                                                           "__io_read",
                                                                           "__io_write",
                                                                           "__io_read_bytes",
                                                                           "__io_write_bytes",
                                                                           "__io_flush",
                                                                           "__io_close",
                                                                           "__io_error_message",
                                                                           "__net_open",
                                                                           "__net_bind",
                                                                           "__net_reuse_address",
                                                                           "__net_listen",
                                                                           "__net_accept",
                                                                           "__net_connect",
                                                                           "__net_finish_connect",
                                                                           "__net_wait",
                                                                           "__net_wait_many",
                                                                           "__net_shutdown_write",
                                                                           "__net_resolve_ipv4",
                                                                           "__net_recv",
                                                                           "__net_send",
                                                                           "__net_send_text",
                                                                           "__net_local",
                                                                           "__net_tls_create",
                                                                           "__net_tls_handshake",
                                                                           "__net_tls_read",
                                                                           "__net_tls_write",
                                                                           "__net_tls_close",
                                                                           "__net_tls_server_config",
                                                                           "__net_tls_server_config_close",
                                                                           "__net_tls_server_create",
                                                                           "__net_tls_shutdown",
                                                                           "__net_tls_buffer_create",
"__net_tls_buffer_server_create",
"__net_tls_buffer_feed",
"__net_tls_buffer_drain",
"__net_tun_open",
"__net_packet_read",
"__net_packet_write",
"__net_isn_seed",
"__net_isn_next",
"__net_isn6_next",
"__net_close",
                                                                           "__fs_metadata",
                                                                           "__fs_mkdir",
                                                                           "__fs_remove_file",
                                                                           "__fs_rename_replace",
                                                                           "__fs_dir_open",
                                                                           "__fs_dir_next",
                                                                           "__fs_dir_close",
                                                                           "__fs_symlink",
                                                                           "__fs_read_link",
                                                                           "__fs_canonical_path",
                                                                           "__fs_temp_dir",
                                                                           "__fs_remove_dir",
                                                                           "__fs_replace_file",
                                                                           "__process_arg_count",
                                                                           "__process_arg",
                                                                           "__process_env",
                                                                           "__process_cwd",
                                                                           "__process_start",
                                                                           "__process_wait",
                                                                           "__process_signal",
                                                                           "__process_start_piped",
                                                                           "__process_pipe_read",
                                                                           "__process_pipe_write",
                                                                           "__process_pipe_close",
                                                                           "__process_pipe_wait",
                                                                           "__process_start_options",
                                                                           "__process_observe",
                                                                           "__process_group_signal",
                                                                           "__math_unary_f32",
                                                                           "__math_unary_f64",
                                                                           "__math_binary_f32",
                                                                           "__math_binary_f64",
                                                                           "__worker_capacity",
                                                                           "__task_open",
                                                                           "__task_close",
                                                                           "__task_accept",
                                                                           "__task_disconnect",
                                                                           "__time_monotonic",
                                                                           "__random_splitmix64",
                                                                           "__hashmap_hash",
                                                                           "__hashmap_hash_string",
                                                                           "__hashmap_string_equal",
                                                                           "__process_string_view",
                                                                           "__fs_string_view",
                                                                           "__io_string_view",
                                                                           "__std_string_view",
                                                                           "__strings_length",
                                                                           "__strings_byte",
                                                                           "__strings_slice",
                                                                           "__strings_buffer_view",
                                                                           "__strings_store",
                                                                           "__strings_write",
                                                                           "__hashmap_equal",
                                                                           "__hashmap_mask"};
inline constexpr std::array<std::string_view, 116> standard_runtime_names{
    "gloin_std_parse_i32",
    "gloin_std_format_i32",
    "gloin_std_input",
    "gloin_strings_copy",
    "gloin_std_parse_i64",
    "gloin_std_parse_u64",
    "gloin_std_parse_f32",
    "gloin_std_parse_f64",
    "gloin_std_parse_bool",
    "gloin_std_format_i64",
    "gloin_std_format_u64",
    "gloin_std_format_u16",
    "gloin_std_format_i8",
    "gloin_std_format_i16",
    "gloin_std_format_u8",
    "gloin_std_format_u32",
    "gloin_std_format_f32",
    "gloin_std_format_f64",
    "gloin_std_format_f32_fixed",
    "gloin_std_format_f64_fixed",
    "gloin_std_i64_from_i32",
    "gloin_std_i32_from_i64",
    "gloin_std_u64_from_i64",
    "gloin_std_i64_from_u64",
    "gloin_std_f64_from_i64",
    "gloin_std_f64_from_u64",
    "gloin_std_i64_from_f64",
    "gloin_std_u64_from_f64",
    "gloin_std_f64_from_f32",
    "gloin_std_f32_from_f64",
    "gloin_io_standard",
    "gloin_io_open",
    "gloin_io_read",
    "gloin_io_write",
    "gloin_io_read_bytes",
    "gloin_io_write_bytes",
    "gloin_io_flush",
    "gloin_io_close",
    "gloin_io_error_message",
    "gloin_net_open",
    "gloin_net_bind",
    "gloin_net_reuse_address",
    "gloin_net_listen",
    "gloin_net_accept",
    "gloin_net_connect",
    "gloin_net_finish_connect",
    "gloin_net_wait",
    "gloin_net_wait_many",
    "gloin_net_shutdown_write",
    "gloin_net_resolve_ipv4",
    "gloin_net_recv",
    "gloin_net_send",
    "gloin_net_send_text",
    "gloin_net_local",
    "gloin_net_tls_create",
    "gloin_net_tls_handshake",
    "gloin_net_tls_read",
    "gloin_net_tls_write",
    "gloin_net_tls_close",
    "gloin_net_tls_server_config",
    "gloin_net_tls_server_config_close",
    "gloin_net_tls_server_create",
    "gloin_net_tls_shutdown",
    "gloin_net_tls_buffer_create",
"gloin_net_tls_buffer_server_create",
"gloin_net_tls_buffer_feed",
"gloin_net_tls_buffer_drain",
"gloin_net_tun_open",
"gloin_net_packet_read",
"gloin_net_packet_write",
"gloin_net_isn_seed",
"gloin_net_isn_next",
"gloin_net_isn6_next",
"gloin_net_close",
    "gloin_fs_metadata",
    "gloin_fs_mkdir",
    "gloin_fs_remove_file",
    "gloin_fs_rename_replace",
    "gloin_fs_dir_open",
    "gloin_fs_dir_next",
    "gloin_fs_dir_close",
    "gloin_fs_symlink",
    "gloin_fs_read_link",
    "gloin_fs_canonical_path",
    "gloin_fs_temp_dir",
    "gloin_fs_remove_dir",
    "gloin_fs_replace_file",
    "gloin_process_arg_count",
    "gloin_process_arg",
    "gloin_process_env",
    "gloin_process_cwd",
    "gloin_process_start",
    "gloin_process_wait",
    "gloin_process_signal",
    "gloin_process_start_piped",
    "gloin_process_pipe_read",
    "gloin_process_pipe_write",
    "gloin_process_pipe_close",
    "gloin_process_pipe_wait",
    "gloin_process_start_options",
    "gloin_process_observe",
    "gloin_process_group_signal",
    "gloin_math_unary_f32",
    "gloin_math_unary_f64",
    "gloin_math_binary_f32",
    "gloin_math_binary_f64",
    "gloin_worker_capacity",
    "gloin_task_open",
    "gloin_task_close",
    "gloin_task_accept",
    "gloin_task_disconnect",
    "gloin_time_monotonic",
    "gloin_random_splitmix64",
    "gloin_hashmap_word",
    "gloin_hashmap_string",
    "gloin_hashmap_string_equal"};
inline bool standard_primitive_allowed(StandardPrimitive kind, std::string_view module) {
    if ((kind >= StandardPrimitive::HashmapWord && kind <= StandardPrimitive::HashmapStringEqual) ||
        kind == StandardPrimitive::HashmapEqual || kind == StandardPrimitive::HashmapMask)
        return module == "hashmap";
    if (kind == StandardPrimitive::TaskOpen || kind == StandardPrimitive::TaskClose)
        return module == "task";
    if (kind == StandardPrimitive::TaskAccept || kind == StandardPrimitive::TaskDisconnect)
        return module == "net";
    if (kind == StandardPrimitive::WorkerCapacity)
        return module == "threads";
    if (kind == StandardPrimitive::TimeMonotonic)
        return module == "time";
    if (kind == StandardPrimitive::RandomSplitMix64)
        return module == "random";
    if (kind >= StandardPrimitive::MathUnaryF32 && kind <= StandardPrimitive::MathBinaryF64)
        return module == "math";
    if ((kind >= StandardPrimitive::FsMetadata && kind <= StandardPrimitive::FsReplaceFile) ||
        kind == StandardPrimitive::FsStringView)
        return module == "fs";
    if ((kind >= StandardPrimitive::ProcessCount && kind <= StandardPrimitive::ProcessGroupSignal) ||
        kind == StandardPrimitive::ProcessStringView)
        return module == "process";
    if ((kind >= StandardPrimitive::IoStandard && kind <= StandardPrimitive::IoErrorMessage) ||
        kind == StandardPrimitive::IoStringView)
        return module == "io";
    if (kind >= StandardPrimitive::NetOpen && kind <= StandardPrimitive::NetClose)
        return module == "net";
    const bool strings =
        kind == StandardPrimitive::StringCopy || kind == StandardPrimitive::StringLength ||
        kind == StandardPrimitive::StringByte || kind == StandardPrimitive::StringSlice ||
        kind == StandardPrimitive::StringBufferView || kind == StandardPrimitive::StringStore ||
        kind == StandardPrimitive::StringWrite;
    return module == (strings ? "strings" : "std");
}
template <size_t N>
inline std::optional<StandardPrimitive>
standard_operation(std::string_view name, const std::array<std::string_view, N> &names) {
    for (size_t i = 0; i < N; ++i)
        if (name == names[i])
            return static_cast<StandardPrimitive>(i);
    return std::nullopt;
}

enum class NumericPrimitiveGroup { Parse, Format, Fixed, Convert };
struct NumericPrimitiveSignature {
    NumericPrimitiveGroup group;
    const char *input;
    const char *output;
    bool mode;
};
inline std::optional<NumericPrimitiveSignature> numeric_signature(StandardPrimitive kind) {
    switch (kind) {
    case StandardPrimitive::ParseI64:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Parse, "string", "i64", false};
    case StandardPrimitive::ParseU64:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Parse, "string", "u64", false};
    case StandardPrimitive::ParseF32:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Parse, "string", "f32", false};
    case StandardPrimitive::ParseF64:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Parse, "string", "f64", false};
    case StandardPrimitive::ParseBool:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Parse, "string", "u8", false};
    case StandardPrimitive::FormatI64:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Format, "i64", "u64", false};
    case StandardPrimitive::FormatU64:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Format, "u64", "u64", false};
    case StandardPrimitive::FormatU16:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Format, "u16", "u64", false};
    case StandardPrimitive::FormatI8:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Format, "i8", "u64", false};
    case StandardPrimitive::FormatI16:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Format, "i16", "u64", false};
    case StandardPrimitive::FormatU8:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Format, "u8", "u64", false};
    case StandardPrimitive::FormatU32:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Format, "u32", "u64", false};
    case StandardPrimitive::FormatF32:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Format, "f32", "u64", false};
    case StandardPrimitive::FormatF64:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Format, "f64", "u64", false};
    case StandardPrimitive::FormatF32Fixed:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Fixed, "f32", "u64", false};
    case StandardPrimitive::FormatF64Fixed:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Fixed, "f64", "u64", false};
    case StandardPrimitive::I32ToI64:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Convert, "i32", "i64", false};
    case StandardPrimitive::I64ToI32:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Convert, "i64", "i32", false};
    case StandardPrimitive::I64ToU64:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Convert, "i64", "u64", false};
    case StandardPrimitive::U64ToI64:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Convert, "u64", "i64", false};
    case StandardPrimitive::I64ToF64:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Convert, "i64", "f64", true};
    case StandardPrimitive::U64ToF64:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Convert, "u64", "f64", true};
    case StandardPrimitive::F64ToI64:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Convert, "f64", "i64", true};
    case StandardPrimitive::F64ToU64:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Convert, "f64", "u64", true};
    case StandardPrimitive::F32ToF64:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Convert, "f32", "f64", false};
    case StandardPrimitive::F64ToF32:
        return NumericPrimitiveSignature{NumericPrimitiveGroup::Convert, "f64", "f32", true};
    default:
        return std::nullopt;
    }
}
