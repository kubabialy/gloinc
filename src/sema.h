#ifndef GLOINC_SEMA_H
#define GLOINC_SEMA_H

#include "AST.h"
#include "checked_program.h"
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct Type {
    virtual ~Type() = default;
    virtual std::string to_string() const = 0;
    virtual bool equals(const Type &other) const = 0;
};

struct PrimitiveType : public Type {
    std::string name;

    explicit PrimitiveType(std::string name) : name(std::move(name)) {}

    std::string to_string() const override { return name; }
    bool equals(const Type &other) const override {
        if (const auto *other_prim = dynamic_cast<const PrimitiveType *>(&other)) {
            return name == other_prim->name;
        }
        return false;
    }
};

struct VoidType : public Type {
    std::string to_string() const override { return "void"; }
    bool equals(const Type &other) const override {
        return dynamic_cast<const VoidType *>(&other) != nullptr;
    }
};

// A compile-time array length carried through generic specialization only.
struct ConstSizeType : public Type {
    size_t value;
    explicit ConstSizeType(size_t value) : value(value) {}
    std::string to_string() const override { return std::to_string(value); }
    bool equals(const Type &other) const override {
        auto *size = dynamic_cast<const ConstSizeType *>(&other);
        return size && value == size->value;
    }
};

inline bool is_const_size_parameter(const std::string &name) {
    return !name.empty() && name.front() == '#';
}
inline std::string generic_parameter_name(const std::string &name) {
    return is_const_size_parameter(name) ? name.substr(1) : name;
}

struct FunctionType : public Type {
    std::shared_ptr<Type> return_type;
    std::vector<std::shared_ptr<Type>> param_types;

    FunctionType(std::shared_ptr<Type> ret, std::vector<std::shared_ptr<Type>> params)
        : return_type(std::move(ret)), param_types(std::move(params)) {}

    std::string to_string() const override {
        std::stringstream ss;
        ss << "fn(";
        for (size_t i = 0; i < param_types.size(); ++i) {
            ss << param_types[i]->to_string();
            if (i < param_types.size() - 1)
                ss << ", ";
        }
        ss << ") -> " << return_type->to_string();
        return ss.str();
    }

    bool equals(const Type &other) const override {
        if (const auto *other_fn = dynamic_cast<const FunctionType *>(&other)) {
            if (!return_type->equals(*other_fn->return_type))
                return false;
            if (param_types.size() != other_fn->param_types.size())
                return false;
            for (size_t i = 0; i < param_types.size(); ++i) {
                if (!param_types[i]->equals(*other_fn->param_types[i]))
                    return false;
            }
            return true;
        }
        return false;
    }
};

struct StructType : public Type {
    struct Field {
        std::string name;
        std::shared_ptr<Type> type;
        bool is_public;
    };

    std::string name;
    std::vector<Field> fields;
    bool is_packed;
    std::optional<size_t> identity;
    const SourceModule *owner = nullptr;
    bool is_public = false;
    std::unordered_map<std::string, const FunctionDefinition *> methods;

    StructType(std::string name, std::vector<Field> fields, bool is_packed)
        : name(std::move(name)), fields(std::move(fields)), is_packed(is_packed) {}

    std::string to_string() const override { return "struct " + name; }
    bool equals(const Type &other) const override {
        if (const auto *other_struct = dynamic_cast<const StructType *>(&other)) {
            return identity || other_struct->identity ? identity == other_struct->identity
                                                      : name == other_struct->name;
        }
        return false;
    }

    const Field *get_field(const std::string &field_name) const {
        for (const auto &field : fields) {
            if (field.name == field_name)
                return &field;
        }
        return nullptr;
    }
};

struct EnumType : public StructType {
    std::unordered_map<std::string, uint32_t> variants;
    explicit EnumType(std::string name)
        : StructType(std::move(name), {}, false) {}
    std::string to_string() const override { return "enum " + name; }
};

struct OpaqueCType final : StructType {
    explicit OpaqueCType(std::string name) : StructType(std::move(name), {}, false) {}
    std::string to_string() const override {
        return owner ? owner->module_name + "." + name : name;
    }
};

