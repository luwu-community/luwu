// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/AssemblyBuilderWasm.h"

#include "Luau/CodeGenCommon.h"
#include "Luau/LogBuilder.h"
#include "Luau/StringUtils.h"

#include <stdarg.h>
#include <string.h>

namespace Luau
{
namespace CodeGen
{
namespace Wasm
{

const char* toString(WasmType type)
{
    switch (type)
    {
    case WasmType::I32:
        return "i32";
    case WasmType::I64:
        return "i64";
    case WasmType::F32:
        return "f32";
    case WasmType::F64:
        return "f64";
    case WasmType::V128:
        return "v128";
    }

    return "?";
}

static void appendU32(std::vector<uint8_t>& out, uint32_t value)
{
    do
    {
        uint8_t byte = value & 0x7f;
        value >>= 7;

        if (value != 0)
            byte |= 0x80;

        out.push_back(byte);
    } while (value != 0);
}

static void appendS64(std::vector<uint8_t>& out, int64_t value)
{
    bool more = true;

    while (more)
    {
        uint8_t byte = value & 0x7f;
        value >>= 7; // arithmetic shift

        if ((value == 0 && (byte & 0x40) == 0) || (value == -1 && (byte & 0x40) != 0))
            more = false;
        else
            byte |= 0x80;

        out.push_back(byte);
    }
}

static void appendName(std::vector<uint8_t>& out, const std::string& name)
{
    appendU32(out, uint32_t(name.size()));
    out.insert(out.end(), name.begin(), name.end());
}

static void appendSection(std::vector<uint8_t>& out, uint8_t id, const std::vector<uint8_t>& contents)
{
    out.push_back(id);
    appendU32(out, uint32_t(contents.size()));
    out.insert(out.end(), contents.begin(), contents.end());
}

AssemblyBuilderWasm::AssemblyBuilderWasm(LogBuilder* logger)
    : logger(logger)
{
}

uint32_t AssemblyBuilderWasm::typeIndex(std::initializer_list<WasmType> params, std::initializer_list<WasmType> results)
{
    return typeIndexOf(std::vector<WasmType>(params), std::vector<WasmType>(results));
}

uint32_t AssemblyBuilderWasm::typeIndexOf(const std::vector<WasmType>& params, const std::vector<WasmType>& results)
{
    for (size_t i = 0; i < types.size(); ++i)
    {
        if (types[i].params == params && types[i].results == results)
            return uint32_t(i);
    }

    types.push_back({params, results});
    return uint32_t(types.size() - 1);
}

uint32_t AssemblyBuilderWasm::importFunction(const std::string& module, const std::string& name, uint32_t type)
{
    CODEGEN_ASSERT(functions.empty() && !current);
    CODEGEN_ASSERT(type < types.size());

    functionImports.push_back({module, name, type});

    if (logger)
        logger->formatAppend("(import \"%s\" \"%s\" (func $%s (; %u ;)))\n", module.c_str(), name.c_str(), name.c_str(), unsigned(functionImports.size() - 1));

    return uint32_t(functionImports.size() - 1);
}

const std::string& AssemblyBuilderWasm::functionName(uint32_t function) const
{
    if (function < functionImports.size())
        return functionImports[function].name;

    return functions[function - functionImports.size()].name;
}

uint32_t AssemblyBuilderWasm::beginFunction(uint32_t type, const std::string& name, bool exported)
{
    CODEGEN_ASSERT(!current);
    CODEGEN_ASSERT(type < types.size());

    functions.push_back(Function{type, name, exported, {}, {}});
    current = &functions.back();
    constructs.clear();

    if (logger)
    {
        const FunctionType& ft = types[type];
        std::string signature;

        for (size_t i = 0; i < ft.params.size(); ++i)
            Luau::formatAppend(signature, " (param $p%u %s)", unsigned(i), toString(ft.params[i]));

        for (WasmType result : ft.results)
            Luau::formatAppend(signature, " (result %s)", toString(result));

        logger->formatAppend("(func $%s (; %u ;)%s\n", name.c_str(), unsigned(functionImports.size() + functions.size() - 1), signature.c_str());
    }

    return uint32_t(functionImports.size() + functions.size() - 1);
}

void AssemblyBuilderWasm::endFunction()
{
    CODEGEN_ASSERT(current);
    CODEGEN_ASSERT(constructs.empty());

    current->body.push_back(0x0b); // end

    if (logger)
        logger->formatAppend(")\n");

    bodyBytes += uint32_t(current->body.size());
    current = nullptr;
}

void AssemblyBuilderWasm::abandonFunction()
{
    CODEGEN_ASSERT(current);
    functions.pop_back();
    current = nullptr;
    constructs.clear();

    if (logger)
        logger->formatAppend("  ;; abandoned\n)\n");
}

void AssemblyBuilderWasm::abandonFunctionsFrom(uint32_t firstIndex)
{
    CODEGEN_ASSERT(firstIndex >= functionImports.size() && firstIndex - functionImports.size() <= functions.size());
    size_t first = firstIndex - functionImports.size();

    for (size_t i = first; i < functions.size(); ++i)
    {
        if (&functions[i] != current)
            bodyBytes -= uint32_t(functions[i].body.size());
    }

    functions.resize(first);
    current = nullptr;
    constructs.clear();

    if (logger)
        logger->formatAppend("  ;; abandoned the functions from %u on\n", unsigned(firstIndex));
}

WasmLocal AssemblyBuilderWasm::param(uint32_t i) const
{
    CODEGEN_ASSERT(current);
    const FunctionType& ft = types[current->type];
    CODEGEN_ASSERT(i < ft.params.size());
    return WasmLocal{i, ft.params[i]};
}

WasmLocal AssemblyBuilderWasm::addLocal(WasmType type, const char* name)
{
    CODEGEN_ASSERT(current);

    uint32_t index = uint32_t(types[current->type].params.size() + current->locals.size());
    current->locals.push_back(type);

    if (logger)
    {
        if (name)
            logger->formatAppend("  (local $l%u %s) ;; %s\n", index, toString(type), name);
        else
            logger->formatAppend("  (local $l%u %s)\n", index, toString(type));
    }

    return WasmLocal{index, type};
}

uint32_t AssemblyBuilderWasm::functionCount() const
{
    return uint32_t(functionImports.size() + functions.size());
}

uint32_t AssemblyBuilderWasm::localCount() const
{
    CODEGEN_ASSERT(current);
    return uint32_t(current->locals.size());
}

uint32_t AssemblyBuilderWasm::bodySize() const
{
    return bodyBytes;
}

void AssemblyBuilderWasm::log(const char* format, ...)
{
    if (!logger)
        return;

    std::string indent(2 + 2 * constructs.size(), ' ');
    logger->formatAppend("%s", indent.c_str());

    va_list args;
    va_start(args, format);
    Luau::vformatAppend(logger->text, format, args);
    va_end(args);

    logger->formatAppend("\n");
}

std::string AssemblyBuilderWasm::localName(WasmLocal local) const
{
    CODEGEN_ASSERT(current);
    return Luau::format("$%c%u", local.index < types[current->type].params.size() ? 'p' : 'l', local.index);
}

void AssemblyBuilderWasm::place(uint8_t byte)
{
    CODEGEN_ASSERT(current);
    current->body.push_back(byte);
}

void AssemblyBuilderWasm::placeU32(uint32_t value)
{
    appendU32(current->body, value);
}

void AssemblyBuilderWasm::placeS32(int32_t value)
{
    appendS64(current->body, value);
}

void AssemblyBuilderWasm::placeS64(int64_t value)
{
    appendS64(current->body, value);
}

void AssemblyBuilderWasm::placeMemArg(uint32_t align, uint32_t offset)
{
    placeU32(align);
    placeU32(offset);
}

void AssemblyBuilderWasm::placeSimple(uint8_t opcode, const char* text)
{
    place(opcode);
    instructionCount++;
    log("%s", text);
}

void AssemblyBuilderWasm::placeMemory(uint8_t opcode, const char* text, uint32_t align, uint32_t offset)
{
    place(opcode);
    placeMemArg(align, offset);
    instructionCount++;

    if (offset)
        log("%s offset=%u", text, offset);
    else
        log("%s", text);
}

WasmLabel AssemblyBuilderWasm::open(uint8_t opcode, const char* text, bool isIf)
{
    place(opcode);
    place(0x40); // blocktype: no values
    instructionCount++;

    WasmLabel label{nextLabelId++};
    log("%s $L%u", text, label.id);
    constructs.push_back({label.id, isIf});
    return label;
}

WasmLabel AssemblyBuilderWasm::block()
{
    return open(0x02, "block", false);
}

WasmLabel AssemblyBuilderWasm::loop()
{
    return open(0x03, "loop", false);
}

WasmLabel AssemblyBuilderWasm::if_()
{
    return open(0x04, "if", true);
}

void AssemblyBuilderWasm::else_()
{
    CODEGEN_ASSERT(!constructs.empty() && constructs.back().isIf);
    place(0x05);
    constructs.back().isIf = false; // a second else isn't allowed

    if (logger)
    {
        std::string indent(2 * constructs.size(), ' ');
        logger->formatAppend("%selse\n", indent.c_str());
    }
}

void AssemblyBuilderWasm::end()
{
    CODEGEN_ASSERT(!constructs.empty());
    constructs.pop_back();
    place(0x0b);
    log("end");
}

uint32_t AssemblyBuilderWasm::depthOf(WasmLabel target) const
{
    for (size_t i = constructs.size(); i > 0; --i)
    {
        if (constructs[i - 1].labelId == target.id)
            return uint32_t(constructs.size() - i);
    }

    CODEGEN_ASSERT(!"Branch target isn't an open construct");
    return 0;
}

void AssemblyBuilderWasm::br(WasmLabel target)
{
    place(0x0c);
    placeU32(depthOf(target));
    instructionCount++;
    log("br $L%u", target.id);
}

void AssemblyBuilderWasm::br_if(WasmLabel target)
{
    place(0x0d);
    placeU32(depthOf(target));
    instructionCount++;
    log("br_if $L%u", target.id);
}

void AssemblyBuilderWasm::br_table(const std::vector<WasmLabel>& targets, WasmLabel otherwise)
{
    place(0x0e);
    placeU32(uint32_t(targets.size()));

    for (WasmLabel target : targets)
        placeU32(depthOf(target));

    placeU32(depthOf(otherwise));
    instructionCount++;

    if (logger)
    {
        std::string text = "br_table";

        for (WasmLabel target : targets)
            Luau::formatAppend(text, " $L%u", target.id);

        Luau::formatAppend(text, " $L%u", otherwise.id);
        log("%s", text.c_str());
    }
}

uint32_t AssemblyBuilderWasm::controlDepth() const
{
    return uint32_t(constructs.size());
}

void AssemblyBuilderWasm::call(uint32_t function)
{
    place(0x10);
    placeU32(function);
    instructionCount++;

    if (function < functionCount())
        log("call $%s", functionName(function).c_str());
    else
        log("call %u", function);
}

void AssemblyBuilderWasm::return_call(uint32_t function)
{
    CODEGEN_ASSERT(tailCalls);

    place(0x12);
    placeU32(function);
    instructionCount++;

    if (function < functionCount())
        log("return_call $%s", functionName(function).c_str());
    else
        log("return_call %u", function);
}

void AssemblyBuilderWasm::call_indirect(uint32_t type)
{
    place(0x11);
    placeU32(type);
    placeU32(0); // table 0
    instructionCount++;

    if (logger)
    {
        const FunctionType& ft = types[type];
        std::string text = "call_indirect (type";

        for (WasmType param : ft.params)
            Luau::formatAppend(text, " %s", toString(param));

        text += " ->";

        for (WasmType result : ft.results)
            Luau::formatAppend(text, " %s", toString(result));

        text += ")";
        log("%s", text.c_str());
    }
}

void AssemblyBuilderWasm::local_get(WasmLocal local)
{
    CODEGEN_ASSERT(local.valid());
    place(0x20);
    placeU32(local.index);
    instructionCount++;

    if (logger)
        log("local.get %s", localName(local).c_str());
}

void AssemblyBuilderWasm::local_set(WasmLocal local)
{
    CODEGEN_ASSERT(local.valid());
    place(0x21);
    placeU32(local.index);
    instructionCount++;

    if (logger)
        log("local.set %s", localName(local).c_str());
}

void AssemblyBuilderWasm::local_tee(WasmLocal local)
{
    CODEGEN_ASSERT(local.valid());
    place(0x22);
    placeU32(local.index);
    instructionCount++;

    if (logger)
        log("local.tee %s", localName(local).c_str());
}

void AssemblyBuilderWasm::i32_const(int32_t value)
{
    place(0x41);
    placeS32(value);
    instructionCount++;
    log("i32.const %d", value);
}

void AssemblyBuilderWasm::i64_const(int64_t value)
{
    place(0x42);
    placeS64(value);
    instructionCount++;
    log("i64.const %lld", (long long)value);
}

void AssemblyBuilderWasm::f32_const(float value)
{
    place(0x43);
    uint8_t bytes[4];
    memcpy(bytes, &value, 4);

    for (uint8_t byte : bytes)
        place(byte);

    instructionCount++;
    log("f32.const %.9g", value);
}

void AssemblyBuilderWasm::f64_const(double value)
{
    place(0x44);
    uint8_t bytes[8];
    memcpy(bytes, &value, 8);

    for (uint8_t byte : bytes)
        place(byte);

    instructionCount++;
    log("f64.const %.17g", value);
}

#define LUAU_WASM_DEFINE_SIMPLE(name, text, opcode) \
    void AssemblyBuilderWasm::name() \
    { \
        placeSimple(opcode, text); \
    }
LUAU_WASM_SIMPLE_OPS(LUAU_WASM_DEFINE_SIMPLE)
#undef LUAU_WASM_DEFINE_SIMPLE

#define LUAU_WASM_DEFINE_SAT(name, text, subop) \
    void AssemblyBuilderWasm::name() \
    { \
        place(0xfc); \
        placeU32(subop); \
        instructionCount++; \
        log("%s", text); \
    }
LUAU_WASM_SAT_OPS(LUAU_WASM_DEFINE_SAT)
#undef LUAU_WASM_DEFINE_SAT

#define LUAU_WASM_DEFINE_SIMD(name, text, subop) \
    void AssemblyBuilderWasm::name() \
    { \
        place(0xfd); \
        placeU32(subop); \
        instructionCount++; \
        log("%s", text); \
    }
LUAU_WASM_SIMD_OPS(LUAU_WASM_DEFINE_SIMD)
#undef LUAU_WASM_DEFINE_SIMD

#define LUAU_WASM_DEFINE_LANE(name, text, subop, lanes) \
    void AssemblyBuilderWasm::name(uint8_t lane) \
    { \
        CODEGEN_ASSERT(lane < lanes); \
        place(0xfd); \
        placeU32(subop); \
        place(lane); \
        instructionCount++; \
        log("%s %u", text, unsigned(lane)); \
    }
LUAU_WASM_LANE_OPS(LUAU_WASM_DEFINE_LANE)
#undef LUAU_WASM_DEFINE_LANE

#define LUAU_WASM_DEFINE_MEMORY(name, text, opcode, align) \
    void AssemblyBuilderWasm::name(uint32_t offset) \
    { \
        placeMemory(opcode, text, align, offset); \
    }
LUAU_WASM_MEMORY_OPS(LUAU_WASM_DEFINE_MEMORY)
#undef LUAU_WASM_DEFINE_MEMORY

void AssemblyBuilderWasm::v128_load(uint32_t offset)
{
    place(0xfd);
    placeU32(0x00);
    placeMemArg(3, offset); // TValues are 8-byte aligned
    instructionCount++;
    log("v128.load offset=%u", offset);
}

void AssemblyBuilderWasm::v128_store(uint32_t offset)
{
    place(0xfd);
    placeU32(0x0b);
    placeMemArg(3, offset);
    instructionCount++;
    log("v128.store offset=%u", offset);
}

void AssemblyBuilderWasm::i32x4_extract_lane(uint8_t lane)
{
    CODEGEN_ASSERT(lane < 4);
    place(0xfd);
    placeU32(0x1b);
    place(lane);
    instructionCount++;
    log("i32x4.extract_lane %u", unsigned(lane));
}

void AssemblyBuilderWasm::comment(const char* text)
{
    log(";; %s", text);
}

bool AssemblyBuilderWasm::finalize()
{
    if (current || !constructs.empty())
        return false;

    code.clear();
    static const uint8_t header[] = {0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00};
    code.insert(code.end(), header, header + sizeof(header));

    // Types
    std::vector<uint8_t> section;
    appendU32(section, uint32_t(types.size()));

    for (const FunctionType& type : types)
    {
        section.push_back(0x60);
        appendU32(section, uint32_t(type.params.size()));

        for (WasmType param : type.params)
            section.push_back(uint8_t(param));

        appendU32(section, uint32_t(type.results.size()));

        for (WasmType result : type.results)
            section.push_back(uint8_t(result));
    }

    appendSection(code, 1, section);

    // Imports: the functions, then the host's memory and function table
    section.clear();
    appendU32(section, uint32_t(functionImports.size() + 2));

    for (const FunctionImport& import : functionImports)
    {
        appendName(section, import.module);
        appendName(section, import.name);
        section.push_back(0x00); // function
        appendU32(section, import.type);
    }

    appendName(section, "env");
    appendName(section, "memory");
    section.push_back(0x02); // memory
    section.push_back(0x00); // limits: min only
    appendU32(section, 0);
    appendName(section, "env");
    appendName(section, "table");
    section.push_back(0x01); // table
    section.push_back(0x70); // funcref
    section.push_back(0x00);
    appendU32(section, 0);
    appendSection(code, 2, section);

    // Functions
    section.clear();
    appendU32(section, uint32_t(functions.size()));

    for (const Function& function : functions)
        appendU32(section, function.type);

    appendSection(code, 3, section);

    // Exports, in function order
    section.clear();
    uint32_t exportCount = 0;

    for (const Function& function : functions)
        exportCount += function.exported;

    appendU32(section, exportCount);

    for (size_t i = 0; i < functions.size(); ++i)
    {
        if (!functions[i].exported)
            continue;

        appendName(section, functions[i].name);
        section.push_back(0x00); // function
        appendU32(section, uint32_t(functionImports.size() + i));
    }

    appendSection(code, 7, section);

    // Code
    section.clear();
    appendU32(section, uint32_t(functions.size()));

    for (const Function& function : functions)
    {
        std::vector<uint8_t> entry;

        // Locals, run-length encoded by type
        std::vector<std::pair<uint32_t, WasmType>> runs;

        for (WasmType type : function.locals)
        {
            if (!runs.empty() && runs.back().second == type)
                runs.back().first++;
            else
                runs.push_back({1, type});
        }

        appendU32(entry, uint32_t(runs.size()));

        for (auto [count, type] : runs)
        {
            appendU32(entry, count);
            entry.push_back(uint8_t(type));
        }

        entry.insert(entry.end(), function.body.begin(), function.body.end());

        appendU32(section, uint32_t(entry.size()));
        section.insert(section.end(), entry.begin(), entry.end());
    }

    appendSection(code, 10, section);

    return true;
}

uint32_t AssemblyBuilderWasm::getCodeSize() const
{
    if (!code.empty())
        return uint32_t(code.size());

    return bodyBytes + (current ? uint32_t(current->body.size()) : 0);
}

unsigned AssemblyBuilderWasm::getInstructionCount() const
{
    return instructionCount;
}

} // namespace Wasm
} // namespace CodeGen
} // namespace Luau
