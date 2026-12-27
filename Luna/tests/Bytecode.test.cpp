// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "LunaFixture.h"
#include "Core/Bytecode.h"
#include "Core/CompileError.h"
#include "Core/Evaluator.h"
#include "Core/Lexer.h"
#include "Core/Parser.h"

using namespace Luwu::Dsl;

namespace
{
Value evaluate(Evaluator& evaluator, const std::string& source)
{
    Lexer lexer(source, "bytecode-test.luna");
    Parser parser(lexer);
    return evaluator.evalProgram(parser.parseProgram());
}

std::string outcome(Evaluator& evaluator, const std::string& source)
{
    try { return toString(evaluate(evaluator, source)); }
    catch (const CompileError& error) { return error.what(); }
}

void installGc(Evaluator& evaluator)
{
    defineBuiltin(*evaluator.globals(), "test-gc", 0, 0, [&evaluator](const std::vector<Value>&, const SExpr&) {
        evaluator.collectGarbage();
        return Value::nil();
    });
}
}

TEST_SUITE_BEGIN("LunaBytecode");

TEST_CASE("register_vm_preserves_values_effect_order_and_diagnostics")
{
    Evaluator bytecode;
    const struct { const char* source; const char* expected; } cases[] = {
        {"(let ([x 0]) (list (begin (set! x (+ x 1)) x) (begin (set! x (+ x 1)) x)))", "(1 2)"},
        {"(let ([x 5]) (define x (+ x 1)) x)", "6"},
        {"(let ([x 5]) ((lambda () (if #f (define x 9)) (set! x 7))) x)", "7"},
        {"(letrec ([even (lambda (n) (if (= n 0) #t (odd (- n 1))))] [odd (lambda (n) (if (= n 0) #f (even (- n 1))))]) (even 5001))", "#f"},
        {"((lambda (x . x) x) 1 2 3)", "(2 3)"},
        {"(apply apply (list + (list 1 2 3)))", "6"},
        {"(letrec ([a b] [b 1]) a)", "bytecode-test.luna:1:1: error: 'b' is used before its letrec value is computed"},
        {"(set! nowhere 1)", "bytecode-test.luna:1:1: error: set! of 'nowhere', which isn't bound (define it first)"},
        {"(+ 1 nope)", "bytecode-test.luna:1:6: error: Unbound symbol 'nope'"},
        {"((lambda (x) x))", "bytecode-test.luna:1:1: error: an anonymous lambda takes 1 argument(s), got 0 (defined at bytecode-test.luna:1:2)"},
        {"(apply + 1 2)", "bytecode-test.luna:1:1: error: apply's last argument must be a list, got an int"},
        {"(+ :bad 1)", "bytecode-test.luna:1:1: error: + expects a number as argument 1, got :bad (a keyword)"},
        {"(if #f () 7)", "7"},
        {"(if #t [] 7)", "bytecode-test.luna:1:8: error: [] isn't an expression; nil is the empty list"},
    };
    for (const auto& test : cases)
    {
        INFO(test.source);
        CHECK(outcome(bytecode, test.source) == test.expected);
    }
}

TEST_CASE("upvalues_share_mutation_and_forward_through_intermediate_closures")
{
    Evaluator evaluator;
    evaluate(evaluator, "(define accessors (let ([x 10]) (list (lambda () x) (lambda (v) (set! x v)))))");
    std::vector<Value> accessors;
    REQUIRE(listToVector(*evaluator.globals()->lookup("accessors"), accessors));
    REQUIRE(accessors[0].closure->upvalues.size() == 1);
    REQUIRE(accessors[1].closure->upvalues.size() == 1);
    CHECK(accessors[0].closure->upvalues[0] == accessors[1].closure->upvalues[0]);
    CHECK(accessors[0].closure->env == evaluator.globals());
    CHECK(toString(evaluate(evaluator, "((car (cdr accessors)) 42) ((car accessors))")) == "42");
    Value forwarded = evaluate(evaluator, "(let ([x 77]) ((lambda () (lambda () x))))");
    Evaluator::Roots root(evaluator, {forwarded});
    REQUIRE(forwarded.closure->upvalues.size() == 1);
    REQUIRE(forwarded.closure->bytecode->captures.size() == 1);
    CHECK(!forwarded.closure->bytecode->captures[0].local);
    evaluator.collectGarbage();
    CHECK(toString(evaluator.apply(forwarded, {}, SExpr{})) == "77");
}