struct PointerType : public Type {
    std::shared_ptr<Type> pointee;
    bool nullable;
    bool read_only;
    PointerType(std::shared_ptr<Type> pointee, bool nullable, bool read_only)
        : pointee(std::move(pointee)), nullable(nullable), read_only(read_only) {}
    std::string to_string() const override {
        return std::string(nullable ? "*" : "&") + (read_only ? "const " : "") +
               pointee->to_string();
    }
    bool equals(const Type &other) const override {
        const auto *pointer = dynamic_cast<const PointerType *>(&other);
        return pointer && nullable == pointer->nullable && read_only == pointer->read_only &&
               pointee->equals(*pointer->pointee);
    }
};

struct ArrayType : public Type {
    std::shared_ptr<Type> element;
    size_t length;
    PackedBitOrder bit_order;
    ArrayType(std::shared_ptr<Type> element, size_t length,
              PackedBitOrder order = PackedBitOrder::None)
        : element(std::move(element)), length(length), bit_order(order) {}
    std::string to_string() const override {
        const std::string prefix = bit_order == PackedBitOrder::None       ? ""
                                   : bit_order == PackedBitOrder::MsbFirst ? "packed(msb_first) "
                                                                           : "packed(lsb_first) ";
        return prefix + "[" + element->to_string() + "; " + std::to_string(length) + "]";
    }
    bool equals(const Type &other) const override {
        const auto *array = dynamic_cast<const ArrayType *>(&other);
        return array && length == array->length && bit_order == array->bit_order &&
               element->equals(*array->element);
    }
};

struct SliceType : public Type {
    std::shared_ptr<Type> element;
    bool read_only;
    PackedBitOrder bit_order;
    SliceType(std::shared_ptr<Type> element, bool read_only,
              PackedBitOrder order = PackedBitOrder::None)
        : element(std::move(element)), read_only(read_only), bit_order(order) {}
    std::string to_string() const override {
        const std::string prefix = bit_order == PackedBitOrder::None       ? ""
                                   : bit_order == PackedBitOrder::MsbFirst ? "packed(msb_first) "
                                                                           : "packed(lsb_first) ";
        return prefix + "[" + std::string(read_only ? "const " : "") + element->to_string() + "]";
    }
    bool equals(const Type &other) const override {
        const auto *slice = dynamic_cast<const SliceType *>(&other);
        return slice && read_only == slice->read_only && bit_order == slice->bit_order &&
               element->equals(*slice->element);
    }
};

struct ThreadHandleType : public Type {
    std::shared_ptr<Type> payload;
    bool deferred;
    explicit ThreadHandleType(std::shared_ptr<Type> payload, bool deferred = false)
        : payload(std::move(payload)), deferred(deferred) {}
    std::string to_string() const override {
        return (deferred ? "task.Deferred<" : "threads.Thread<") + payload->to_string() + ">";
    }
    bool equals(const Type &other) const override {
        auto *thread = dynamic_cast<const ThreadHandleType *>(&other);
        return thread && deferred == thread->deferred && payload->equals(*thread->payload);
    }
};

struct ErrorType : public Type {
    std::string to_string() const override { return "error"; }
    bool equals(const Type &other) const override {
        return dynamic_cast<const ErrorType *>(&other) != nullptr;
    }
};

struct ResultType : public Type {
    std::shared_ptr<Type> value;
    explicit ResultType(std::shared_ptr<Type> value) : value(std::move(value)) {}
    std::string to_string() const override { return "result<" + value->to_string() + ">"; }
    bool equals(const Type &other) const override {
        auto *result = dynamic_cast<const ResultType *>(&other);
        return result && value->equals(*result->value);
    }
};

struct DeferredType : public Type {
    std::shared_ptr<Type> value_type;

    explicit DeferredType(std::shared_ptr<Type> value_type) : value_type(std::move(value_type)) {}

    std::string to_string() const override { return "Deferred<" + value_type->to_string() + ">"; }

    bool equals(const Type &other) const override {
        if (const auto *other_defer = dynamic_cast<const DeferredType *>(&other)) {
            return value_type->equals(*other_defer->value_type);
        }
        return false;
    }
};

struct Symbol {
    SymbolId id = invalid_symbol;
    std::string name;
    std::shared_ptr<Type> type;
    bool is_mutable = false;
    SymbolKind kind = SymbolKind::Variable;
    unsigned loop_depth = 0;
};

