-- This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
-- Luwu Math Extensions (rfcs/math-extensions.md)
print("testing math extensions")

local nan = 0 / 0
-- the largest finite number
local max = 2 ^ 1023 * (2 - 2 ^ -52)

local function isnan(x: number): boolean
    return x ~= x
end

-- a lookup the compiler can't fold, so the library's values are read too
local function member(name)
    return math[name]
end

do -- constants
    assert(math.inf == math.huge)
    assert(member("inf") == math.huge)
    assert(math.isinf(math.inf) and math.inf > 0)

    assert(math.epsilon == 2 ^ -52)
    assert(member("epsilon") == 2 ^ -52)
    assert(1 + math.epsilon > 1)
    assert(1 + math.epsilon / 2 == 1)

    assert(math.exactlimit == 2 ^ 53 - 1)
    assert(member("exactlimit") == 9007199254740991)
    assert(math.exactlimit + 1 == 2 ^ 53)
    -- 2^53 + 1 rounds to 2^53
    assert(math.exactlimit + 2 == 2 ^ 53)
    assert(-math.exactlimit - 1 == -(2 ^ 53))
end

do -- math.ulp
    assert(math.ulp(1) == math.epsilon)
    assert(math.ulp(-1) == math.epsilon)
    assert(math.ulp(2) == 2 ^ -51)
    assert(math.ulp(0.5) == 2 ^ -53)
    assert(math.ulp(1.5) == math.epsilon)
    assert(math.ulp(2 ^ 53) == 2)
    assert(math.ulp(1e17) == 16)
    assert(math.ulp(math.exactlimit) == 1)
    assert(math.ulp(1e9) == 2 ^ -23)

    -- zero gives the smallest subnormal, and subnormals are all that far apart
    assert(math.ulp(0) == 2 ^ -1074)
    assert(math.ulp(-0) == 2 ^ -1074)
    assert(math.ulp(2 ^ -1074) == 2 ^ -1074)
    assert(math.ulp(-(2 ^ -1074)) == 2 ^ -1074)
    assert(math.ulp(2 ^ -1030) == 2 ^ -1074)
    assert(math.ulp(2 ^ -1022) == 2 ^ -1074)
    assert(math.ulp(2 ^ -1021) == 2 ^ -1073)

    assert(math.ulp(math.inf) == math.inf)
    assert(math.ulp(-math.inf) == math.inf)
    assert(isnan(math.ulp(nan)))
    -- the next number after the largest finite one is infinity
    assert(math.ulp(max) == math.inf)
    assert(math.ulp(-max) == math.inf)
    assert(math.ulp(max / 2) == 2 ^ 970)

    -- the RFC's examples: 0.1 + 0.2 is one gap above 0.3, and a step under half the gap is lost
    assert((0.1 + 0.2) - 0.3 == math.ulp(0.3))
    assert(1e17 + 1 == 1e17)
    assert(1 < math.ulp(1e17) / 2)

    assert(not pcall(math.ulp))
    assert(not pcall(math.ulp, "one"))
    assert(not pcall(math.ulp, vector.one))
end

