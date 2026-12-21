// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "LunaFixture.h"
#include "Core/Evaluator.h"
#include "Core/Lexer.h"
#include "Core/Loader.h"
#include "Core/Parser.h"
#include "Driver.h"

using namespace LunaTest;
using namespace Luwu::Dsl;

namespace
{
struct DirectLoweringFixture
{
    Evaluator evaluator;
    std::vector<std::string> definitions = installNcg(evaluator);
    SourceLoader loader;
    std::vector<SExpr> program;
    std::vector<std::vector<SExpr>> snippets;

    DirectLoweringFixture()
    {
        auto previous = std::filesystem::current_path();
        std::filesystem::current_path(std::filesystem::absolute(std::filesystem::path(__FILE__).parent_path().parent_path()));
        program = loader.load("defs/luwu.luna");
        std::filesystem::current_path(previous);
        evaluator.evalProgram(program);
    }
    Value eval(const std::string& source)
    {
        Lexer lexer(source, "direct-test.luna");
        Parser parser(lexer);
        snippets.push_back(parser.parseProgram());
        return evaluator.evalProgram(snippets.back());
    }

    std::string lower(const std::string& command, const std::string& target)
    {
        return eval("(%lowering-case %ircmd:" + command + " :" + target + ")").stringValue();
    }
};

size_t count(const std::string& text, const std::string& part)
{
    size_t result = 0;
    for (size_t at = 0; (at = text.find(part, at)) != std::string::npos; at += part.size())
        ++result;
    return result;
}
} // namespace

TEST_SUITE_BEGIN("LunaDirectLowering");