TEST_CASE("tail_frame_replacement_preserves_each_captured_binding")
{
    Evaluator evaluator;
    CHECK(toString(evaluate(evaluator,
        "(define fs (let loop ([n 0] [out nil])"
        " (if (= n 2000) (reverse out) (loop (+ n 1) (cons (lambda () n) out)))))"
        " (list ((car fs)) ((car (cdr fs))) ((car (reverse fs))))")) == "(0 1 1999)");
    CHECK(evaluator.maxStackDepth() < 16);
}

TEST_CASE("bytecode_gc_roots_cover_arguments_upvalues_constants_and_native_reentry")
{
    Evaluator evaluator;
    installGc(evaluator);
    CHECK(toString(evaluate(evaluator,
        "(define (save x) (lambda () (test-gc) x))"
        " (define get (save (vector \"retained\")))"
        " (test-gc) (list (get) (begin (test-gc) \"literal\"))")) == "(#(\"retained\") \"literal\")");
    // The outer call's first argument is live while the second reenters the VM.
    CHECK(toString(evaluate(evaluator,
        "(define p (make-parameter :outer))"
        " (list (vector 1 2) (parameterize ([p :inner]) (test-gc) (p)) (p))")) == "(#(1 2) :inner :outer)");
    CHECK(outcome(evaluator, "(parameterize ([p :broken]) (test-gc) (error \"failure\"))").find("failure") != std::string::npos);
    CHECK(toString(evaluate(evaluator, "(p)")) == ":outer");
}

TEST_CASE("register_temporaries_are_reused_and_capture_descriptors_are_explicit")
{
    Evaluator evaluator;
    std::string source = "(lambda (x) ";
    for (size_t i = 0; i < 1000; ++i) source += "(+ x 1) ";
    source += "x)";
    Value procedure = evaluate(evaluator, source);
    REQUIRE(procedure.closure->bytecode != nullptr);
    CHECK(procedure.closure->bytecode->registerCount < 10);
    CHECK(procedure.closure->upvalues.empty());
    bool indexed = false;
    for (const auto& instruction : procedure.closure->bytecode->instructions)
        indexed |= instruction.op == BytecodeOp::LoadLocal;
    CHECK(indexed);
}

TEST_CASE("unreachable_recursive_upvalue_cycles_are_collected")
{
    Evaluator evaluator;
    evaluator.collectGarbage();
    size_t before = gcCount();
    for (size_t i = 0; i < 100; ++i)
        evaluate(evaluator, "(letrec ([self (lambda () self)]) nil)");
    CHECK(gcCount() > before);
    evaluator.collectGarbage();
    CHECK(gcCount() <= before);
}

TEST_CASE("syntax_transformers_run_on_bytecode_with_fenders_and_gc")
{
    Evaluator bytecode;
    installGc(bytecode);
    const std::string source =
        "(define-syntax pick (lambda (stx) (syntax-case stx ()"
        " [(_ x) (begin (test-gc) #f) #'invalid]"
        " [(_ x) (begin (test-gc) #'(let ([tmp 9]) x))])))"
        " (let ([tmp 42]) (pick tmp))";
    CHECK(outcome(bytecode, source) == "42");
    CHECK(outcome(bytecode, "(define-macro (twice x) `(+ ,x ,x)) (twice 6)") == "12");
    const std::string capturedFender =
        "(define-syntax captured (let ([expected 7]) (lambda (stx)"
        " (syntax-case stx () [(_ x) (= expected 7) #'x])))) (captured 91)";
    CHECK(outcome(bytecode, capturedFender) == "91");
}

TEST_CASE("bytecode_dump_is_deterministic_and_explains_registers_captures_and_control_flow")
{
    Evaluator evaluator;
    Value value = evaluate(evaluator, "(lambda (x) (lambda (n) (if n (begin (set! x n) x) (list x))))");
    std::ostringstream first, second;
    dumpBytecode(first, *value.closure->bytecode);
    dumpBytecode(second, *value.closure->bytecode);
    CHECK(first.str() == second.str());
    for (const char* fragment : {"registers=", ".local l0 x", ".upvalue u0 <- parent.l0 x", "GETUPVAL", "SETUPVAL", "JUMPFALSE", "TAILCALL", "bytecode-test.luna:1:"})
        CHECK(first.str().find(fragment) != std::string::npos);
}

