#include "sema.h"

Sema::~Sema() {
    // Self-referential pointer fields form legitimate semantic type cycles.
    // CheckedProgram owns flat value identities, so these temporary graphs can be released.
    for (auto &structure : collected_struct_types)
        structure->fields.clear();
}

bool Sema::pointer_conversion(const PointerType &source, const PointerType &target) const {
    // Only the outermost capability can weaken. Covariance under another pointer
    // would let a writable alias replace a read-only or non-null pointer value.
    return source.pointee->equals(*target.pointee) && (!source.nullable || target.nullable) &&
           (!source.read_only || target.read_only);
}

std::shared_ptr<Type> Sema::check_typed_expression(const Expression *expression,
                                                   const std::shared_ptr<Type> &expected) {
    auto previous = expected_pointer;
    auto previous_array = expected_array;
    expected_pointer = std::dynamic_pointer_cast<PointerType>(expected);
    expected_array = std::dynamic_pointer_cast<ArrayType>(expected);
    auto matching = dynamic_cast<const MatchExpression *>(expression);
    auto actual =
        matching && !checking_constant
            ? check_match(matching, expected)
            : check_expression(expression,
                               expected ? resolve_core_type(expected->to_string()) : std::nullopt);
    if (matching && recording && actual) {
        // Invalid arms can retain a function type after reporting a diagnostic.
        // Only supported values may enter the checked source-type table.
        if (auto type = value_type(actual))
            recording->types[expression] = *type;
    }
    auto pointer = std::dynamic_pointer_cast<PointerType>(actual);
    if (recording && pointer && expected_pointer &&
        pointer_conversion(*pointer, *expected_pointer)) {
        actual = expected_pointer;
        recording->types[expression] = *value_type(actual);
    }
    auto slice = std::dynamic_pointer_cast<SliceType>(actual);
    auto expected_slice = std::dynamic_pointer_cast<SliceType>(expected);
    if (recording && slice && expected_slice && slice->bit_order == expected_slice->bit_order &&
        slice->element->equals(*expected_slice->element) &&
        (!slice->read_only || expected_slice->read_only)) {
        actual = expected_slice;
        recording->types[expression] = *value_type(actual);
    }
    expected_pointer = previous;
    expected_array = previous_array;
    return actual;
}

void Sema::require_indexed_storage(const Expression *expression) {
    if (!recording)
        return;
    // The expression is already checked. Plan storage without rechecking its
    // effects or treating a read as a source-level borrow. Immutable bindings
    // need one slot at initialization, not a fresh aggregate copy at every read.
    if (const auto *identifier = dynamic_cast<const Identifier *>(expression)) {
        auto binding = recording->bindings.find(identifier);
        if (binding == recording->bindings.end())
            return;
        const auto &symbol = recording->symbols.at(binding->second);
        if (symbol.kind == SymbolKind::Variable || symbol.kind == SymbolKind::Parameter)
            recording->address_taken.insert(symbol.id);
    } else if (const auto *index = dynamic_cast<const IndexExpression *>(expression)) {
        // Slice elements already have storage in their borrowed buffer.
        if (recording->types.at(index->left.get()).is_array())
            require_indexed_storage(index->left.get());
    } else if (const auto *member = dynamic_cast<const MemberAccessExpression *>(expression)) {
        // Only ordinary by-value struct fields extend the path to a binding.
        // Pointer members already have storage; result payloads and constants
        // remain values, and returned temporaries retain expression-local stores.
        if (recording->field_indices.contains(member) &&
            !recording->indirect_members.contains(member))
            require_indexed_storage(member->left.get());
    }
}

