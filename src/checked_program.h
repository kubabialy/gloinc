#ifndef GLOINC_CHECKED_PROGRAM_H
#define GLOINC_CHECKED_PROGRAM_H

#include "AST.h"
#include "arena_abi.h"
#include "memory_abi.h"
#include "stdlib_abi.h"
#include "compilation_mode.h"
#include "numeric.h"
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

using SymbolId = size_t;
inline constexpr SymbolId invalid_symbol = static_cast<SymbolId>(-1);
enum class SymbolKind { Variable, Parameter, Function, Constant };
// Checked value types retain nominal struct identity independently of builtin types.
struct PointerLayer {
    bool nullable;
    bool read_only;
    bool operator==(const PointerLayer &) const = default;
};
struct ValueType {
    CoreType scalar = CoreType::Void;
    std::optional<size_t> structure;
    std::optional<size_t> const_size;
    std::vector<PointerLayer> pointers; // Outermost first; base retains its nominal identity.
    std::shared_ptr<ValueType> array_element;
    size_t array_length = 0;
    PackedBitOrder array_order = PackedBitOrder::None;
    std::shared_ptr<ValueType> slice_element;
    bool slice_read_only = false;
    PackedBitOrder slice_order = PackedBitOrder::None;
    std::shared_ptr<ValueType> thread_payload;
    bool deferred_handle = false;
    std::shared_ptr<ValueType> result_value;
    bool error_type = false;
    ValueType() = default;
    ValueType(CoreType scalar) : scalar(scalar) {}
    static ValueType record(size_t id) {
        ValueType type;
        type.structure = id;
        return type;
    }
    static ValueType size_argument(size_t value) {
        ValueType type;
        type.const_size = value;
        return type;
    }
    static ValueType array(ValueType element, size_t length,
                           PackedBitOrder order = PackedBitOrder::None) {
        ValueType type;
        type.array_element = std::make_shared<ValueType>(std::move(element));
        type.array_length = length;
        type.array_order = order;
        return type;
    }
    static ValueType slice(ValueType element, bool read_only,
                           PackedBitOrder order = PackedBitOrder::None) {
        ValueType type;
        type.slice_element = std::make_shared<ValueType>(std::move(element));
        type.slice_read_only = read_only;
        type.slice_order = order;
        return type;
    }
    static ValueType result(ValueType value) {
        ValueType type;
        type.result_value = std::make_shared<ValueType>(std::move(value));
        return type;
    }
    static ValueType error() {
        ValueType type;
        type.error_type = true;
        return type;
    }
    bool owns_thread() const {
        return thread_payload || (result_value && result_value->thread_payload) ||
               (array_element && array_element->thread_payload);
    }
    bool is_pointer() const { return !pointers.empty(); }
    bool is_array() const { return pointers.empty() && static_cast<bool>(array_element); }
    bool is_slice() const { return pointers.empty() && static_cast<bool>(slice_element); }
    bool is_result() const { return pointers.empty() && static_cast<bool>(result_value); }
    bool is_error() const { return pointers.empty() && error_type; }
    ValueType pointee() const {
        if (!is_pointer())
            throw std::logic_error("Value is not a pointer");
        auto result = *this;
        result.pointers.erase(result.pointers.begin());
        return result;
    }
    CoreType builtin() const {
        if (structure || const_size || thread_payload || is_pointer() || is_array() || is_slice() ||
            is_result() || is_error())
            throw std::logic_error("Aggregate/pointer is not a builtin type");
        return scalar;
    }
    bool operator==(const ValueType &other) const {
        return deferred_handle == other.deferred_handle && scalar == other.scalar &&
               structure == other.structure && const_size == other.const_size &&
               pointers == other.pointers && array_length == other.array_length &&
               array_order == other.array_order && slice_read_only == other.slice_read_only &&
               error_type == other.error_type && slice_order == other.slice_order &&
               (array_element && other.array_element ? *array_element == *other.array_element
                                                     : !array_element && !other.array_element) &&
               (slice_element && other.slice_element ? *slice_element == *other.slice_element
                                                     : !slice_element && !other.slice_element) &&
               (thread_payload && other.thread_payload
                    ? *thread_payload == *other.thread_payload
                    : !thread_payload && !other.thread_payload) &&
               (result_value && other.result_value ? *result_value == *other.result_value
                                                   : !result_value && !other.result_value);
    }
};
struct CheckedField {
    std::string name;
    ValueType type;
    bool is_public;
    bool is_mutable;
};
struct CheckedStruct {
    std::string name;
    std::vector<CheckedField> fields;
    PackedBitOrder bit_order = PackedBitOrder::None;
    std::vector<int64_t> bit_offsets;
    uint64_t byte_size = 0;
    bool is_opaque_c = false; // Nominal identity only. The pointee has no Gloin layout.
};
struct ResolvedSymbol {
    SymbolId id;
    std::string name;
    SymbolKind kind;
    ValueType type; // Value type, or function return type.
    std::vector<ValueType> parameters;
    bool is_mutable;
    SourceSpan span;
};
struct SemanticData {
    std::unordered_map<const CasePattern *, ConstantValue> case_values;
    std::unordered_map<const Node *, uint64_t> selection_domains;
    std::unordered_set<const Node *> exhaustive_selections;
    std::vector<const SourceModule *> modules; // Dependency order, each file once.
    // Concrete copies give every generic method specialization distinct node identities.
    std::vector<std::unique_ptr<FunctionDefinition>> specialized_methods;
    std::vector<std::unique_ptr<FunctionDefinition>> specialized_functions;
    std::unordered_map<const MemberAccessExpression *, SymbolId> module_constants;
    std::unordered_map<const CallExpression *, ArenaPrimitive> arena_runtime_calls;
    std::unordered_map<const CallExpression *, MemoryPrimitive> memory_runtime_calls;
    std::unordered_map<const CallExpression *, std::pair<MemoryIntrinsic, ValueType>> memory_intrinsics;
    std::unordered_map<const CallExpression *, StandardPrimitive> standard_calls;
    std::unordered_set<const CallExpression *> error_constructors;
    std::unordered_set<const CallExpression *> integer_conversions;
    // Typed allocation calls target a checked library layout method. true is try_alloc.
    std::unordered_map<const CallExpression *, bool> arena_allocations;
    std::unordered_set<const CallExpression *> arena_many_allocations;
    std::unordered_set<const CallExpression *> arena_reserved_allocations;
    std::unordered_set<const CallExpression *> arena_typed_reservations;
    std::unordered_map<const FunctionDefinition *, std::vector<const DeferStatement *>> defers;
    std::unordered_map<const ContinueStatement *, const Statement *> continue_targets;
    std::unordered_map<const BreakStatement *, const Statement *> break_targets;
    // Instance calls pass the receiver once, before explicit arguments.
    // true takes the address of struct storage; false passes a pointer value.
    std::unordered_map<const CallExpression *, bool> method_receivers;
    // Bindings needing GIR storage for source borrows or fixed-array indexing.
    // Internal element addressing does not change source mutability or alias rules.
    std::unordered_set<SymbolId> address_taken;
    std::unordered_set<const MemberAccessExpression *> indirect_members;
    std::vector<CheckedStruct> structures;
    std::unordered_set<size_t> enum_types;
    std::unordered_map<const MemberAccessExpression *, uint32_t> enum_variants;
    std::unordered_map<const MemberAccessExpression *, size_t> field_indices;
    std::unordered_map<const StructLiteral *, std::vector<size_t>> literal_fields;
    std::unordered_set<SymbolId> deferred_functions;
    std::unordered_map<const CallExpression *, SymbolId> schedules;
    std::unordered_set<const CallExpression *> collections;
    std::unordered_set<const CallExpression *> cancellations;
    std::unordered_set<const AwaitExpression *> read_awaits;
    std::unordered_set<SymbolId> spawnable_functions;
    std::unordered_map<const SpawnExpression *, SymbolId> worker_launches;
    std::unordered_map<const CallExpression *, const Identifier *> worker_joins;
    std::unordered_map<const CallExpression *, const IndexExpression *> worker_slot_joins;
    std::unordered_map<const AssignmentExpression *, const IndexExpression *> worker_slot_stores;
    std::unordered_set<const CallExpression *> runtime_calls;
    // C linkage shares one namespace across the entire import graph.
    std::unordered_map<std::string, SymbolId> c_imports;
    std::unordered_map<SymbolId, std::string> linkage_names;
    TargetInfo target;
    CompilationMode mode = CompilationMode::Module;
    std::optional<SymbolId> entry_point;
    std::unordered_map<SymbolId, ConstantValue> constants;
    std::unordered_map<const Expression *, ConstantValue> literals;
    std::unordered_map<const Node *, ValueType> types;
    std::unordered_map<const Identifier *, SymbolId> bindings;
    std::vector<ResolvedSymbol> symbols;

    bool is_c_import(SymbolId id) const {
        auto found = c_imports.find(symbols.at(id).name);
        return found != c_imports.end() && found->second == id;
    }
};

class Sema;
class CodeGen;
class CheckedProgram {
  public:
    CheckedProgram(const CheckedProgram &) = delete;
    CheckedProgram &operator=(const CheckedProgram &) = delete;
    const std::vector<ResolvedSymbol> &symbols() const { return data.symbols; }
    TargetInfo target() const { return data.target; }
    CompilationMode mode() const { return data.mode; }
    std::optional<SymbolId> entry_point() const { return data.entry_point; }
    size_t typed_node_count() const { return data.types.size(); }
    size_t bound_name_count() const { return data.bindings.size(); }

  private:
    friend class Sema;
    friend class CodeGen;
    CheckedProgram(std::vector<std::unique_ptr<Statement>> program, SemanticData data)
        : program(std::move(program)), data(std::move(data)) {}
    // AST storage cannot be accessed/mutated through the public checked-program API.
    std::vector<std::unique_ptr<Statement>> program;
    SemanticData data;
};
#endif