class Scope {
  public:
    std::unordered_map<std::string, Symbol> symbols;
    std::unordered_map<std::string, std::shared_ptr<Type>> types; // Registry for user-defined types
    std::unordered_map<std::string, std::vector<const StructDefinition *>> generic_structs;
    std::unordered_map<std::string, const FunctionDefinition *> generic_functions;
    std::shared_ptr<Scope> parent;

    explicit Scope(std::shared_ptr<Scope> parent = nullptr) : parent(std::move(parent)) {}

    void define(const std::string &name, Symbol symbol);
    Symbol *resolve(const std::string &name);

    void define_type(const std::string &name, std::shared_ptr<Type> type);
    std::shared_ptr<Type> resolve_type(const std::string &name);
    const StructDefinition *resolve_generic_struct(const std::string &name,
                                                   size_t arity = 0);
    const FunctionDefinition *resolve_generic_function(const std::string &name);
};

class Sema {
  public:
    explicit Sema(std::shared_ptr<Diagnostics> diagnostics = std::make_shared<Diagnostics>());
    ~Sema();
    std::shared_ptr<Diagnostics> diagnostics() const { return diagnostics_; }

    // Main entry point
    bool check_program(const std::vector<std::unique_ptr<Statement>> &program);
    // Takes exclusive ownership. Only successful core checking can construct this result.
    std::unique_ptr<CheckedProgram>
    check_for_codegen(std::vector<std::unique_ptr<Statement>> program, TargetInfo target = {},
                      CompilationMode mode = CompilationMode::Module);

    // Visit methods
    void check_statement(const Statement *stmt);
    std::shared_ptr<Type> check_expression(const Expression *expr,
                                           std::optional<CoreType> expected = std::nullopt,
                                           bool statement_context = false);

  private:
    std::optional<SemanticData> recording;
    using ModuleImports = std::unordered_map<std::string, const SourceModule *>;
    ModuleImports imports;
    std::unordered_map<const SourceModule *, ModuleImports> module_imports;
    std::unordered_map<const SourceModule *, std::shared_ptr<Scope>> module_scopes;
    const SourceModule *current_module = nullptr;
    std::shared_ptr<Type> check_standard_primitive(const CallExpression *call, StandardPrimitive kind);
    bool prepare_modules(const std::vector<std::unique_ptr<Statement>> &program);
    void select_module(const SourceModule *module);
    void collect_declarations(const std::vector<std::unique_ptr<Statement>> &program);
    std::unordered_map<const FunctionDefinition *, std::vector<const CallExpression *>> worker_calls;
    std::unordered_map<const FunctionDefinition *, std::vector<SymbolId>> worker_locals;
    std::unordered_map<const FunctionDefinition *, const Node *> worker_pointer_offsets;
    bool worker_value(const ValueType &type) const;
    void validate_spawnable_functions();
    std::optional<size_t> fixed_array_length(std::string_view digits);
    std::shared_ptr<ThreadHandleType> worker_slot(const IndexExpression *index);
    std::shared_ptr<Type> worker_binding_type(const VariableDeclaration *decl);
    std::shared_ptr<Type> check_worker_launch(const SpawnExpression *spawn);
    std::unordered_set<const Expression *> worker_owner_uses;
    void check_bodies(const std::vector<std::unique_ptr<Statement>> &program);
    Symbol *module_member(const MemberAccessExpression *member, bool &handled, bool diagnose);