TEST_CASE_FIXTURE(LunaTest::LunaFixture, "bytecode_cli_dump_keeps_evaluation_output_separate")
{
    file("root.luna", "((lambda (x) (+ x 1)) 4)");
    run({"--eval", "--dump-bytecode", "root.luna"});
    requireOk();
    CHECK(out == "5\n");
    CHECK(err.find(".function f0") != std::string::npos);
    CHECK(err.find(".local l0 x") != std::string::npos);
    run({"--eval", "root.luna"});
    requireOk();
    CHECK(out == "5\n");
    CHECK(err.empty());
    for (const char* option : {"--engine=ast", "--engine=bytecode"})
    {
        run({"--eval", option, "root.luna"});
        requireError({"unknown option", option});
    }
}

TEST_CASE("call_cc_escapes_and_resumes_continuations_any_number_of_times")
{
    Evaluator evaluator;
    installGc(evaluator);
    CHECK(outcome(evaluator, "(call/cc (lambda (k) (+ 1 (k 42))))") == "42");
    CHECK(outcome(evaluator, "(+ 1 (call/cc (lambda (k) 10)))") == "11");
    CHECK(outcome(evaluator, "(define (tail-cc) (call/cc (lambda (k) (k :tail)))) (list (tail-cc) (call/cc procedure?))") == "(:tail #t)");
    CHECK(outcome(evaluator, "(+ 1 (apply call/cc (list (lambda (k) 2))))") == "3");
    CHECK(outcome(evaluator, "(define (f) (call/cc (lambda (k) k))) (let ([k (f)]) (if (continuation? k) (k 5) k))") == "5");
    // Early exit from a fold
    CHECK(outcome(evaluator,
        "(call/cc (lambda (return) (for-each (lambda (x) (when (> x 3) (return x))) (list 1 2 5 7)) #f))") == "5");
    // Resuming re-runs the rest of the computation from the call/cc, with GC between resumptions: sealed segments
    // and the frames copied back from them stay alive
    CHECK(outcome(evaluator,
        "(define saved #f) (define count 0)"
        "(define (test-reentry)"
        "  (let ([v (call/cc (lambda (k) (set! saved k) 0))])"
        "    (set! count (+ count 1)) (test-gc)"
        "    (if (< v 3) (saved (+ v 1)) (list v count (vector \"live\")))))"
        "(test-reentry)") == "(3 4 #(\"live\"))");
    // A generator: two continuations resumed alternately
    CHECK(outcome(evaluator,
        "(define (make-gen xs)"
        "  (define return #f)"
        "  (define resume (lambda (ignored)"
        "    (for-each (lambda (x) (call/cc (lambda (next) (set! resume next) (test-gc) (return x)))) xs)"
        "    (return :done)))"
        "  (lambda () (call/cc (lambda (r) (set! return r) (resume nil)))))"
        "(define g (make-gen (list :a :b :c)))"
        "(list (g) (g) (g) (g))") == "(:a :b :c :done)");
    // A continuation from an earlier top-level form finishes that form, then evaluation goes on with the next one
    CHECK(outcome(evaluator, "(define top #f) (define hits 0) (begin (call/cc (lambda (k) (set! top k))) (set! hits (+ hits 1)))") == "()");
    CHECK(outcome(evaluator, "(when (< hits 3) (top nil)) hits") == "2");

    CHECK(outcome(evaluator, "(call/cc (lambda (k) (k 1 2)))").find("A continuation takes one value, got 2") != std::string::npos);
    CHECK(outcome(evaluator, "(call/cc 1 2)").find("call/cc takes one procedure, got 2 argument(s)") != std::string::npos);
}

TEST_CASE("call_cc_keeps_deep_and_looping_stacks_bounded")
{
    Evaluator evaluator;
    // Recursion deeper than any native stack, with a capture at the bottom
    CHECK(outcome(evaluator, "(call/cc (lambda (k) (let loop ([i 0]) (if (= i 100000) (k i) (+ 1 (loop (+ i 1)))))))") == "100000");
    // Capturing on every iteration of a tail loop seals and copies back one frame each time: no growth
    CHECK(outcome(evaluator, "(let loop ([i 0]) (if (= i 20000) i (loop (call/cc (lambda (k) (+ i 1))))))") == "20000");
    CHECK(evaluator.maxStackDepth() < 100100);
    Evaluator fresh;
    CHECK(outcome(fresh, "(let loop ([i 0]) (if (= i 20000) i (loop (call/cc (lambda (k) (k (+ i 1)))))))") == "20000");
    CHECK(fresh.maxStackDepth() < 16);
}

