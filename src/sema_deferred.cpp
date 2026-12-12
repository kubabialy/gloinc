#include "sema.h"

std::shared_ptr<Type> Sema::standard_record(std::string_view module, std::string_view name) {
    for (const auto *unit : recording->modules)
        if (unit->standard_name == module)
            return module_scopes.at(unit)->resolve_type(std::string(name));
    return nullptr;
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

std::shared_ptr<Type> Sema::check_await_read(const AwaitExpression *expression) {
    if (!current_function || !current_function->is_deferred) {
        log_error("await requires a deferred function");
        return nullptr;
    }
    auto *call = dynamic_cast<const CallExpression *>(expression->expr.get());
    auto *member =
        call ? dynamic_cast<const MemberAccessExpression *>(call->function.get()) : nullptr;
    auto *name = member ? dynamic_cast<const Identifier *>(member->member.get()) : nullptr;
    auto *base = member ? dynamic_cast<const Identifier *>(member->left.get()) : nullptr;
    if (!name || name->value != "read" || !base || current_scope->resolve(base->value) ||
        !imports.contains(base->value) || imports.at(base->value)->standard_name != "net" ||
        call->arguments.size() != 2) {
        log_error("await expects net.read(connection, deadline)");
        return nullptr;
    }
    auto key = standard_record("net", "ConnectionKey");
    auto deadline = standard_record("time", "Deadline");
    auto chunk = standard_record("net", "ReadChunk");
    auto a = check_expression(call->arguments[0].get());
    auto b = check_expression(call->arguments[1].get());
    if (!a || !b || !key || !deadline || !chunk || !a->equals(*key) || !b->equals(*deadline)) {
        log_error("await net.read expects net.ConnectionKey and time.Deadline");
        return nullptr;
    }
    recording->read_awaits.insert(expression);
    return std::make_shared<ResultType>(chunk);
}