    const CallExpression *scheduling = nullptr;
    std::shared_ptr<Type> standard_record(std::string_view module, std::string_view name);
    std::shared_ptr<Type> check_schedule(const CallExpression *call);
    std::shared_ptr<Type> check_await_read(const AwaitExpression *expression);
    bool executor_ref(const std::shared_ptr<Type> &type);
    bool resolving_callee = false;
    bool checking_constant = false;
    std::optional<CoreType> expected_type;
    std::shared_ptr<Type> current_return_type;
    const FunctionDefinition *current_function = nullptr;
    std::optional<CoreType> numeric_anchor(const Expression *expression);
    std::shared_ptr<Type> check_numeric_literal(const Expression *expression);
    std::shared_ptr<Type> check_integer_conversion(const CallExpression *call, bool &handled);
    std::pair<std::shared_ptr<Type>, std::shared_ptr<Type>>
    check_binary_operands(const InfixExpression *expression);
    enum class Initialization { Uninitialized, Initialized, MaybeInitialized };
    using InitializationState = std::unordered_map<SymbolId, Initialization>;
    InitializationState initialization;
    enum class ResultProof { Unknown, Success, Error };
    std::unordered_map<SymbolId, ResultProof> result_proof;
    std::unordered_map<SymbolId, bool> result_handled;
    struct LoopFlow {
        InitializationState initialization;
        std::unordered_map<SymbolId, ResultProof> proof;
        std::unordered_map<SymbolId, bool> handled;
    };
    struct LoopContext {
        const Statement *statement;
        std::shared_ptr<Scope> enclosing_scope;
        std::vector<LoopFlow> continues;
        std::vector<LoopFlow> breaks;
    };
    std::vector<LoopContext> loops;
    void check_continue(const ContinueStatement *statement);
    void check_break(const BreakStatement *statement);
    void merge_loop_flows(const InitializationState &before, const std::vector<LoopFlow> &edges);
    void check_live_results_handled();
    std::optional<std::pair<SymbolId, ResultProof>> result_condition(const Expression *condition);
    void merge_result_flow(const std::unordered_map<SymbolId, ResultProof> &left,
                           const std::unordered_map<SymbolId, bool> &left_handled,
                           bool left_reaches,
                           const std::unordered_map<SymbolId, ResultProof> &right,
                           const std::unordered_map<SymbolId, bool> &right_handled,
                           bool right_reaches);
    bool falls_through = true;
    unsigned loop_depth = 0;
    void check_conditional(const Expression *condition, const BlockStatement *body,
                           const Statement *alternative, std::string_view construct);
    void check_for(const ForStatement *statement);
    std::shared_ptr<Type> check_selection(const Node *node, const Expression *subject,
                                          const std::vector<const CasePattern *> &patterns,
                                          bool matching);
    void check_switch(const SwitchStatement *statement);
    std::shared_ptr<Type> check_match(const MatchExpression *expression,
                                      std::shared_ptr<Type> expected);
    void check_constant(const VariableDeclaration *declaration);
    std::shared_ptr<Type> check_constant_expression(const Expression *expression);
    std::optional<ConstantValue> evaluate_constant(const Expression *expression);
    void merge_initialization(const InitializationState &before, const InitializationState &left,
                              bool left_reaches, const InitializationState &right,
                              bool right_reaches);
    std::unordered_map<const FunctionDefinition *, std::shared_ptr<FunctionType>>
        collected_functions;
    std::unordered_map<const FunctionDefinition *, const SourceModule *> generic_function_owners;
    struct GenericFunctionSpecialization {
        const FunctionDefinition *definition;
        std::vector<ValueType> arguments;
        std::vector<std::shared_ptr<Type>> resolved_arguments;
        const FunctionDefinition *instance;
        std::shared_ptr<FunctionType> signature;
    };
    std::vector<GenericFunctionSpecialization> generic_function_specializations;
    std::shared_ptr<FunctionType>
    specialize_function(const FunctionDefinition *definition,
                        const std::vector<std::shared_ptr<Type>> &arguments,
                        SymbolId &symbol);
    std::shared_ptr<Type> check_generic_function_call(const CallExpression *call, bool &handled);
    std::shared_ptr<FunctionType> collect_function(const FunctionDefinition *function);
    static std::vector<std::string> split_type_arguments(std::string_view text);
    std::optional<ValueType> value_type(const std::shared_ptr<Type> &type) const;
    std::vector<std::shared_ptr<StructType>> collected_struct_types;
    std::unordered_map<const StructDefinition *, const SourceModule *> generic_struct_owners;
    struct GenericSpecialization {
        const StructDefinition *definition;
        std::vector<ValueType> arguments;
        std::shared_ptr<StructType> type;
        std::vector<std::shared_ptr<Type>> resolved_arguments;
        std::vector<const FunctionDefinition *> method_instances;
    };
    std::vector<GenericSpecialization> generic_specializations;
    struct GenericMethodSpecialization {
        const FunctionDefinition *definition;
        std::shared_ptr<StructType> receiver;
        std::vector<ValueType> arguments;
        std::vector<std::shared_ptr<Type>> resolved_arguments;
        const FunctionDefinition *instance;
        std::shared_ptr<FunctionType> signature;
    };
    std::vector<GenericMethodSpecialization> generic_method_specializations;
    size_t generic_specialization_depth = 0;
    std::shared_ptr<StructType>
    specialize_struct(const StructDefinition *definition,
                      const std::vector<std::shared_ptr<Type>> &arguments);
    void collect_structs(const std::vector<std::unique_ptr<Statement>> &program);
    void collect_enums(const std::vector<std::unique_ptr<Statement>> &program);
    std::shared_ptr<Type> check_enum_variant(const MemberAccessExpression *member,
                                             bool &handled);
    void collect_methods(const std::vector<std::unique_ptr<Statement>> &program);
    void collect_method(const std::shared_ptr<StructType> &structure,
                        const FunctionDefinition *method);
    bool validate_method_signature(const std::shared_ptr<StructType> &structure,
                                   const FunctionDefinition *method,
                                   const std::shared_ptr<FunctionType> &signature);
    void bind_enclosing_type_params(const std::shared_ptr<StructType> &structure);
    std::shared_ptr<FunctionType>
    specialize_method(const std::shared_ptr<StructType> &structure,
                      const FunctionDefinition *definition,
                      const std::vector<std::shared_ptr<Type>> &arguments, SymbolId &symbol);
    std::unordered_map<const FunctionDefinition *, bool> arena_methods;
    std::unordered_set<const FunctionDefinition *> arena_many_methods;
    std::unordered_set<const FunctionDefinition *> arena_reserved_methods;
    void register_arena_method(const std::shared_ptr<StructType> &structure,
                               const FunctionDefinition *method,
                               const std::shared_ptr<FunctionType> &signature);
    std::shared_ptr<Type> check_arena_primitive(const CallExpression *call, ArenaPrimitive kind);
    std::shared_ptr<Type> check_memory_primitive(const CallExpression *call, MemoryPrimitive kind);
    std::shared_ptr<Type> check_memory_intrinsic(const CallExpression *call,
                                                 const std::string &name,
                                                 const std::vector<std::string> &types);
    std::shared_ptr<Type> arena_value_type_hint(const Expression *value);
    void check_methods(const StructDefinition *definition);
    std::shared_ptr<StructType> method_type_receiver(const Expression *expression);
    const FunctionDefinition *method_target(const MemberAccessExpression *member);
    std::shared_ptr<Type> check_method_call(const CallExpression *call, bool &handled);
    void validate_struct_cycles();
    std::shared_ptr<Type> expression_type_hint(const Expression *expression);
    std::shared_ptr<Type> check_struct_literal(const StructLiteral *literal);
    std::shared_ptr<Type> check_field(const MemberAccessExpression *member);
    struct Place {
        std::shared_ptr<Type> type;
        bool writable = false;
        bool addressable = false;
    };
    std::shared_ptr<PointerType> expected_pointer;
    std::shared_ptr<ArrayType> expected_array;
    Place check_place(const Expression *expression, bool take_address = false);
    void require_indexed_storage(const Expression *expression);
    std::shared_ptr<Type> check_pointer_unary(const PrefixExpression *expression);
    std::shared_ptr<Type> check_indirect_assignment(const AssignmentExpression *assignment);
    std::shared_ptr<Type> check_typed_expression(const Expression *expression,
                                                 const std::shared_ptr<Type> &expected);
    std::shared_ptr<Type> check_pointer_comparison(const InfixExpression *expression);
    std::shared_ptr<Type> check_pointer_offset(const InfixExpression *expression);
    bool pointer_conversion(const PointerType &source, const PointerType &target) const;
    std::shared_ptr<Type> check_expression_impl(const Expression *expr);
    std::shared_ptr<Type> resolve_annotation(const Identifier *annotation, bool allow_void = false);
    bool define_symbol(const Identifier *name, Symbol symbol, SymbolKind kind);
    std::shared_ptr<Scope> current_scope;
    std::shared_ptr<Diagnostics> diagnostics_;
    SourceSpan current_span;

    void enter_scope();
    void leave_scope();

    // Helpers
    std::shared_ptr<Type> resolve_type_from_string(const std::string &name,
                                                   bool nullable_pointee = false);
    std::shared_ptr<Type> get_builtin_type(const std::string &name);
    void log_error(const std::string &msg);

    // Builtin types cache
    std::unordered_map<std::string, std::shared_ptr<Type>> builtin_types;

    // Error handling
    bool has_errors = false;
    std::vector<std::string> errors;

  public:
    bool has_error() const { return has_errors || diagnostics_->has_errors(); }
    const std::vector<std::string> &get_errors() const { return errors; }
};

#endif // GLOINC_SEMA_H
