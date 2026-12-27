# bigint impl

Inspired by v8: https://chromium.googlesource.com/v8/v8.git/+/refs/heads/main/src/bigint/ (chefs kiss to them),

## Digit / RWDigit

The Digit abstraction enables for the actual algorithms to be separate from the internal low-level GC logic hence allowing for the actual VM layer (`lbigint`) to handle all the alloc/packing separately from the actual algorithms for bigint. This also means that the entire implementation should be more or less scoped to the `bigint` folder.

The one link back to the VM is `Interrupter` in `Digits.h`. Long operations use it to call the embedder's interrupt callback. The callback can run
the garbage collector. `lbigint` therefore puts every heap integer allocated by an interruptible operation on the Luau stack before calling back.

## Impl Notes

- All bigints are internally stored as a array of unsigned 64-bit 'limbs' with the lowest limb first. This enables for operations like
  Add/Sub/Mul to operate directly on 64-bit chunks instead of digit by digit. DivMod works on 32-bit halves of the limbs.
- The sign is stored separately from the limbs. Functions ending in `Abs` ignore signs.

## Add

Same long addition algorithm everyone is taught in school (add column-by-column, carry overflows to next and keep going), but on `uint64_t`
'limbs'. After figuring out the max size between the two numbers, we can just do the same right to left column wise addition but with limbs, using
the overflow to determine carries. Fairly straightforward (enough) algorithm

When the signs differ, `Add` subtracts the smaller absolute value from the larger one and returns the sign of the larger one.

## Sub

`SubAbs` is long subtraction on limbs with a borrow instead of a carry. The first number must be at least as large as the second. `Sub` compares
the absolute values and swaps them when necessary. When the signs differ, `Sub` adds the absolute values instead.

## Mul

Long multiplication: every limb of one number is multiplied by every limb of the other. Multiplying N limbs by M limbs takes O(N * M) time.

## DivMod

Division uses Knuth's long division (The Art of Computer Programming, volume 2, 4.3.1, algorithm D). Like division on paper, it finds the
quotient one digit at a time from the top. A digit is a 32-bit half of a limb because the product of two such digits fits in a `uint64_t`.
Each quotient digit is estimated from the top digits of the dividend and the divisor. Shifting both numbers left until the divisor's top bit
is set keeps the estimate at most 2 too large.

Dividing N limbs by M limbs takes O((N - M + 1) * M) time.

## ToString

The naive ToString algorithm on a bigint looks like this:

1. Divide by 10 (O(N) time for N limbs)
2. Remainder of each division step is next decimal digit
3. Keep doing this from right to left

Unfortunately, this is slow as it takes O(num digits) divisions. To solve this, we can instead divide by `10**19` (largest power of 10 that fits in
a `uint64_t`). Because the remainder also fits in a `uint64_t`, we can just directly pull out 19 decimal digits at a time instead of 1 at a time.

Note that dividing by 10^19 and extracting 19 digits at a time means that we perform 19 times less bigint divisions on average (num digits / 19).
The whole conversion still takes O(N^2) time.

Finally, we pad every chunk except the most significant one with leading zeros to 19 digits. For example, `10**19 + 5` splits into the chunks `1` and
`5`. Padding the `5` to `0000000000000000005` gives `10000000000000000005`.

`ToString16` writes hexadecimal and needs no division because each limb is exactly 16 hex digits.

## FromString

The naive `FromString` algorithm is effectively the exact opposite/'inverse' of ToString and performs the following steps:

1. Multiply by 10
2. Add the value of next char
3. Keep doing this from left to right

Like with ToString, this takes O(num digits) multiplications of O(N) time each. We can once again solve this by batching our FromString into
blocks of 19 characters (for the same reasoning as ToString dividing by `10**19`) which we can then convert into a 64 bit chunk (`chunk_val`).
Finally, we can then merge the 64-bit chunk into the in-creation bigint and keep going.

Note that using chunks of 19 digits at a time means that we perform 19 times less bigint multiplications on average (num digits / 19). Parsing still
takes O(N^2) time.