TEST_CASE("call_cc_crosses_native_calls_only_while_they_are_active")
{
    Evaluator evaluator;
    // Escaping out of a builtin's callback and out of a macro transformer
    CHECK(outcome(evaluator, "(define t (make-table)) (table-set! t :a 1)"
                             "(call/cc (lambda (k) (table-update! t :a (lambda (v) (k :escaped)))))") == ":escaped");
    CHECK(outcome(evaluator, "(define-macro (m) (call/cc (lambda (k) (k 7)))) (m)") == "7");
    // The callback has returned, so its continuation is gone
    CHECK(outcome(evaluator, "(define k2 #f) (table-update! t :a (lambda (v) (call/cc (lambda (k) (set! k2 k) v)))) (k2 5)")
              .find("This continuation can't be resumed: it was captured inside native code that has returned") != std::string::npos);
}

TEST_CASE("dynamic_wind_runs_its_thunks_for_every_way_in_and_out")
{
    Evaluator evaluator;
    installGc(evaluator);
    evaluate(evaluator, "(define trace nil) (define (note x) (set! trace (cons x trace)))"
                        "(define (traced thunk) (set! trace nil) (thunk) (reverse trace))"
                        "(define t (make-table)) (table-set! t :a 1)");
    CHECK(outcome(evaluator, "(dynamic-wind (lambda () 1) (lambda () :value) (lambda () 2))") == ":value");
    CHECK(outcome(evaluator, "(traced (lambda () (dynamic-wind (lambda () (note :in)) (lambda () (note :body)) (lambda () (note :out)))))") ==
          "(:in :body :out)");
    // Escaping runs after; nested entries unwind innermost first
    CHECK(outcome(evaluator,
        "(traced (lambda () (call/cc (lambda (k)"
        "  (dynamic-wind (lambda () (note :a-in))"
        "    (lambda () (dynamic-wind (lambda () (note :b-in)) (lambda () (k 1) (note :never)) (lambda () (note :b-out))))"
        "    (lambda () (note :a-out)))))))") == "(:a-in :b-in :b-out :a-out)");
    // Re-entering runs before again; the thunks run with the winders outside their own entry
    CHECK(outcome(evaluator,
        "(define again #f) (define n 0)"
        "(traced (lambda ()"
        "  (dynamic-wind (lambda () (note (list :in (length (%winders)))))"
        "    (lambda () (call/cc (lambda (k) (set! again k))) (note :body))"
        "    (lambda () (note (list :out (length (%winders))))))"
        "  (when (< n 2) (set! n (+ n 1)) (test-gc) (again nil))))") ==
          "((:in 0) :body (:out 0) (:in 0) :body (:out 0) (:in 0) :body (:out 0))");
    CHECK(outcome(evaluator, "(%winders)") == "()");
    // Escaping out of a builtin's callback through an entry inside it
    CHECK(outcome(evaluator,
        "(traced (lambda () (call/cc (lambda (out) (table-update! t :a (lambda (v)"
        "  (dynamic-wind (lambda () (note :in)) (lambda () (out :left)) (lambda () (note :out)))))))))") == "(:in :out)");
    // An error runs the after thunks, including ones entered inside a builtin's callback
    CHECK(outcome(evaluator, "(set! trace nil) (dynamic-wind (lambda () (note :in)) (lambda () (error \"boom\")) (lambda () (note :out)))")
              .find("boom") != std::string::npos);
    CHECK(outcome(evaluator, "(reverse trace)") == "(:in :out)");
    CHECK(outcome(evaluator,
        "(set! trace nil)"
        "(dynamic-wind (lambda () (note :outer-in))"
        "  (lambda () (table-update! t :a (lambda (v) (dynamic-wind (lambda () (note :inner-in)) (lambda () (error \"deep\")) (lambda () (note :inner-out))))))"
        "  (lambda () (note :outer-out)))").find("deep") != std::string::npos);
    CHECK(outcome(evaluator, "(list (reverse trace) (%winders))") == "((:outer-in :inner-in :inner-out :outer-out) ())");
}

TEST_CASE("parameterize_follows_continuations_in_and_out")
{
    Evaluator evaluator;
    CHECK(outcome(evaluator,
        "(define p (make-parameter :outer)) (define pk #f) (define seen nil) (define times 0)"
        "(define (run)"
        "  (parameterize ([p :inner]) (call/cc (lambda (k) (set! pk k))) (set! seen (cons (p) seen)))"
        "  (set! seen (cons (p) seen))"
        "  (set! times (+ times 1))"
        "  (when (< times 2) (pk nil))"
        "  (reverse seen))"
        "(run)") == "(:inner :outer :inner :outer)");
    CHECK(outcome(evaluator, "(list (call/cc (lambda (k) (parameterize ([p :escaped]) (k (p))))) (p))") == "(:escaped :outer)");
}

TEST_SUITE_END();