do -- math.isclose
    assert(0.1 + 0.2 ~= 0.3)
    assert(math.isclose(0.1 + 0.2, 0.3))
    assert(math.isclose(1, 1))
    assert(math.isclose(0, 0))
    assert(math.isclose(0, -0))
    assert(math.isclose(-5, -5.000000001))

    -- the default relative tolerance is 1e-9, of the larger value
    assert(math.isclose(1e10, 1e10 + 2e-6))
    assert(math.isclose(1e10, 1e10 + 9))
    assert(not math.isclose(1e10, 1e10 + 11))
    assert(not math.isclose(1, 1.000001))
    assert(math.isclose(1, 1.000001, 1e-5))
    assert(math.isclose(100, 101, 0.01))
    assert(math.isclose(101, 100, 0.01))
    assert(not math.isclose(100, 101.5, 0.01))
    assert(not math.isclose(101.5, 100, 0.01))
    assert(not math.isclose(1, -1))

    -- a zero relative tolerance only accepts equal values
    assert(not math.isclose(1, 1 + math.epsilon, 0))
    assert(math.isclose(1, 1, 0))

    -- near zero, only the absolute tolerance helps
    assert(not math.isclose(1e-20, 0))
    assert(math.isclose(1e-20, 0, nil, 1e-12))
    assert(math.isclose(0, -1e-20, 0, 1e-12))
    assert(not math.isclose(1e-11, 0, nil, 1e-12))
    assert(not math.isclose(2 ^ -1074, 0))
    assert(math.isclose(2 ^ -1074, 0, 0, 2 ^ -1074))
    assert(math.isclose(2 ^ -1074, 2 ^ -1073, 0.5))

    -- an infinity is only close to itself, whatever the tolerance
    assert(math.isclose(math.inf, math.inf))
    assert(math.isclose(-math.inf, -math.inf))
    assert(not math.isclose(math.inf, -math.inf))
    assert(not math.isclose(math.inf, max))
    assert(not math.isclose(max, math.inf))
    assert(not math.isclose(math.inf, 1, math.inf))
    assert(not math.isclose(1, -math.inf, 0, math.inf))

    -- NaN is close to nothing, itself included
    assert(not math.isclose(nan, nan))
    assert(not math.isclose(nan, 1))
    assert(not math.isclose(1, nan, math.inf, math.inf))
    assert(not math.isclose(nan, math.inf))

    -- the difference of the extremes overflows to infinity
    assert(not math.isclose(max, -max))
    assert(math.isclose(max, -max, 2))
    assert(math.isclose(max, max * (1 - 2 ^ -40)))

    -- a negative tolerance raises, even for equal values; a negative zero isn't negative
    local ok, err = pcall(math.isclose, 1, 2, -1)
    assert(not ok and string.find(err, "invalid argument #3 to 'isclose' ('rel' can't be negative)", 1, true))
    ok, err = pcall(math.isclose, 1, 1, nil, -1e-9)
    assert(not ok and string.find(err, "invalid argument #4 to 'isclose' ('abs' can't be negative)", 1, true))
    assert(not pcall(math.isclose, 1, 1, -math.inf))
    assert(pcall(math.isclose, 1, 1, -0, -0))

    assert(not pcall(math.isclose, 1))
    assert(not pcall(math.isclose, 1, "two"))
    assert(not pcall(math.isclose, 1, 2, "rel"))
end

do -- vector.ulp
    local double = vector.ulp(vector.one).x == math.epsilon
    -- a component's gap at 1, and the smallest subnormal at its width
    local unit = if double then 2 ^ -52 else 2 ^ -23
    local smallest = if double then 2 ^ -1074 else 2 ^ -149

    local gaps = vector.ulp(vector.create(1, -1, 0))
    assert(gaps.x == unit and gaps.y == unit and gaps.z == smallest)

    gaps = vector.ulp(vector.create(2, 0.5, -0))
    assert(gaps.x == unit * 2 and gaps.y == unit / 2 and gaps.z == smallest)

    -- the RFC's ISS orbit and Earth's distance from the Sun, in metres
    gaps = vector.ulp(vector.create(6771000, 149597870700, 0))
    assert(gaps.x == (if double then 2 ^ -30 else 0.5))
    assert(gaps.y == (if double then 2 ^ -15 else 16384))

    gaps = vector.ulp(vector.create(math.inf, -math.inf, nan))
    assert(gaps.x == math.inf and gaps.y == math.inf and isnan(gaps.z))

    -- past a component's largest finite value, the next one is infinity
    local largest = if double then max else 2 ^ 127 * (2 - 2 ^ -23)
    gaps = vector.ulp(vector.create(largest, -largest, smallest))
    assert(gaps.x == math.inf and gaps.y == math.inf and gaps.z == smallest)

    assert(not pcall(vector.ulp))
    assert(not pcall(vector.ulp, 1))
end

return "OK"
