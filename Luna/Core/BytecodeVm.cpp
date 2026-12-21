// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Core/Bytecode.h"
#include "Core/Evaluator.h"
#include "Core/CompileError.h"
#include "Core/Record.h"

#include <algorithm>

namespace Luwu::Dsl
{

// One activation of the machine. Native code that calls back into Luna (macro transformers, syntax-case clauses,
// builtins like table-update!) starts a nested run; continuations can't be captured across one.
struct Evaluator::BytecodeRun
{
    using Frame = StackFrame;

    // The current stack segment, and the continuation below it (null at the bottom of the run)
    std::vector<Frame> frames;
    std::vector<Value> registers;
    const Continuation* link = nullptr;
    uint64_t id = 0;
    bool topLevel = false;
    Value entryWinders; // unwound to when an error leaves the run
    Value result;
    Value callee;
    std::vector<Value> arguments;
    BytecodeRun* previous = nullptr;
};

// Resumes a continuation of an outer run: thrown through the native code between the runs, and caught by the
// run it belongs to.
struct ContinuationJump
{
    uint64_t run;
    const Continuation* continuation;
    Value value;
};

static void markFrames(const std::vector<StackFrame>& frames, const std::vector<Value>& registers, std::vector<const GcCell*>& worklist)
{
    for (const Value& value : registers)
        if (const GcCell* cell = value.cell()) worklist.push_back(cell);
    for (const StackFrame& frame : frames)
    {
        worklist.push_back(frame.code);
        if (frame.env) worklist.push_back(frame.env);
        if (const GcCell* cell = frame.procedure.cell()) worklist.push_back(cell);
    }
}

void StackSegment::markChildren(std::vector<const GcCell*>& worklist) const
{
    markFrames(frames, registers, worklist);
}

void Continuation::markChildren(std::vector<const GcCell*>& worklist) const
{
    if (segment) worklist.push_back(segment);
    if (below) worklist.push_back(below);
    if (const GcCell* cell = winders.cell()) worklist.push_back(cell);
}

void Evaluator::markBytecode(std::vector<const GcCell*>& worklist) const
{
    auto mark = [&](const Value& value) { if (const GcCell* cell = value.cell()) worklist.push_back(cell); };
    for (const BytecodeRun* run = activeBytecode; run; run = run->previous)
    {
        mark(run->result);
        mark(run->callee);
        mark(run->entryWinders);
        if (run->link) worklist.push_back(run->link);
        for (const Value& argument : run->arguments) mark(argument);
        markFrames(run->frames, run->registers, worklist);
    }
}

// Runs the after thunks of the dynamic-wind entries above `to`, innermost first, when an error leaves the run that
// entered them. Each runs with the winders outside its own entry.
void Evaluator::unwindWinders(const Value& to, const SExpr& call)
{
    bool below = false;
    for (const Value* w = &winders; ; w = &w->pair->cdr)
    {
        if (valuesIdentical(*w, to)) { below = true; break; }
        if (!w->isPair()) break;
    }
    if (!below)
    {
        winders = to;
        return;
    }
    while (!valuesIdentical(winders, to))
    {
        Value entry = winders.pair->car;
        winders = winders.pair->cdr;
        Roots root(*this, {entry});
        apply(entry.pair->cdr, {}, call);
    }
}

Value locationValue(const SourceLocation& loc)
{
    return datumToSyntax(Value::nil(), Value::nil(), loc);
}

static Value checkedValue(const Value* value, const SExpr& expression)
{
    if (!value) throw CompileError(expression, "Unbound symbol '" + expression.text + "'");
    if (value->kind == ValueKind::Unassigned)
        throw CompileError(expression, "'" + expression.text + "' is used before its letrec value is computed");
    return *value;
}

static std::string closureName(const Closure& closure)
{
    return closure.name.empty() ? "an anonymous lambda" : closure.name;
}

static Value documentedValue(Value value, const SExpr& form)
{
    if ((value.kind == ValueKind::Closure || value.kind == ValueKind::Macro) && value.closure->name.empty())
    {
        Closure* named = gcAlloc<Closure>(*value.closure);
        named->name = form.elements[1].text;
        named->docs = form.docs;
        if (form.trailingDoc) named->docs.push_back(*form.trailingDoc);
        value.closure = named;
    }
    else if (form.hasDocs() && recordField(value, "docs"))
    {
        std::vector<Value> lines;
        for (const std::string& line : form.docs) lines.push_back(Value::string(line));
        if (form.trailingDoc) lines.push_back(Value::string(*form.trailingDoc));
        value = recordWith(value, "docs", Value::list(lines));
    }
    return value;
}

Value Evaluator::executeBytecode(const BytecodeFunction* code, EnvPtr env)
{
    return run(nullptr, env, nullptr, nullptr, nullptr, code);
}

Value Evaluator::run(const SExpr* expression, EnvPtr env, const Value* function, std::vector<Value>* args,
    const SExpr* call, const BytecodeFunction* prepared, bool topLevel)
{
    BytecodeRun run;
    run.id = ++runCount;
    run.topLevel = topLevel;
    run.entryWinders = winders;
    run.previous = activeBytecode;
    activeBytecode = &run;
    struct Restore
    {
        BytecodeRun*& current;
        BytecodeRun* previous;
        ~Restore() { current = previous; }
    } restore{activeBytecode, run.previous};

    bool applying = function != nullptr;
    bool tail = true;
    const SExpr* lastSource = call; // the instruction last run, which an error from the machine happened in
    size_t destination = 0; // the register of the calling frame that receives a non-tail call's result
    if (applying)
    {
        run.callee = *function;
        run.arguments = std::move(*args);
    }
    else
    {
        const BytecodeFunction* code = prepared ? prepared : compileBytecode(*expression, env == global);
        run.registers.resize(code->registerCount);
        run.frames.push_back({code, env, Value::nil()});
        if (!prepared && bytecodeDump) dumpBytecode(*bytecodeDump, *code);
    }

    auto newContinuation = [&](const StackSegment* segment, size_t frameCount, const Continuation* below, size_t resultOffset) {
        Continuation* k = gcAlloc<Continuation>();
        k->segment = segment;
        k->frameCount = frameCount;
        k->below = below;
        k->resultOffset = resultOffset;
        k->run = run.id;
        k->topLevel = run.topLevel;
        k->winders = winders;
        return k;
    };
    // Seals the current segment into a continuation that puts its value in `resultOffset` of the top frame
    auto seal = [&](size_t resultOffset) {
        StackSegment* segment = gcAlloc<StackSegment>();
        segment->frames = std::move(run.frames);
        segment->registers = std::move(run.registers);
        run.frames.clear();
        run.registers.clear();
        return newContinuation(segment, segment->frames.size(), run.link, resultOffset);
    };
    // The current segment is empty: the continuation below gets run.result. Copies its top frame back (the segment
    // stays intact for other resumptions); true when it's the bottom of the run, which returns run.result.
    auto underflow = [&]() {
        const Continuation* k = run.link;
        if (!k || k->frameCount == 0) return true;
        const StackSegment& segment = *k->segment;
        StackFrame frame = segment.frames[k->frameCount - 1];
        size_t end = k->frameCount < segment.frames.size() ? segment.frames[k->frameCount].base : segment.registers.size();
        run.registers.assign(segment.registers.begin() + frame.base, segment.registers.begin() + end);
        run.registers.resize(frame.code->registerCount);
        run.registers[k->resultOffset] = std::move(run.result);
        run.result = Value::nil();
        run.link = k->frameCount > 1 ? newContinuation(k->segment, k->frameCount - 1, k->below, frame.returnOffset) : k->below;
        frame.base = 0;
        run.frames.push_back(std::move(frame));
        return false;
    };
    // Returns run.result from the top frame; true when that leaves the run
    auto finish = [&]() {
        if (!run.frames.empty())
        {
            size_t resultOffset = run.frames.back().returnOffset;
            run.registers.resize(run.frames.back().base);
            run.frames.pop_back();
            if (!run.frames.empty())
            {
                StackFrame& caller = run.frames.back();
                run.registers.resize(caller.base + caller.code->registerCount);
                run.registers[caller.base + resultOffset] = std::move(run.result);
                run.result = Value::nil();
                return false;
            }
        }
        return underflow();
    };
    // Replaces the stack with continuation k and gives it value; true when that leaves the run
    auto resume = [&](const Continuation* k, Value value) {
        run.frames.clear();
        run.registers.clear();
        run.link = k;
        run.result = std::move(value);
        return underflow();
    };

    for (;;)
    {
        try
        {
        if (gcCount() > gcThreshold()) collectGarbage();
        maxDepth = std::max(maxDepth, run.frames.size());
        if (applying)
        {
            applying = false;
            const SExpr& source = *call;
            while (run.callee.kind == ValueKind::Builtin && run.callee.builtin->machineOp == MachineOp::Apply)
            {
                if (run.arguments.size() < 2) throw CompileError(source, "apply needs a procedure and a list: (apply f a ... list)");
                Value next = run.arguments[0];
                std::vector<Value> spread(run.arguments.begin() + 1, run.arguments.end() - 1);
                if (!listToVector(run.arguments.back(), spread))
                    throw CompileError(source, "apply's last argument must be a list, got " + describeKind(run.arguments.back()));
                run.callee = std::move(next);
                run.arguments = std::move(spread);
            }
            if (run.callee.kind == ValueKind::Builtin && run.callee.builtin->machineOp == MachineOp::CallCC)
            {
                if (run.arguments.size() != 1)
                    throw CompileError(source, "call/cc takes one procedure, got " + std::to_string(run.arguments.size()) + " argument(s)");
                // The continuation of this call: its own frame, or for a tail call the frame it replaces' caller
                const Continuation* k;
                if (!tail && !run.frames.empty())
                    k = seal(destination);
                else
                {
                    size_t resultOffset = 0;
                    if (!run.frames.empty())
                    {
                        resultOffset = run.frames.back().returnOffset;
                        run.registers.resize(run.frames.back().base);
                        run.frames.pop_back();
                    }
                    if (!run.frames.empty())
                        k = seal(resultOffset);
                    else if (run.link)
                        k = newContinuation(run.link->segment, run.link->frameCount, run.link->below, run.link->resultOffset);
                    else
                        k = newContinuation(nullptr, 0, nullptr, 0);
                }
                run.link = k;
                Value receiver = std::move(run.arguments[0]);
                Value continuation;
                continuation.kind = ValueKind::Continuation;
                continuation.continuation = k;
                run.callee = std::move(receiver);
                run.arguments = {std::move(continuation)};
                tail = true;
                applying = true;
                continue;
            }
            if (run.callee.kind == ValueKind::Continuation ||
                (run.callee.kind == ValueKind::Builtin && run.callee.builtin->machineOp == MachineOp::Continue))
            {
                bool raw = run.callee.kind == ValueKind::Builtin;
                if (raw && (run.arguments.size() != 2 || run.arguments[0].kind != ValueKind::Continuation))
                    throw CompileError(source, "%continue takes a continuation and a value");
                Value continuation = raw ? run.arguments[0] : run.callee;
                if (run.arguments.size() != (raw ? 2u : 1u))
                    throw CompileError(source, "A continuation takes one value, got " + std::to_string(run.arguments.size()));
                Value value = run.arguments.back();
                const Continuation* k = continuation.continuation;
                // Leaving and entering dynamic-wind extents runs Luna thunks, so %unwind-to does that and then resumes
                if (!raw && !valuesIdentical(winders, k->winders))
                {
                    const Value* unwind = global->lookup("%unwind-to");
                    if (!unwind) throw CompileError(source, "%unwind-to isn't defined");
                    run.callee = *unwind;
                    run.arguments = {std::move(continuation), std::move(value)};
                    applying = true;
                    continue;
                }
                BytecodeRun* target = nullptr;
                for (BytecodeRun* r = &run; r && !target; r = r->previous)
                    if (r->id == k->run) target = r;
                if (!target && k->topLevel)
                {
                    BytecodeRun* outermost = &run;
                    while (outermost->previous) outermost = outermost->previous;
                    if (outermost->topLevel) target = outermost;
                }
                if (!target)
                    throw CompileError(source, "This continuation can't be resumed: it was captured inside native code that has "
                        "returned since (a macro, a syntax-case clause, or a builtin that calls back into Luna)");
                run.callee = Value::nil();
                run.arguments.clear();
                if (target != &run) throw ContinuationJump{target->id, k, std::move(value)};
                if (resume(k, std::move(value))) return run.result;
                continue;
            }
            if (run.callee.kind == ValueKind::Closure)
            {
                const Closure& closure = *run.callee.closure;
                if (run.arguments.size() < closure.params.size() || (closure.restParam.empty() && run.arguments.size() > closure.params.size()))
                    throw CompileError(source, closureName(closure) + " takes " + (closure.restParam.empty() ? "" : "at least ") +
                        std::to_string(closure.params.size()) + " argument(s), got " + std::to_string(run.arguments.size()) +
                        " (defined at " + closure.loc.toString() + ")");
                const BytecodeFunction* code = closure.bytecode;
                if (!code) throw CompileError(source, "Procedure has no compiled bytecode");
                EnvPtr scope = gcAlloc<Env>(closure.env);
                scope->layout = code;
                scope->procedure = &closure;
                scope->slots.resize(code->localNames.size());
                scope->bound.resize(code->localNames.size());
                scope->captured.resize(code->localNames.size());
                for (size_t i = 0; i < closure.params.size(); ++i)
                {
                    scope->slots[i] = std::move(run.arguments[i]);
                    scope->bound[i] = true;
                }
                if (!closure.restParam.empty())
                {
                    uint32_t rest = code->localIndices.at(closure.restParam);
                    scope->slots[rest] = Value::list(std::vector<Value>(run.arguments.begin() + closure.params.size(), run.arguments.end()));
                    scope->bound[rest] = true;
                }
                if (tail && !run.frames.empty())
                {
                    StackFrame& frame = run.frames.back();
                    frame.code = code;
                    frame.env = scope;
                    frame.procedure = run.callee;
                    frame.pc = 0;
                    frame.callSite = &source;
                    run.registers.resize(frame.base);
                    run.registers.resize(frame.base + code->registerCount);
                }
                else
                {
                    // At the bottom of a segment the result goes to the continuation below, not returnOffset
                    size_t base = run.registers.size();
                    run.registers.resize(base + code->registerCount);
                    run.frames.push_back({code, scope, run.callee, base, 0, destination, &source});
                }
                run.callee = Value::nil();
                run.arguments.clear();
                continue;
            }
            if (run.callee.kind == ValueKind::Parameter)
            {
                if (run.arguments.size() > 1) throw CompileError(source, "A parameter takes zero or one argument");
                if (run.arguments.empty()) run.result = run.callee.parameter->value;
                else { run.callee.parameter->value = run.arguments[0]; run.result = Value::nil(); }
            }
            else if (run.callee.kind == ValueKind::Builtin)
            {
                const Builtin& builtin = *run.callee.builtin;
                int count = int(run.arguments.size());
                if (count < builtin.minArgs || (builtin.maxArgs >= 0 && count > builtin.maxArgs))
                {
                    std::string expected = builtin.minArgs == builtin.maxArgs ? std::to_string(builtin.minArgs) :
                        builtin.maxArgs < 0 ? "at least " + std::to_string(builtin.minArgs) :
                        std::to_string(builtin.minArgs) + " to " + std::to_string(builtin.maxArgs);
                    throw CompileError(source, builtin.name + " takes " + expected + " argument(s), got " + std::to_string(count));
                }
                if (builtin.machineOp == MachineOp::CallSite)
                {
                    // The procedure calling %call-site is the top frame: builtins don't make frames
                    const SExpr* site = run.frames.empty() ? nullptr : run.frames.back().callSite;
                    run.result = site ? locationValue(site->loc) : Value::boolean(false);
                }
                else
                    run.result = builtin.fn(run.arguments, source);
            }
            else if (run.callee.kind == ValueKind::Macro)
                throw CompileError(source, closureName(*run.callee.closure) + " is a macro, so it can't be called as a procedure (it's expanded where it's written)");
            else throw CompileError(source, toString(run.callee) + " (" + describeKind(run.callee) + ") isn't a procedure");

            run.callee = Value::nil();
            run.arguments.clear();
            if (tail || run.frames.empty()) { if (finish()) return run.result; }
            else
            {
                StackFrame& frame = run.frames.back();
                run.registers.resize(frame.base + frame.code->registerCount);
                run.registers[frame.base + destination] = std::move(run.result);
                run.result = Value::nil();
            }
            continue;
        }

        BytecodeRun::Frame& frame = run.frames.back();
        const BytecodeInstruction instruction = frame.code->instructions[frame.pc++];
        const SExpr& source = *instruction.source;
        lastSource = &source;
        Value* registers = run.registers.data() + frame.base;
        switch (instruction.op)
        {
        case BytecodeOp::Constant: registers[instruction.a] = frame.code->constants[instruction.b]; break;
        case BytecodeOp::Quote: registers[instruction.a] = datumFromSExpr(source.elements[1]); break;
        case BytecodeOp::LoadLocal: registers[instruction.a] = checkedValue(frame.env->local(instruction.b), source); break;
        case BytecodeOp::LoadUpvalue:
            registers[instruction.a] = checkedValue(frame.procedure.closure->upvalues[instruction.b]->get(), source); break;
        case BytecodeOp::LoadName:
        case BytecodeOp::LoadGlobal:
            registers[instruction.a] = checkedValue((instruction.op == BytecodeOp::LoadGlobal ? global : frame.env)->lookup(source.text), source);
            break;
        case BytecodeOp::StoreLocal:
        case BytecodeOp::StoreUpvalue:
        case BytecodeOp::SetName:
        case BytecodeOp::SetGlobal:
        {
            const SExpr& name = source.elements[1];
            Value* slot = instruction.op == BytecodeOp::StoreLocal ? frame.env->local(instruction.b) :
                instruction.op == BytecodeOp::StoreUpvalue ? frame.procedure.closure->upvalues[instruction.b]->get() :
                (instruction.op == BytecodeOp::SetGlobal ? global : frame.env)->find(name.text);
            if (!slot) throw CompileError(source, "set! of '" + name.text + "', which isn't bound (define it first)");
            *slot = registers[instruction.a];
            registers[instruction.a] = Value::nil();
            break;
        }
        case BytecodeOp::Define:
            frame.env->define(source.elements[1].text, documentedValue(registers[instruction.a], source));
            registers[instruction.a] = Value::nil();
            break;
        case BytecodeOp::Closure:
        {
            const BytecodeFunction* code = frame.code->children[instruction.b];
            Closure* closure = gcAlloc<Closure>();
            // Ordinary lexical captures live in cells, not retained Env chains.
            // Keep an external environment for eval and syntax-case fragments.
            closure->env = frame.procedure.kind == ValueKind::Closure && frame.env->layout ? frame.env->parent : frame.env;
            closure->loc = source.loc;
            closure->params = code->params;
            closure->restParam = code->restParam;
            closure->bytecode = code;
            for (const BytecodeFunction::Capture& capture : code->captures)
                closure->upvalues.push_back(capture.local ? frame.env->capture(capture.index) : frame.procedure.closure->upvalues[capture.index]);
            Value value;
            value.kind = ValueKind::Closure;
            value.closure = closure;
            registers[instruction.a] = std::move(value);
            break;
        }
        case BytecodeOp::JumpFalse:
            if (!registers[instruction.a].isTruthy()) frame.pc = instruction.b;
            registers[instruction.a] = Value::nil();
            break;
        case BytecodeOp::Jump: frame.pc = instruction.a; break;
        case BytecodeOp::Call:
        case BytecodeOp::TailCall:
        {
            run.callee = std::move(registers[instruction.b]);
            registers[instruction.b] = Value::nil();
            run.arguments.clear();
            for (uint32_t i = 0; i < instruction.c; ++i)
            {
                run.arguments.push_back(std::move(registers[instruction.b + 1 + i]));
                registers[instruction.b + 1 + i] = Value::nil();
            }
            call = &source;
            destination = instruction.a;
            tail = instruction.op == BytecodeOp::TailCall;
            // The compiler reserves each call window above every live outer
            // temporary. Reuse its space for the callee instead of retaining a
            // full register array in each suspended frame.
            run.registers.resize(frame.base + instruction.b);
            applying = true;
            break;
        }
        case BytecodeOp::Return:
            run.result = registers[instruction.a];
            if (finish()) return run.result;
            break;
        case BytecodeOp::Syntax:
        {
            PatternEnv combined;
            for (const PatternEnv& patterns : patternEnvStack)
                for (const auto& entry : patterns) combined[entry.first] = entry.second;
            registers[instruction.a] = transcribeTemplate(source.elements[1], combined, currentIntroScope, *this, source);
            break;
        }
        case BytecodeOp::SyntaxCase:
        {
            const BytecodeCasePlan& plan = frame.code->cases[instruction.b];
            Value& target = registers[instruction.a];
            if (!target.isSyntax()) target = datumToSyntax(Value::nil(), target, source.elements[1].loc);
            bool matched = false;
            for (const BytecodeCase& clause : plan.clauses)
            {
                PatternEnv patterns;
                if (!matchPattern(clause.clause->elements[0], target, plan.literals, patterns, 0, *this, source)) continue;
                patternEnvStack.push_back(std::move(patterns));
                struct RestorePatterns
                {
                    std::vector<PatternEnv>& stack;
                    ~RestorePatterns() { stack.pop_back(); }
                } restorePatterns{patternEnvStack};
                EnvPtr patternScope = gcAlloc<Env>(frame.env);
                for (const auto& entry : patternEnvStack.back())
                    if (entry.second.depth == 0) patternScope->define(entry.first, entry.second.leaf);
                if (clause.fender && !executeBytecode(clause.fender, patternScope).isTruthy()) continue;
                target = executeBytecode(clause.body, patternScope);
                matched = true;
                break;
            }
            if (!matched) throw CompileError(source, "syntax-case: no clause matched for " + toString(syntaxToDatum(target)));
            break;
        }
        case BytecodeOp::Invalid:
            throw CompileError(source, std::string(source.kind == SExprKind::List ? "()" : "[]") + " isn't an expression; nil is the empty list");
        }
        }
        catch (ContinuationJump& jump)
        {
            if (jump.run != run.id) throw;
            applying = false;
            run.callee = Value::nil();
            run.arguments.clear();
            if (resume(jump.continuation, std::move(jump.value))) return run.result;
        }
        catch (CompileError& error)
        {
            // An error from a builtin or the machine is raised to the Luna handlers, in the dynamic environment it
            // happened in, when there are any (otherwise raise would make it the same error again)
            const Value* handlers = global->lookup("%exception-handlers");
            const Value* raiseNative = global->lookup("%raise-native-error");
            if (!call) call = lastSource;
            if (!error.raised() && call && handlers && raiseNative && handlers->kind == ValueKind::Parameter &&
                !handlers->parameter->value.isNil())
            {
                // raise doesn't return, so it replaces the frame it happened in
                run.callee = *raiseNative;
                run.arguments = {Value::string(error.rawMessage()), locationValue(error.loc())};
                tail = true;
                applying = true;
                continue;
            }
            // An error leaves this run: run the after thunks of the dynamic-wind entries it entered
            error.markRaised();
            if (call && !valuesIdentical(winders, run.entryWinders)) unwindWinders(run.entryWinders, *call);
            throw;
        }
        catch (...)
        {
            if (call && !valuesIdentical(winders, run.entryWinders)) unwindWinders(run.entryWinders, *call);
            throw;
        }
    }
}

} // namespace Luwu::Dsl
