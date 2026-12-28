-- This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
print("testing that calls inlined by the compiler stay on the call stack")

-- The test runs at -O1 and -O2. The compiler inlines these calls only at -O2. The global `inlined` is true there.

-- an error raised by the VM lists every level between the failing line and the caller
do
    local function read_field(value)
        const field = value.field
        return field
    end

    local function middle(value)
        const field = read_field(value)
        return field
    end

    local function outer(value)
        const before = 1
        const field = middle(value)
        return field, before
    end

    const _, trace = xpcall(outer, debug.traceback, nil)
    assert(string.find(trace, "^[^\n]*:9: attempt to index nil[^\n]* with 'field'\n"), trace)
    assert(string.find(trace, ":9 function read_field\n[^\n]*:14 function middle\n[^\n]*:20 function outer\n"), trace)
end

-- the levels of `error` count inlined functions
do
    local function fail(level)
        error("failed", level)
    end

    local function middle(level)
        fail(level)
    end

    local function outer(level)
        middle(level)
    end

    for level, line in { 32, 36, 40 } do
        const ok, message = pcall(outer, level)
        assert(not ok and string.find(message, `:{line}: failed$`), message)
    end
end

-- debug.info names each level, and gives nil instead of a function whose call was inlined
do
    const functions = {}
    const names = {}

    local function who()
        for level = 2, 4 do
            const f, name = debug.info(level, "fn")
            functions[level] = f
            names[level] = name
        end
        return nil
    end

    local function inner()
        const result = who()
        return result
    end

    local function middle()
        const result = inner()
        return result
    end

    local function outer()
        const result = middle()
        return result
    end

    outer()
    assert(names[2] == "inner" and names[3] == "middle" and names[4] == "outer")
    if inlined then
        assert(next(functions) == nil)
    else
        assert(functions[2] == inner and functions[3] == middle and functions[4] == outer)
    end
end

-- the arguments of an inlined call and the code after the call belong to the caller
do
    local function add(a, b)
        return a + b
    end

    local function after(value)
        const sum = add(1, 2)
        return sum + value
    end

    local function argument(value)
        const sum = add(1, value.x)
        return sum
    end

    const _, own = xpcall(after, debug.traceback, nil)
    assert(string.find(own, "function after\n") and not string.find(own, "function add"), own)
    const _, passed = xpcall(argument, debug.traceback, nil)
    assert(string.find(passed, "function argument\n") and not string.find(passed, "function add"), passed)
    const _, inside = xpcall(after, debug.traceback, 1)
    assert(inside == 4)
    const _, added = xpcall(argument, debug.traceback, {})
    assert(string.find(added, "function add\n[^\n]*function argument\n"), added)
end

-- a function inlined at two calls or in an unrolled loop reports the line of the call that each copy replaced
do
    local function check(value)
        if value == 0 then
            error("zero", 2)
        end
        return value
    end

    local function twice(a, b)
        const first = check(a)
        const second = check(b)
        return first + second
    end

    local function unrolled(a)
        local sum = 0
        for i = 1, 3 do
            sum += check(a - i)
        end
        return sum
    end

    const _, first = pcall(twice, 0, 1)
    const _, second = pcall(twice, 1, 0)
    assert(string.find(first, ":123: zero$") and string.find(second, ":124: zero$"), first)
    for i = 1, 3 do
        const _, message = pcall(unrolled, i)
        assert(string.find(message, ":131: zero$"), message)
    end
end

return 'OK'
