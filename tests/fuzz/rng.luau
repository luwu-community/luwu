--[=[
    A seeded random number generator, so a seed always gives the same program.

    It's a linear congruential generator that uses the high bits of its state: the low bits of an LCG repeat with a
    short period, so `state % n` would pick from small ranges in a cycle.
]=]

export type Rng = {
    --- a number in [0, 1)
    number: (self: Rng) -> number,
    --- an integer in [low, high]
    int: (self: Rng, low: number, high: number) -> number,
    --- true with probability `p`
    chance: (self: Rng, p: number) -> boolean,
    --- a random element of a non-empty array
    pick: <T>(self: Rng, items: { T }) -> T,
    state: number,
}

const MODULUS = 2147483648

const Rng = {}
Rng.__index = Rng

function Rng.number(self: Rng): number
    self.state = (self.state * 1103515245 + 12345) % MODULUS
    return self.state / MODULUS
end

function Rng.int(self: Rng, low: number, high: number): number
    return low + math.floor(self:number() * (high - low + 1))
end

function Rng.chance(self: Rng, p: number): boolean
    return self:number() < p
end

function Rng.pick<T>(self: Rng, items: { T }): T
    assert(#items > 0, "pick from an empty array")
    return items[self:int(1, #items)]
end

--- A generator for `seed`. Nearby seeds give unrelated sequences.
local function new(seed: number): Rng
    const rng = setmetatable({ state = (seed * 2654435761 + 1) % MODULUS }, Rng) :: Rng
    -- the first outputs of an LCG follow the seed closely
    for _ = 1, 4 do
        rng:number()
    end
    return rng
end

return {
    new = new,
}
