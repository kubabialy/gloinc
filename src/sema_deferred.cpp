#include "sema.h"

std::shared_ptr<Type> Sema::standard_record(std::string_view module, std::string_view name) {
    for (const auto *unit : recording->modules)
        if (unit->standard_name == module)
            return module_scopes.at(unit)->resolve_type(std::string(name));
    return nullptr;
}

void Sema::check_task_defer(const DeferStatement *statement, const CallExpression *call) {
    if (recording->method_receivers.contains(call)) {
        log_error("defer in a deferred function cannot capture a borrowed receiver");
        return;
    }
    const auto *name = dynamic_cast<const Identifier *>(call->function.get());
    if (auto *member = dynamic_cast<const MemberAccessExpression *>(call->function.get()))
        name = dynamic_cast<const Identifier *>(member->member.get());
    auto target = recording->bindings.find(name);
    if (target == recording->bindings.end() ||
        recording->symbols.at(target->second).kind != SymbolKind::Function ||
        recording->deferred_functions.contains(target->second) ||
        recording->spawnable_functions.contains(target->second)) {
        log_error("task defer requires a direct synchronous function call");
        return;
    }
    for (const auto &argument : call->arguments) {
        // A literal refers only to the module's immutable static bytes.
        if (dynamic_cast<const StringLiteral *>(argument.get()))
            continue;
        const auto &type = recording->types.at(argument.get());
        if (!worker_value(type) || type.is_error() || type.is_result()) {
            log_error("task defer capture can carry borrowed storage");
            return;
        }
    }
    recording->task_defers.emplace(statement, target->second);
}

bool Sema::executor_ref(const std::shared_ptr<Type> &type) {
    auto *ref = dynamic_cast<PointerType *>(type.get());
    auto executor = standard_record("task", "Executor");
    return ref && !ref->nullable && ref->read_only && executor && ref->pointee->equals(*executor);
}

std::shared_ptr<Type> Sema::check_schedule(const CallExpression *call) {
    if (!current_function || current_function->is_deferred || current_function->is_spawnable) {
        log_error("schedule requires a synchronous driver");
        return nullptr;
    }
    auto *body = call->arguments.size() == 2
                     ? dynamic_cast<const CallExpression *>(call->arguments[1].get())
                     : nullptr;
    if (!body) {
        log_error("schedule expects an executor and a direct deferred function call");
        return nullptr;
    }
    if (!dynamic_cast<const Identifier *>(call->arguments[0].get()) ||
        !executor_ref(check_expression(call->arguments[0].get()))) {
        log_error("schedule requires a named &const task.Executor");
        return nullptr;
    }

    const auto *previous = scheduling;
    scheduling = body;
    auto returned = check_expression(body, std::nullopt, true);
    scheduling = previous;
    if (!returned)
        return nullptr;
    auto *name = dynamic_cast<const Identifier *>(body->function.get());
    if (auto *member = dynamic_cast<const MemberAccessExpression *>(body->function.get()))
        name = dynamic_cast<const Identifier *>(member->member.get());
    auto target = recording->bindings.find(name);
    if (target == recording->bindings.end() ||
        !recording->deferred_functions.contains(target->second)) {
        log_error("schedule requires a direct deferred function call");
        return nullptr;
    }
    recording->schedules.emplace(call, target->second);
    auto result = std::dynamic_pointer_cast<ResultType>(returned);
    return std::make_shared<ResultType>(
        std::make_shared<ThreadHandleType>(result ? result->value : returned, true));
}

std::shared_ptr<Type> Sema::check_suspend_io(const SuspendExpression *expression) {
    if (!current_function || !current_function->is_deferred) {
        log_error("suspend requires a deferred function");
        return nullptr;
    }
    auto *call = dynamic_cast<const CallExpression *>(expression->expr.get());
    auto *member =
        call ? dynamic_cast<const MemberAccessExpression *>(call->function.get()) : nullptr;
    auto *name = member ? dynamic_cast<const Identifier *>(member->member.get()) : nullptr;
    auto *base = member ? dynamic_cast<const Identifier *>(member->left.get()) : nullptr;
    const bool writing = name && name->value == "write";
    const bool into = name && name->value == "read" && call->arguments.size() == 3;
    if (!name || (!writing && name->value != "read") || !base ||
        current_scope->resolve(base->value) || !imports.contains(base->value) ||
        imports.at(base->value)->standard_name != "net" ||
        call->arguments.size() != (writing || into ? 3u : 2u)) {
        log_error("suspend expects net.read(connection, deadline), net.read(connection, buffer, "
                  "deadline) or net.write(connection, bytes, deadline)");
        return nullptr;
    }
    auto key = standard_record("net", "ConnectionKey");
    auto deadline = standard_record("time", "Deadline");
    auto payload = standard_record("net", writing ? "WriteOutcome"
                                          : into  ? "ReadOutcome"
                                                  : "ReadChunk");
    auto connection = check_expression(call->arguments[0].get());
    if (writing || into) {
        auto expected = std::make_shared<SliceType>(get_builtin_type("u8"), writing);
        auto bytes = check_typed_expression(call->arguments[1].get(), expected);
        if (!bytes || !bytes->equals(*expected)) {
            log_error(writing ? "suspend net.write expects a [const u8] byte slice"
                              : "suspend net.read expects a mutable [u8] destination");
            return nullptr;
        }
        auto *range = dynamic_cast<const SliceExpression *>(call->arguments[1].get());
        if (into && (!range || !dynamic_cast<const Identifier *>(range->left.get()) ||
                     !recording->types.at(range->left.get()).is_array())) {
            log_error("suspend net.read requires a slice of a private local byte array");
            return nullptr;
        }
    }
    auto until = check_expression(call->arguments.back().get());
    if (!connection || !until || !key || !deadline || !payload || !connection->equals(*key) ||
        !until->equals(*deadline)) {
        log_error(writing
                      ? "suspend net.write expects net.ConnectionKey, [const u8] and time.Deadline"
                  : into ? "suspend net.read expects net.ConnectionKey, [u8] and time.Deadline"
                         : "suspend net.read expects net.ConnectionKey and time.Deadline");
        return nullptr;
    }
    recording->suspensions.emplace(expression, writing ? SuspensionKind::Write
                                               : into  ? SuspensionKind::ReadInto
                                                       : SuspensionKind::Read);
    return std::make_shared<ResultType>(payload);
}