Sema::Place Sema::check_place(const Expression *expression, bool take_address) {
    auto type = check_expression(expression);
    if (!type || dynamic_cast<FunctionType *>(type.get()))
        return {};
    if (const auto *identifier = dynamic_cast<const Identifier *>(expression)) {
        auto *symbol = current_scope->resolve(identifier->value);
        if (!symbol ||
            (symbol->kind != SymbolKind::Variable && symbol->kind != SymbolKind::Parameter)) {
            log_error("Address requires runtime storage, not a function or constant");
            return {};
        }
        if (take_address && dynamic_cast<ResultType *>(type.get())) {
            log_error("Result bindings cannot be aliased through a pointer");
            return {};
        }
        if (take_address)
            recording->address_taken.insert(symbol->id);
        return {type, symbol->is_mutable, true};
    }
    if (const auto *prefix = dynamic_cast<const PrefixExpression *>(expression);
        prefix && prefix->op == "*") {
        const auto pointer = recording->types.at(prefix->right.get());
        return {type, !pointer.pointers.front().read_only, true};
    }
    if (const auto *index = dynamic_cast<const IndexExpression *>(expression)) {
        const auto &container = recording->types.at(index->left.get());
        if (take_address && !std::dynamic_pointer_cast<StructType>(type) &&
            (container.array_order != PackedBitOrder::None ||
             container.slice_order != PackedBitOrder::None)) {
            log_error("Cannot take an ordinary reference to a packed scalar element");
            return {};
        }
        if (auto slice = std::dynamic_pointer_cast<SliceType>(
                check_expression(index->left.get())))
            return {type, !slice->read_only, true};
        auto base = check_place(index->left.get(), take_address);
        return {type, base.writable, base.addressable};
    }
    if (const auto *member = dynamic_cast<const MemberAccessExpression *>(expression)) {
        if (auto result = recording->types.find(member->left.get());
            result != recording->types.end() &&
            (result->second.is_result() || result->second.is_error())) {
            log_error("Result and error members are read-only");
            return {};
        }
        if (auto *name = dynamic_cast<const Identifier *>(member->member.get());
            name && name->value == "len" &&
            std::dynamic_pointer_cast<SliceType>(check_expression(member->left.get()))) {
            log_error("Slice length is read-only");
            return {};
        }
        if (recording->module_constants.contains(member)) {
            log_error("Address or assignment requires runtime storage, not a constant");
            return {};
        }
        auto base_type = recording->types.at(member->left.get());
        Place base;
        if (recording->indirect_members.contains(member)) {
            base = {nullptr, !base_type.pointers.front().read_only, true};
            base_type = base_type.pointee();
        } else {
            base = check_place(member->left.get(), take_address);
        }
        const auto &field = recording->structures.at(*base_type.structure)
                                .fields.at(recording->field_indices.at(member));
        if (take_address &&
            recording->structures.at(*base_type.structure).bit_order != PackedBitOrder::None &&
            !field.type.structure && !field.type.is_array()) {
            log_error("Cannot take an ordinary reference to a packed scalar field");
            return {};
        }
        return {type, base.writable && field.is_mutable, base.addressable};
    }
    log_error(
        "Address or assignment target must be a variable, field, or dereference, not a temporary");
    return {};
}

std::shared_ptr<Type> Sema::check_pointer_unary(const PrefixExpression *expression) {
    if (expression->op == "&") {
        auto place = check_place(expression->right.get(), true);
        if (!place.type || !place.addressable)
            return nullptr;
        return std::make_shared<PointerType>(place.type, false, !place.writable);
    }
    auto type = check_expression(expression->right.get());
    const auto pointer = std::dynamic_pointer_cast<PointerType>(type);
    if (!pointer) {
        if (type)
            log_error("Dereference requires a pointer or reference");
        return nullptr;
    }
    if (dynamic_cast<OpaqueCType *>(pointer->pointee.get())) {
        log_error("Cannot dereference an opaque C handle");
        return nullptr;
    }
    return pointer->pointee;
}

std::shared_ptr<Type> Sema::check_indirect_assignment(const AssignmentExpression *assignment) {
    auto place = check_place(assignment->left.get());
    if (!place.type || !place.addressable)
        return nullptr;
    if (!place.writable)
        log_error("Cannot write through immutable storage or a read-only pointer; field assignment "
                  "requires a mutable local or writable pointer");
    auto right = check_typed_expression(assignment->right.get(), place.type);
    if (right && !right->equals(*place.type))
        log_error("Type mismatch in indirect assignment");
    return place.type;
}

std::shared_ptr<Type> Sema::check_pointer_comparison(const InfixExpression *expression) {
    if (expression->op != "==" && expression->op != "!=") {
        log_error("Pointers support ==, !=, and nullable pointer + i64; other pointer "
                  "operators are unsupported");
        return nullptr;
    }
    auto left_hint =
        std::dynamic_pointer_cast<PointerType>(expression_type_hint(expression->left.get()));
    auto right_hint =
        std::dynamic_pointer_cast<PointerType>(expression_type_hint(expression->right.get()));
    auto hint = left_hint ? left_hint : right_hint;
    if (!hint) {
        log_error("Pointer comparison requires a typed pointer operand");
        return nullptr;
    }
    // Comparing identity does not require write capability or a non-null guarantee.
    auto common = std::make_shared<PointerType>(hint->pointee, true, true);
    auto left = check_typed_expression(expression->left.get(), common);
    auto right = check_typed_expression(expression->right.get(), common);
    if (!left || !right)
        return nullptr;
    if (!left->equals(*common) || !right->equals(*common)) {
        log_error("Pointer comparison requires identical pointee types");
        return nullptr;
    }
    return get_builtin_type("bool");
}

std::shared_ptr<Type> Sema::check_pointer_offset(const InfixExpression *expression) {
    auto left = check_expression(expression->left.get());
    if (current_function && recording && !recording->spawnable_functions.empty())
        worker_pointer_offsets.try_emplace(current_function, expression);
    auto pointer = std::dynamic_pointer_cast<PointerType>(left);
    if (!pointer || !pointer->nullable || std::dynamic_pointer_cast<FunctionType>(pointer->pointee) ||
        pointer->pointee->to_string() == "void") {
        log_error("Pointer offset requires a nullable data pointer (*T) on the left");
        return nullptr;
    }
    if (dynamic_cast<OpaqueCType *>(pointer->pointee.get())) {
        log_error("Cannot offset an opaque C handle");
        return nullptr;
    }
    auto right = check_expression(expression->right.get(), CoreType::I64);
    if (!right || !right->equals(*get_builtin_type("i64"))) {
        log_error("Pointer offset requires an i64 element count on the right");
        return nullptr;
    }
    return left;
}