TEST_CASE_FIXTURE(DirectLoweringFixture, "const_prop_is_derived_from_the_facts")
{
    auto derived = [&](const std::string& command) {
        return eval("(cpp->string (derived-const-prop %ircmd:" + command + ") 2)").stringValue();
    };

    // (pure) values are reused; a :value without it isn't, since facts it lacks might say it reads or writes memory
    CHECK(derived("ADD_INT") == "        state.substituteOrRecord(inst, index);");
    CHECK(derived("NEWCLOSURE") == "");

    // Writes forget what they change, known counts register by register; heap regions pick the invalidation that covers them
    CHECK(derived("FALLBACK_NAMECALL") == "        state.invalidate(OP_B(inst));\n"
                                          "        state.invalidate(IrOp(OP_B(inst).kind, vmRegOp(OP_B(inst)) + 1));\n"
                                          "        state.invalidateUserCall();");
    CHECK(derived("CALL") == "        state.invalidateRegistersFrom(vmRegOp(OP_A(inst)));\n        state.invalidateUserCall();");
    CHECK(derived("TABLE_SETNUM") == "        state.invalidateTableArraySize();");

    // Variants with the same statements share a branch, which tests only what tells it apart
    std::string newObject = derived("FALLBACK_NEWOBJECT");
    CHECK(newObject.find("if (function.intOp(OP_D(inst)) == LBC_NEWOBJECT_INIT)\n") != std::string::npos);
    CHECK(newObject.find("OP_E") == std::string::npos);

    // Buffer loads are reused by offset; a store is forwarded to the load of its format
    CHECK(derived("BUFFER_READU8") == "        state.substituteOrRecordBufferLoad(block, index, inst, 1);");
    CHECK(derived("BUFFER_WRITEF32") == "        state.forwardBufferStoreToLoad(inst, IrCmd::BUFFER_READF32, 4);");

    // An established tag is saved after the write forgets the register
    CHECK(derived("DO_LEN") == "        state.invalidate(OP_A(inst));\n        state.invalidateUserCall();\n        state.saveTag(OP_A(inst), LUA_TNUMBER);");

    // Reading the environment runs user code only outside a safe environment; Luau code on the native stack forgets values
    std::string import = derived("GET_CACHED_IMPORT");
    CHECK(import.find("if (!state.inSafeEnv)\n") != std::string::npos);
    CHECK(import.find("else\n        {\n            state.invalidateValuePropagation();") != std::string::npos);

    // Knowledge a guard establishes removes the guard once known (an aborting check stays), else it's recorded
    std::string safeEnv = derived("CHECK_SAFE_ENV");
    CHECK(safeEnv.find("if (state.inSafeEnv)\n") != std::string::npos);
    CHECK(safeEnv.find("replace(function, OP_A(inst), build.undef());") != std::string::npos);
    CHECK(safeEnv.find("state.inSafeEnv = true;") != std::string::npos);
    std::string readonly = derived("CHECK_READONLY");
    CHECK(readonly.find("if (OP_A(inst).kind == IrOpKind::Inst)\n") != std::string::npos);
    CHECK(readonly.find("state.instNotReadonly.insert(OP_A(inst).index);") != std::string::npos);
    CHECK(derived("CHECK_GC") == "        if (state.checkedGc)\n        {\n            kill(function, inst);\n        }\n        else\n        {\n"
                                 "            state.checkedGc = true;\n            state.invalidateHeapTableData();\n        }");

    // A write picks the invalidation forgetting the least of those for its region, and keeps another only if it forgets more
    eval("(define-ircmd ZZ_META (operands [a :int]) (class :effect) (facts (writes (heap :table-meta :buffer-data))) (lowering 0))");
    CHECK(derived("ZZ_META") == "        state.invalidateHeap();\n        state.invalidateHeapBufferData();");
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "const_prop_folds_known_conditions")
{
    auto derived = [&](const std::string& command) {
        return eval("(cpp->string (derived-const-prop %ircmd:" + command + ") 2)").stringValue();
    };

    // A known condition picks the jump; values come from constants or what registers are known to hold
    std::string cmpFloat = derived("JUMP_CMP_FLOAT");
    CHECK(cmpFloat.find("std::optional<double> valueA = function.asDoubleOp(state.knownValue(OP_A(inst)));") != std::string::npos);
    CHECK(cmpFloat.find("if (compare(float(*valueA), float(*valueB), conditionOp(OP_C(inst))))") != std::string::npos);

    // The jump for a truthy value is the one the fact names first, whichever operand that is
    std::string falsy = derived("JUMP_IF_FALSY");
    CHECK(falsy.find("if (tagA != LUA_TNIL && tagA != LUA_TSYMNONE)\n            {\n                replace(function, block, index, {IrCmd::JUMP, {OP_C(inst)}});") !=
          std::string::npos);

    // An operand's tag equals itself even when it isn't known
    CHECK(derived("JUMP_EQ_TAG").find("if ((tagA != 0xff && tagB != 0xff) || OP_A(inst) == OP_B(inst))") != std::string::npos);

    // A check that can't be folded teaches what it checked
    std::string checkTag = derived("CHECK_TAG");
    CHECK(checkTag.find("replace(function, block, index, {IrCmd::JUMP, {OP_C(inst)}});") != std::string::npos);
    CHECK(checkTag.find("else\n        {\n            state.learnTag(OP_A(inst), function.tagOp(OP_B(inst)));") != std::string::npos);

    CHECK(derived("SELECT_IF_TRUTHY").find("substitute(function, inst, OP_C(inst));") != std::string::npos);
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "constants_fold_by_what_commands_compute")
{
    auto folded = [&](const std::string& command) {
        return eval("(let ([code (%fold-code %ircmd:" + command + ")]) (if code (cpp->string code 2) \"\"))").stringValue();
    };

    // Integer arithmetic wraps around; operands are read from constants only
    std::string addInt = folded("ADD_INT");
    CHECK(addInt.find("std::optional<int> valueA = function.asIntOp(OP_A(inst));") != std::string::npos);
    CHECK(addInt.find("substitute(function, inst, build.constInt(int32_t(uint32_t(*valueA) + uint32_t(*valueB))));") != std::string::npos);

    // Division and conversions from double fold only where C++ defines them
    CHECK(folded("DIV_INT64").find("if (valueA && valueB && *valueB != 0 && !(*valueA == INT64_MIN && *valueB == -1))") != std::string::npos);
    CHECK(folded("NUM_TO_INT").find("if (valueA && *valueA >= INT_MIN && *valueA <= INT_MAX)") != std::string::npos);
    CHECK(folded("UINT_TO_FLOAT").find("build.constDouble(float(uint32_t(*valueA)))") != std::string::npos);
    CHECK(folded("SIGN_FLOAT").find("float(*valueA) > 0.0f ? 1.0f : float(*valueA) < 0.0f ? -1.0f : 0.0f") != std::string::npos);

    // Only what's read on the way to the value has to be known: a nil tag is falsy whatever the value, and a shift by 64 is 0
    CHECK(folded("NOT_ANY").find("if (tagA && (*tagA != LUA_TBOOLEAN || valueB))") != std::string::npos);
    CHECK(folded("BITLSHIFT_INT64").find("if (valueB && (!(*valueB >= -63 && *valueB <= 63) || valueA))") != std::string::npos);
    // ?: would make a bool into an engaged std::optional
    CHECK(folded("BITARSHIFT_INT64").find("? bool(valueA) : *valueB < -63 || valueA") != std::string::npos);

    // Conditions fold from constants too; a check that passes is removed even with aborting checks
    std::string checkTag = folded("CHECK_TAG");
    CHECK(checkTag.find("std::optional<uint8_t> tagA = function.asTagOp(OP_A(inst));") != std::string::npos);
    CHECK(checkTag.find("kill(function, inst);") != std::string::npos);
    CHECK(checkTag.find("DebugLuauAbortingChecks") == std::string::npos);
    CHECK(folded("SELECT_NUM").find("if (*valueC == *valueD)") != std::string::npos);
    // a register's tag is never a constant
    CHECK(folded("JUMP_IF_TRUTHY") == "");

    // Const prop knows a boolean's value from what it knows of the operand
    CHECK(eval("(cpp->string (derived-const-prop %ircmd:CHECK_TRUTHY) 2)").stringValue().find(
              "if (tagA != 0xff && (tagA != LUA_TBOOLEAN || valueB))") != std::string::npos);

    std::string header = eval("(ircmd-const-fold-header (program-ircmds))").stringValue();
    CHECK(header.find("inline void constFoldGenerated(IrBuilder& build, IrFunction& function, IrBlock& block, uint32_t index)") != std::string::npos);
    CHECK(header.find("    case IrCmd::ADD_NUM:") != std::string::npos);
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "computed_value_errors")
{
    auto define = [&](const std::string& name, const std::string& operands, const std::string& result, const std::string& facts) {
        return "(define-ircmd " + name + " (operands " + operands + ") " + result + " (class :value) (facts " + facts + ") (lowering 0))";
    };
    CHECK_THROWS_WITH(eval(define("ZZ_V1", "[a :int] [b :double]", "(result :int)", "(computes (+ a b))")),
        doctest::Contains("(+ ...) takes two values of one type, not i32 and f64"));
    CHECK_THROWS_WITH(eval(define("ZZ_V2", "[a :double]", "(result :int)", "(computes (floor a))")),
        doctest::Contains("ZZ_V2 computes f64 for its :int result"));
    CHECK_THROWS_WITH(eval(define("ZZ_V3", "[a :double]", "(result :double)", "(computes (frob a))")),
        doctest::Contains("Unknown form (frob ...) in a computed value"));
    CHECK_THROWS_WITH(eval(define("ZZ_V4", "[a :float]", "(result :int)", "(computes (i32 a))")),
        doctest::Contains("(i32 ...) doesn't convert f32"));
    CHECK_THROWS_WITH(eval(define("ZZ_V5", "[a :any]", "(result :int)", "(computes a)")),
        doctest::Contains("'a' has no value kind to compute with"));
    CHECK_THROWS_WITH(eval(define("ZZ_V6", "[a :int64]", "(result :int64)", "(computes (idiv (u64 a) 2))")),
        doctest::Contains("(idiv ...) doesn't take u64"));
    CHECK_THROWS_WITH(eval(define("ZZ_V7", "[a :int]", "(result :int)", "(computes a) (computes a)")),
        doctest::Contains("(computes <expr>), once"));
    CHECK_THROWS_WITH(eval(define("ZZ_V8", "[a :double] [b :double]", "(result :double)", "(computes a) (selects (== a b) a b)")),
        doctest::Contains("what it (computes ...) or what it (selects ...), not both"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_V9 (operands [a :int]) (class :effect) (facts (computes a)) (lowering 0))"),
        doctest::Contains("ZZ_V9 has no result to compute"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_V10 (operands [a :int] [f :block]) (class :guard) (facts (checks (+ a 1) f)) (lowering 0))"),
        doctest::Contains("A condition is true or false"));
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "commands_simplify_by_their_facts")
{
    auto derived = [&](const std::string& command) {
        return eval("(cpp->string (derived-const-prop %ircmd:" + command + ") 2)").stringValue();
    };
    auto folded = [&](const std::string& command) {
        return eval("(let ([code (%fold-code %ircmd:" + command + ")]) (if code (cpp->string code 2) \"\"))").stringValue();
    };

    // What const prop knows of an operand picks a simplification; replacing the command value-numbers the replacement
    std::string mul = derived("MUL_NUM");
    CHECK(mul.find("std::optional<double> valueB = function.asDoubleOp(state.knownValue(OP_B(inst)));") != std::string::npos);
    CHECK(mul.find("if (valueB && *valueB == 1.0)\n        {\n            substitute(function, inst, OP_A(inst));") != std::string::npos);
    CHECK(mul.find("replace(function, block, index, {IrCmd::ADD_NUM, {OP_A(inst), OP_A(inst)}});\n"
                   "            state.substituteOrRecord(inst, index);") != std::string::npos);
    CHECK(mul.find("else\n        {\n            state.substituteOrRecord(inst, index);") != std::string::npos);
    CHECK(derived("DIV_FLOAT").find("build.constDouble(1.0f / float(*valueB))") != std::string::npos);

    // (from ...) matches the instruction an operand comes from; its operands are read as constants only, since what
    // const prop knows of a register now may not be what it held then
    std::string toInt = derived("NUM_TO_INT");
    CHECK(toInt.find("std::optional<double> aBValue = srcA && srcA->cmd == IrCmd::ADD_NUM ? function.asDoubleOp(OP_B(*srcA)) : std::nullopt;") !=
          std::string::npos);
    // (set a x) replaces the operand and does what the command does otherwise
    CHECK(toInt.find("replace(function, OP_A(inst), OP_A(*srcA));\n            state.substituteOrRecord(inst, index);") != std::string::npos);
    CHECK(toInt.find("producesDirtyHighRegisterBits(function.instOp(OP_A(*srcA)).cmd)") != std::string::npos);

    // (simplifies-operand ...) rewrites an operand before the command's rule; (reads-low-bits ...) skips what keeps its bits
    CHECK(derived("ABS_VEC") == "        {\n            IrInst* srcA = function.asInstOp(OP_A(inst));\n"
                                "            if (srcA && srcA->cmd == IrCmd::TAG_VECTOR)\n            {\n"
                                "                replace(function, OP_A(inst), OP_A(*srcA));\n            }\n        }\n"
                                "        state.substituteOrRecord(inst, index);");
    CHECK(derived("BUFFER_WRITEI8").find("IrOp lowC = constPropLowBitsSource(function, OP_C(inst), 8);") != std::string::npos);
    std::string lowBits = eval("(%cp-low-bits-functions)").stringValue();
    CHECK(lowBits.find("if (valueB && countrz(~uint32_t(*valueB)) >= bits)\n        {\n            op = OP_A(src);") != std::string::npos);
    CHECK(lowBits.find("case IrCmd::SEXTI8_INT:\n    {\n        if (8 >= bits)") != std::string::npos);

    // :folding simplifications go to foldConstants, after the constant fold
    std::string bitand_ = folded("BITAND_UINT");
    CHECK(bitand_.find("if (valueA && valueB)") < bitand_.find("else if (valueA && *valueA == -1)"));
    CHECK(bitand_.find("replace(function, block, index, {IrCmd::TRUNCATE_UINT, {OP_B(inst)}});") != std::string::npos);
    CHECK(bitand_.find("FFlag") == std::string::npos);
    CHECK(folded("SELECT_VEC") == "        if (OP_A(inst) == OP_B(inst))\n        {\n            substitute(function, inst, OP_A(inst));\n        }");
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "simplification_errors")
{
    // Rules are compiled with the command's rule, as they can name commands defined after it
    auto derive = [&](const std::string& operands, const std::string& result, const std::string& facts) {
        return eval("(derived-const-prop (parse-ircmd '(define-ircmd ZZ_S (operands " + operands + ") " + result + " (class " +
                    (result.empty() ? ":effect" : ":value") + ") (facts " + facts + ") (lowering 0)) nil))");
    };
    CHECK_THROWS_WITH(derive("[a :double]", "(result :int)", "(pure) (simplifies [(from a (FROB x)) x])"), doctest::Contains("FROB isn't an IR command"));
    CHECK_THROWS_WITH(derive("[a :double]", "(result :int)", "(pure) (simplifies [(from a (INT_TO_NUM a)) a])"), doctest::Contains("'a' is already a name"));
    CHECK_THROWS_WITH(derive("[a :double]", "(result :int)", "(pure) (simplifies [(from a (INT_TO_NUM x y)) x])"),
        doctest::Contains("INT_TO_NUM has 1 operand"));
    CHECK_THROWS_WITH(derive("[a :int]", "(result :int)", "(pure) (simplifies [(== a 1) (ADD_INT a 1.5)])"),
        doctest::Contains("'1.5' is a number literal for a :int operand of ADD_INT"));
    CHECK_THROWS_WITH(derive("[a :int]", "(result :int)", "(pure) (simplifies [(== a 1) (ADD_INT a)])"), doctest::Contains("ADD_INT takes 2 operands"));
    CHECK_THROWS_WITH(derive("[a :int]", "(result :int)", "(pure) (simplifies [(+ a 1) a])"),
        doctest::Contains("A rule's test is a condition or a (from ...), not i32"));
    CHECK_THROWS_WITH(derive("[a :int]", "(result :int)", "(pure) (simplifies [(== (from a (ADD_INT x _)) 1) a])"),
        doctest::Contains("is a test of a (simplifies ...) rule"));
    CHECK_THROWS_WITH(derive("[a :int]", "(result :int)", "(pure) (simplifies-operand a [(== a 1) 2])"),
        doctest::Contains("An operand becomes an operand or a name a (from ...) bound"));
    CHECK_THROWS_WITH(derive("[a :int]", "(result :int)", "(simplifies [a]) (simplifies [a])"), doctest::Contains("(simplifies [:folding] [<test>... <result>]...), once"));
    CHECK_THROWS_WITH(derive("[a :int]", "", "(reads-low-bits a 40)"), doctest::Contains("(reads-low-bits <operand> N), N in 1..32"));
    CHECK_THROWS_WITH(derive("[a :int]", "", "(keeps-low-bits a 8)"), doctest::Contains("ZZ_S has no result to keep bits in"));
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "computed_values_evaluate_as_the_cpp_does")
{
    // Conversions in range only (uint32 through int64), Luau's floored idiv and mod, float rounding, uint64 division, a NaN
    // giving min's second operand, unsigned conditions
    CHECK(eval("(str (list (compute-ircmd %ircmd:NUM_TO_UINT -1.5) (compute-ircmd %ircmd:NUM_TO_INT 3000000000.0)"
               " (compute-ircmd %ircmd:MOD_NUM 5.5 -2.0) (compute-ircmd %ircmd:IDIV_NUM 7.0 -2.0)"
               " (compute-ircmd %ircmd:ADD_FLOAT (double->float 0.1) (double->float 0.2)) (compute-ircmd %ircmd:BITLROTATE_UINT -2147483647 1)"
               " (compute-ircmd %ircmd:BITCOUNTLZ_UINT 0) (compute-ircmd %ircmd:UDIV_INT64 -1 3) (compute-ircmd %ircmd:UREM_INT64 -1 10)"
               " (compute-ircmd %ircmd:DIV_INT64 -9223372036854775808 -1) (compute-ircmd %ircmd:BYTESWAP_INT64 1)"
               " (compute-ircmd %ircmd:MIN_NUM (/ 0.0 0.0) 1.0) (compute-ircmd %ircmd:MAX_NUM 1.0 (/ 0.0 0.0))"
               " (compute-ircmd %ircmd:CMP_INT -1 1 \"UnsignedLess\") (compute-ircmd %ircmd:NOT_ANY 1 0)"
               " (compute-ircmd %ircmd:BITARSHIFT_INT64 -8 1) (compute-ircmd %ircmd:IDIV_INT64 -7 2) (compute-ircmd %ircmd:MOD_INT64 -7 2)))")
              .stringValue() == "(4294967295 undefined -0.5 -4.0 0.30000001192092896 3 32 6148914691236517205 5 undefined 72057594037927936 1.0 nan "
                                "#f #t -4 -4 1)");
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "rules_agree_with_what_commands_compute")
{
    eval("(define checked (check-ircmd-semantics (program-ircmds)))");
    CHECK(eval("(string-join (first checked) \"\\n\")").stringValue() == "");
    CHECK(eval("(second checked)").intValue >= 69);
    // What can't be checked is a command without a (computes ...)
    CHECK(eval("(string-join (filter (lambda (u) (not (string-search u \"has no (computes ...)\" 0))) (nth checked 2)) \"\\n\")").stringValue() == "");

    auto problems = [&](const std::string& operands, const std::string& result, const std::string& facts) {
        return eval("(string-join (first (check-ircmd-semantics (list (parse-ircmd '(define-ircmd ZZ_S (operands " + operands + ") (result " + result +
                    ") (class :value) (facts (pure) " + facts + ") (lowering 0)) nil)))) \"\\n\")")
            .stringValue();
    };
    // -0.0 + 0.0 is 0.0
    CHECK(problems("[a :double] [b :double]", ":double", "(computes (+ a b)) (simplifies [(== b 0) a])")
              .find("ZZ_S rule ((== b 0) a): gives -0.0 where the command computes 0.0") != std::string::npos);
    CHECK(problems("[a :float] [b :float]", ":float", "(computes (/ a b)) (simplifies [(> b 0) (MUL_FLOAT a (/ 1 b))])").find("ZZ_S rule") !=
          std::string::npos);
    CHECK(problems("[val :int]", ":int", "(computes (i8 val)) (keeps-low-bits val 16)").find("ZZ_S (keeps-low-bits val 16): the result's low 16 bits are") !=
          std::string::npos);
    CHECK(problems("[a :int] [b :int]", ":int", "(computes (+ a b)) (simplifies [(== b 0) a] [(== b 0) b])") ==
          "ZZ_S rule ((== b 0) b): never the first rule to apply in 400 samples");
    // Where the command's value isn't defined, a rule may give anything
    CHECK(problems("[a :double]", ":int", "(computes (i32 a)) (simplifies [(from a (UINT_TO_NUM x)) x])") == "");
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "const_prop_reuses_earlier_instructions")
{
    auto derived = [&](const std::string& command) {
        return eval("(cpp->string (derived-const-prop %ircmd:" + command + ") 2)").stringValue();
    };
    std::string matchers = eval("(%cp-matchers)").stringValue();

    // An earlier instruction with the same key replaces a value, or makes a guard redundant
    CHECK(derived("GET_ARR_ADDR").find("uint32_t earlier = state.findOrRecord(state.getArrAddrCache, inst, index, FInt::LuauCodeGenReuseSlotLimit, "
                                       "constPropReusesArrayAddresses);") != std::string::npos);
    CHECK(derived("CHECK_USERDATA_TAG").find("kill(function, inst);") != std::string::npos);
    CHECK(derived("LOAD_ENV").find("state.loadEnvIdx = index;") != std::string::npos);
    CHECK(derived("NEW_USERDATA") == "        state.record(state.useradataTagCache, index, FInt::LuauCodeGenReuseUdataTagLimit);");

    // A cache recorded by several commands compares each one's key; (covers f) takes an earlier one only if it's as strong
    CHECK(matchers.find("(prev.cmd == IrCmd::NEW_USERDATA && IrOp(IrOpKind::Inst, prevIdx) == OP_A(inst) && OP_B(prev) == OP_B(inst))") != std::string::npos);
    CHECK(matchers.find("(!(HAS_OP_E(inst) && function.uintOp(OP_E(inst)) != 0) || (HAS_OP_E(prev) && function.uintOp(OP_E(prev)) != 0))") !=
          std::string::npos);
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "const_prop_condition_errors")
{
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_C1 (operands [a :int] [b :int] [c :cond] [f :block]) (class :effect) (facts (checks (compare a b c) f)) (lowering 0))"),
        doctest::Contains("(checks ...) is for :guard commands"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_C2 (operands [a :int] [b :double] [c :cond] [f :block]) (class :guard) (facts (checks (compare a b c) f)) (lowering 0))"),
        doctest::Contains("(compare ...) takes two operands of one value kind"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_C3 (operands [a :tag] [f :block]) (class :guard) (facts (checks (falsy a) f)) (lowering 0))"),
        doctest::Contains("Unknown form (falsy ...) in a computed value"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_C4 (operands [a :tag] [t :int] [f :block]) (class :terminator) (facts (branches (truthy a) t f)) (lowering 0))"),
        doctest::Contains("(branches ...) jumps to :block operands"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_C5 (operands [a :tag] [f :block]) (class :guard) (facts (checks (truthy a) f) (checks (truthy a) f)) (lowering 0))"),
        doctest::Contains("A command has one (checks ...), (branches ...) or (selects ...)"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_C6 (operands [a :tag] [f :block]) (class :guard) (facts (when (kind? a :Constant) (checks (truthy a) f))) (lowering 0))"),
        doctest::Contains("(checks ...) can't be inside when/cond"));
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "const_prop_reuse_errors")
{
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_R1 (operands [a :pointer]) (result :pointer) (class :value) (facts (reuses not-readonly a)) (lowering 0))"),
        doctest::Contains("not-readonly isn't a cache of earlier instructions"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_R2 (operands [a :pointer]) (result :pointer) (class :value) (facts (reuses env-load a)) (lowering 0))"),
        doctest::Contains("env-load is one instruction, so (reuses env-load) takes no key"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_R3 (operands [a :pointer]) (result :pointer) (class :value) (facts (records array-addresses a (covers a))) (lowering 0))"),
        doctest::Contains("(covers ...) is for (reuses ...)"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_R5 (operands [a :pointer]) (result :pointer) (class :value) (facts (records userdata-tags a)) (lowering 0))\n"
                           "(%cp-matchers)"),
        doctest::Contains("CHECK_USERDATA_TAG and ZZ_R5 key userdata-tags with different numbers of operands"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_R4 (operands [a :pointer]) (result :pointer) (class :value) (facts (reuses array-addresses result)) (lowering 0))\n"
                           "(%const-prop-text %ircmd:ZZ_R4)"),
        doctest::Contains("ZZ_R4: result is a key for (records ...)"));
    CHECK_THROWS_WITH(eval("(define-cp-knowledge zz-cache zzCache :per-inst (limit :LuauCodeGenReuseSlotLimit))"),
        doctest::Contains("A cache with a (limit ...) isn't :per-inst or :single"));
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "const_prop_invalidations_are_generated")
{
    std::string functions = eval("(%cp-invalidation-functions)").stringValue();
    auto body = [&](const std::string& name) {
        size_t at = functions.find("void " + name + "(");
        REQUIRE(at != std::string::npos);
        return functions.substr(at, functions.find("\n}\n", at) - at);
    };

    // Buffer length checks are only forgotten by the invalidation naming them, never by heap writes in general
    CHECK(body("constPropInvalidateHeapBufferData").find("state.checkBufferLenCache.clear();") != std::string::npos);
    CHECK(body("constPropInvalidateHeap").find("checkBufferLenCache") == std::string::npos);
    CHECK(body("constPropInvalidateUserCall").find("state.inSafeEnv = false;\n    state.invalidateCapturedRegisters();") != std::string::npos);
    CHECK(body("constPropInvalidateValuePropagation").find("state.loadEnvIdx = kInvalidInstIdx;") != std::string::npos);
    CHECK(body("constPropForgetAll").find("state.checkedGc = false;") != std::string::npos);
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "const_prop_knowledge_errors")
{
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_K1 (operands [a :inst-pointer]) (class :guard) (facts (establishes (not-known a))) (lowering 0))"),
        doctest::Contains("(establishes (not-known ...)) names no define-cp-knowledge; knowledge: computed-values"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_K2 (operands [a :inst-pointer]) (class :guard) (facts (establishes (not-readonly))) (lowering 0))"),
        doctest::Contains("not-readonly is kept per SSA value, so it names an operand"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_K3 (operands [a :inst-pointer]) (class :guard) (facts (establishes (safe-env a))) (lowering 0))"),
        doctest::Contains("safe-env is one flag, so it names no operand"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_K4 (class :guard) (facts (establishes (safe-env)) (establishes (gc-checked))) (lowering 0))"),
        doctest::Contains("(establishes (<knowledge> ...)) appears once"));
    CHECK_THROWS_WITH(eval("(define-cp-knowledge zz-bad zzMember (forgotten-by :table-colour))"), doctest::Contains("Expected an event: :table-array"));
    CHECK_THROWS_WITH(eval("(define-cp-knowledge safe-env zzMember)"), doctest::Contains("Duplicate define-cp-knowledge safe-env"));
    CHECK_THROWS_WITH(eval("(define-cp-invalidation zzInvalidate :values (also not-known))"), doctest::Contains("(also not-known) names no define-cp-knowledge"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_K5 (operands [a :pointer] [b :Rn] [f :block]) (class :guard) (facts (establishes (no-metatable a)) (writes (vm-slot b))) (lowering 0))\n"
                           "(%const-prop-text %ircmd:ZZ_K5)"),
        doctest::Contains("ZZ_K5 establishes no-metatable of an operand and its facts say more"));
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "const_prop_clause_errors")
{
    eval("(define-ircmd ZZ_PURE (operands [a :int]) (result :int) (class :value) (facts (pure)) (const-prop (cp:value-number)) (lowering 0))");
    CHECK_THROWS_WITH(eval("(%const-prop-text %ircmd:ZZ_PURE)"), doctest::Contains("ZZ_PURE (direct-test.luna:1:15): the const-prop clause says what the facts already give; remove it"));

    // every command's rule is in Luna: (const-prop :hand-written) was a marker while const prop moved here
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_HAND (operands [a :int]) (result :int) (class :value) (const-prop :hand-written) (lowering 0))"),
        doctest::Contains("const-prop takes code, (const-prop <form>...); every command's rule is in Luna"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_UP (operands [a :int]) (class :effect) (facts (writes (heap :upvalue))) (lowering 0))\n"
                           "(%const-prop-text %ircmd:ZZ_UP)"),
        doctest::Contains("ZZ_UP writes (heap :upvalue), which const prop can't derive an invalidation for"));

    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_SIZE (operands [a :pointer] [b :int] [t :tag]) (result :int) (class :value) (facts (reads (buffer a b 4))) (lowering 0))"),
        doctest::Contains("(buffer <pointer> <offset> :<format>) takes a format: :i8 :u8"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_ORDER (operands [b :int] [a :pointer] [t :tag]) (result :int) (class :value) (facts (reads (buffer a b :i8))) (lowering 0))\n"
                           "(%const-prop-text %ircmd:ZZ_ORDER)"),
        doctest::Contains("ZZ_ORDER: buffer const prop takes the pointer, the offset and the :tag operand, in that order"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_LOAD (operands [a :pointer] [b :int] [t :tag]) (result :double) (class :value) (facts (reads (buffer a b :f64))) (lowering 0))\n"
                           "(%const-prop-text %ircmd:BUFFER_WRITEF64)"),
        doctest::Contains("BUFFER_WRITEF64 writes a (buffer ... :f64) location, which needs exactly one load of that format to forward the store to; there are BUFFER_READF64, ZZ_LOAD"));
    CHECK_THROWS_WITH(eval("(define-ircmd ZZ_TAG (operands [a :Rn]) (class :effect) (facts (writes (vm-slot a)) (establishes (tag-of a) :numbr)) (lowering 0))"),
        doctest::Contains("(establishes (tag-of <operand>) :<tag>) takes a VM tag: :nil"));
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "all_commands_use_explicit_target_emission")
{
    CHECK(toString(eval("(length (program-ircmds))")) == "231");
    for (const char* symbol : {"define-microop", "define-fusion", "%microops", "%fusions", "emit-program",
             "%semantic-build", "%allocate-target-regions", "native-call", "register-local", "define-lowering"})
        CHECK(evaluator.globals()->lookup(symbol) == nullptr);
    for (const std::string target : {"a64", "x64"})
    {
        std::string header = eval("(ircmd-lowering-header :" + target + " (program-ircmds))").stringValue();
        CHECK(count(header, "    case IrCmd::") == 231);
        CHECK(header.find("inline void lower_") == std::string::npos);
        for (const char* obsolete : {"ScopedRegA64", "takeTemp", "spillForCall", "selectScratchRegister", "parked"})
            CHECK(header.find(obsolete) == std::string::npos);
    }
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "calls_run_before_stack_reloads")
{
    for (const std::string target : {"a64", "x64"})
    {
        std::string call = lower("CALL", target);
        if (target == "a64")
        {
            REQUIRE(call.find("callProlog") != std::string::npos);
            CHECK(call.find("callProlog") < call.find("emitUpdateBase(build)"));
        }
        else
            CHECK(call.find("emitInstCall(") != std::string::npos);
        std::string fallback = lower("FORGLOOP_FALLBACK", target);
        size_t position = fallback.find("forgLoopNonTableFallback)");
        REQUIRE(position != std::string::npos);
        CHECK(fallback.find("emitUpdateBase(build)", position) != std::string::npos);
        // Builtins retain their handwritten native implementations (including modf's side effects).
        CHECK(lower("FASTCALL", target).find("emitBuiltin(") != std::string::npos);
    }
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "register_widths_and_guard_targets_are_preserved")
{
    std::string extract = lower("EXTRACT_VEC", "a64");
    CHECK(extract.find("build.dup_4s(castReg(KindA64::q, inst.regA64)") != std::string::npos);
    CHECK(extract.find("lowering.intOp(OP_B(inst)) == 0") != std::string::npos);
    std::string object = lower("CHECK_OBJECT_CLASS", "a64");
    CHECK(object.find("KindA64::x") != std::string::npos);
    CHECK(object.find("KindA64::w") == std::string::npos);
    CHECK(lower("STORE_INT", "x64").find("luauRegValueInt(") != std::string::npos);
    CHECK(lower("STORE_TAG", "a64").find("regOp(OP_B(inst))") != std::string::npos);
    CHECK(lower("STORE_TAG", "x64").find("memRegTagOp(OP_B(inst))") != std::string::npos);
    std::string guard = lower("CHECK_TAG", "x64");
    CHECK(guard.find("jumpOrAbortOnUndef") != std::string::npos);
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "a64_fallbacks_spill_before_native_calls")
{
    for (const char* command : {"FALLBACK_DUPCLOSURE", "FALLBACK_NEWOBJECT", "FALLBACK_NEWCLASSMEMBER", "FALLBACK_GETGLOBAL"})
    {
        std::string code = lower(command, "a64");
        REQUIRE(code.find("regs.spill(index)") != std::string::npos);
        REQUIRE(code.find("emitFallback(") != std::string::npos);
        CHECK(code.find("regs.spill(index)") < code.find("emitFallback("));
    }
    std::string vector = lower("NEW_VECTOR", "a64");
    CHECK(vector.find("regs.spill(") < vector.find("emitMoveDoubleArguments3("));
    CHECK(vector.find("emitMoveDoubleArguments3(") < vector.find("build.blr("));
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "native_allocation_and_instruction_idioms_are_explicit")
{
    CHECK(lower("ROUND_NUM", "a64").find("build.frinta(") != std::string::npos);
    CHECK(lower("ADD_INT", "x64").find("build.lea(") != std::string::npos);
    std::string division = lower("IDIV_INT64", "x64");
    CHECK(division.find("build.idiv(") != std::string::npos);
    CHECK(division.find("build.imul(") == std::string::npos);
    std::string call = lower("TABLE_LEN", "a64");
    CHECK(call.find("regs.takeReg(w0, index)") != std::string::npos);
    CHECK(call.find("regs.restore(") == std::string::npos);
    CHECK(lower("CMP_ANY", "a64").find("regs.restore(") != std::string::npos);
    CHECK(lower("JUMP", "a64").find("jumpOrFallthrough") != std::string::npos);
}

TEST_CASE_FIXTURE(DirectLoweringFixture, "ordinary_scheme_helpers_preserve_explicit_statement_order")
{
    eval(R"(
        (define (emit-ordered source)
          (gen:let ([captured (gen:method cpp:lowering :tempInt source)])
            (gen:build :mov (a64:reg :w0) captured)
            (gen:build :blr (a64:reg :x3))
            (gen:call :emitUpdateBase cpp:build)))
        (define-ircmd ORDERED (operands [source :int]) (class :effect)
          (lowering (emit-ordered source))))");
    std::string code = lower("ORDERED", "a64");
    CHECK(count(code, "lowering.tempInt(OP_A(inst))") == 1);
    CHECK(code.find("lowering.tempInt(") < code.find("build.mov("));
    CHECK(code.find("build.mov(") < code.find("build.blr("));
    CHECK(code.find("build.blr(") < code.find("emitUpdateBase(build)"));
}

TEST_SUITE_END();
