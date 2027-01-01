# Inherited Luau RFCs

Luwu accepts valid Luau code from upstream Luau (luau-lang/luau) up to and including **0.730**. As a result we inherit all RFCs accepted into [luau-lang/rfcs](https://github.com/luau-lang/rfcs) by 2026-07-17.

RFCs accepted upstream after 0.730 are **not** covered by Luwu's compatibility guarantee.

This page lists which RFCs from Luau we implement, don't implement, and ones we modify or replace. This list snapshots luau-lang/rfcs commit [`c03475e`](https://github.com/luau-lang/rfcs/tree/c03475e9e3ca53ceb3449296882a4edb75a7ca38), the last commit before Luau 0.730 was published.

Dates are when each RFC was merged into luau-lang/rfcs. RFCs from before that repository existed keep the dates of their original commits in luau-lang/luau.

## Replaced in Luwu (2)

| RFC | Accepted | Notes |
| --- | --- | --- |
| [Classes](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-classes.md) | 2026-04-27 | Luwu builds upon this original `Classes!` RFC but significantly diverges from upstream's planned implementation that includes inheritance and inheritance constructor semantics. Our classes RFC lives at [classes.md](./classes.md). |
| [An official mascot for Luau](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/luau-mascot.md) | 2024-06-04 | Luwu's mascot is Nyla; her design will be proposed in a future RFC. |

## Adapted from unmerged upstream proposals (1)

RFCs still open at luau-lang/rfcs that we adopted and amended. Per [README.md](./README.md), an
unmerged upstream PR implemented here gets its own Luwu RFC recording the original author.

| RFC | Proposed | Notes |
| --- | --- | --- |
| [Allow attributes to be used on types, variables, fields, and classes](https://github.com/luau-lang/rfcs/pull/147) | Open | By [@gaymeowing](https://github.com/gaymeowing) (quaywinn), used and adapted with her permission. Our version lives at [attributes-for-types-variables-fields-classes.md](./attributes-for-types-variables-fields-classes.md): it keeps parameterized attributes in the bracketed `@[...]` form (the bare form the draft uses is ambiguous), adds attributes on function and primary-constructor parameters, and specifies the per-position registry the upstream draft leaves open. Behind `LuwuAttributesEverywhere`. |

## To be replaced in Luwu (4)

We plan on improving, adapting, or superseding these RFCs with our own design.

| RFC | Accepted | Notes |
| --- | --- | --- |
| [Export by Value](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/export-keyword.md) | 2026-04-27 | Implemented in Luwu; will need optimization fixes and redesign around `import` and cyclic imports. |
| [64-bit Integer Type](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/type-long-integer.md) | 2026-02-12 | This feature is in limbo upstream and according to the Luau team, since it was never enabled in Roblox (only enabled by default in the OSS release of Luau), it was never 'released' and not subject to their backwards-compatibility promise. Luwu is working on an alternative implementation with an actual distinction between signed/unsigned, arithmetic operators, bigints, and more. |
| [Key destructuring (`local {.a, .b} = t`)](https://github.com/luau-lang/rfcs/blob/364425c5185166a2f0fc1b97e1e7b6924d0c241d/docs/syntax-key-destructuring.md) | 2024-05-20 | Reverted; never implemented by Luau. |
| [Safe navigation postfix operator `?`](https://github.com/luau-lang/rfcs/blob/1ddb4755189f4a7399a293f009e80ad7c978e714/docs/syntax-safe-navigation-operator.md) | 2021-12-20 | Reverted; never implemented by Luau. |

## Accepted but not implemented in Luwu (2)

No `Status: Implemented` marker upstream and no implementation found in our source code.

| RFC | Accepted | Notes |
| --- | --- | --- |
| [Relax the recursive type restriction](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/relax-recursive-type-restriction.md) | 2025-03-05 | |
| [Expanded Subtyping for Generic Function Types](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/generic-function-subtyping.md) | 2022-09-19 | |

## Reverted by Luau (5)

RFCs Luau accepted and later withdrew. We may replace some of these with our own (see [To be replaced in Luwu](#to-be-replaced-in-luwu-4)).

| RFC | Accepted | Reverted | Notes |
| --- | --- | --- | --- |
| [Key destructuring (`local {.a, .b} = t`)](https://github.com/luau-lang/rfcs/blob/364425c5185166a2f0fc1b97e1e7b6924d0c241d/docs/syntax-key-destructuring.md) | 2024-05-20 | 2024-06-14 | Unaccepted and removed from luau-lang/rfcs ([`7ad9975`](https://github.com/luau-lang/rfcs/commit/7ad9975637246de77a11c66270b144aa94bf79ec)). |
| [Shared self types](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/shared-self-types.md) | 2024-01-23 | 2026-04-08 | Still listed at the snapshot, but withdrawn on the unmerged `no-shared-self-types` branch ([`6f2e60d`](https://github.com/luau-lang/rfcs/commit/6f2e60d): "We will not be implementing shared self types"). |
| [Safe navigation postfix operator `?`](https://github.com/luau-lang/rfcs/blob/1ddb4755189f4a7399a293f009e80ad7c978e714/docs/syntax-safe-navigation-operator.md) | 2021-12-20 | 2022-06-09 | Withdrawn by "Do not implement safe navigation operator" ([`ea9bd25`](https://github.com/luau-lang/rfcs/commit/ea9bd25c5367d4516dd4a3a5403d3b6637d4f8ad)). |
| [nil-forgiving postfix operator `!`](https://github.com/luau-lang/rfcs/blob/492d422346393ecf990b75855ac5d6288f3d3363/docs/syntax-nil-forgiving-operator.md) | 2021-06-23 | 2022-03-24 | Withdrawn by "Do not implement non-nil postfix `!` operator" ([`26971fb`](https://github.com/luau-lang/rfcs/commit/26971fb08e5a77e950fc4262a1c7a358baf0d504)). |
| [Allow method call on string literals](https://github.com/luau-lang/rfcs/blob/f10b39b00b41d49bf00af928b647ab6ea06bf49d/docs/syntax-method-call-on-string-literals.md) | 2021-05-17 | 2021-11-12 | Withdrawn by "Do not allow method call on string literals" ([`a607a9f`](https://github.com/luau-lang/rfcs/commit/a607a9f98dfbd67ba32269d95046612773e5ea01)). |

## Policy, non-feature and abandoned (4)

| RFC | Accepted | Notes |
| --- | --- | --- |
| [No support for user inlining (yet)](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/function-inlining.md) | 2024-08-06 | Decision *not* to support user-controlled inlining. We allow turning inlining *off*: see [noinline-attribute.md](./noinline-attribute.md). An experimental `@[inline(reason)]` behind `DebugLuwuEncourageInline` asks for more inlining. |
| [Reserve dollar sign (`$`) to be forever unused](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/reserve-dollar-sign.md) | 2024-06-25 | Reserves `$`; nothing to implement. |
| [Disallow `name T` and `name(T)` in future syntactic extensions for type annotations](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/disallow-proposals-leading-to-ambiguity-in-grammar.md) | 2022-07-28 | Grammar policy for future syntax. |
| [Lower Bounds Calculation](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/lower-bounds-calculation.md) | 2022-03-29 | Marked upstream as abandoned in favor of local type inference. |

## Implemented in Luwu (80)

Rows without notes are marked `**Status**: Implemented` in luau-lang/rfcs as of the snapshot. Rows with notes had no such marker upstream, usually because the feature was still behind a flag at 0.730; the note says where the implementation lives here. Flags named below are Luau fast flags and default to off.

| RFC | Accepted | Notes |
| --- | --- | --- |
| [Support Cyclic Imports](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/support-for-cyclic-requires.md) | 2026-06-02 | Behind `LuauCyclicRequireShortCircuit`. |
| [Export by Value](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/export-keyword.md) | 2026-04-27 | Behind `LuauExportValueSyntax` (parsing) and `LuauExportValueTypecheck` (type checking). |
| [Const Keyword](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/const-keyword.md) | 2026-02-24 | `const` locals parse unconditionally. |
| [64-bit Integer Type](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/type-long-integer.md) | 2026-02-12 | Behind `LuauIntegerType2`. |
| [Math constants](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/math-constants.md) | 2026-02-11 | `math.e`, `math.phi`, `math.sqrt2`, `math.tau` and `math.nan` are always registered. |
| [math.isnan, math.isinf and math.isfinite for Math Library](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/math-isnan-isfinite-isinf.md) | 2025-11-03 | |
| [Support Luau-syntax configuration files](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/config-luauconfig.md) | 2025-10-22 | |
| [`extern` tag in User-Defined Type Functions.](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/udtf-is-extern.md) | 2025-08-21 | The UDTF tag for extern types is `"extern"`. |
| [vector.lerp](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/function-vector-lerp.md) | 2025-08-14 | |
| [types.optional](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/types-library-optional.md) | 2025-04-25 | |
| [Abstract module paths and `init.luau`](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/abstract-module-paths-and-init-dot-luau.md) | 2025-04-08 | |
| [type:issubtypeof](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/method-type-issubtypeof.md) | 2025-04-02 | Behind `LuauUdtfTypeIsSubtypeOf`. |
| [Negation types](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/negation-types.md) | 2025-02-24 | Behind `DebugLuwuNegationTypes`. Upstream has no release with the syntax. Based on two open upstream pull requests: [#2196](https://github.com/luau-lang/luau/pull/2196) by 5-erin (the parser, the type resolution, and most tests) and [#2242](https://github.com/luau-lang/luau/pull/2242) by alexmccord (the AST encoder). |
| [Explicit type parameter instantiation](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/explicit-type-parameter-instantiation.md) | 2025-02-21 | |
| [Metatable Type Functions](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/metatable-type-functions.md) | 2025-02-04 | |
| [Support for Generic Types and Packs in User-Defined Type Functions](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/support-for-generic-function-types-in-user-defined-type-functions.md) | 2025-01-08 | |
| [math.lerp](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/function-math-lerp.md) | 2025-01-07 | |
| [buffer.readbits/writebits](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/function-buffer-bits.md) | 2024-12-13 | |
| [2-component vector constructor](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/vector-library-vector2-constructor.md) | 2024-12-09 | |
| [Support for thread and buffer Types in User-Defined Type Functions](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/support-for-thread-and-buffer-types-in-user-defined-type-functions.md) | 2024-12-03 | |
| [math.map](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/function-math-map.md) | 2024-10-16 | |
| [Amended Require Syntax and Resolution Semantics](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/amended-require-resolution.md) | 2024-09-25 | |
| [Vector library](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/vector-library.md) | 2024-09-11 | |
| [User-Defined Type Functions](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/user-defined-type-functions.md) | 2024-08-28 | |
| [Deprecated Attribute for Functions](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-attribute-functions-deprecated.md) | 2024-08-06 | |
| [`rawget` type function](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/rawget-type-operator.md) | 2024-06-20 | |
| [`index` type function](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/index-type-operator.md) | 2024-06-10 | |
| [Native Attribute for Functions](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-attribute-functions-native.md) | 2024-06-10 | |
| [Function Attribute Parameters](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-attributes-functions-parameters.md) | 2024-05-30 | |
| [Attributes (for Functions)](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-attributes-functions.md) | 2024-04-11 | |
| [Improved type checking rules of cast operator](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/type-ascription-by-inhabitance.md) | 2024-03-18 | Implemented long ago; upstream never added the status marker. |
| [Leading `\|` and `&` in types](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-leading-bar-and-ampersand.md) | 2024-03-11 | |
| [`keyof` and `rawkeyof` type functions](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/keyof-type-operator.md) | 2024-01-16 | |
| [Syntax for table property access modifiers](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-property-access-modifiers.md) | 2024-01-12 | |
| [Require by String with Aliases](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/require-by-string-aliases.md) | 2023-11-30 | |
| [Require by String with Relative Paths](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/new-require-by-string-semantics.md) | 2023-11-16 | |
| [Stricter utf8 library validation](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/behavior-stricter-utf8-library.md) | 2023-11-08 | |
| [Byte buffer type](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/type-byte-buffer.md) | 2023-10-19 | |
| [bit32.byteswap](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/function-bit32-byteswap.md) | 2023-10-16 | |
| [New non-strict mode](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/new-nonstrict.md) | 2023-10-09 | Part of the new type solver (`NonStrictTypeChecker`). |
| [Local Type Inference](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/local-type-inference.md) | 2023-08-23 | Part of the new type solver. |
| [Floor division operator](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-floor-division-operator.md) | 2023-03-21 | |
| [Type Error Suppression](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/type-error-suppression.md) | 2023-03-13 | |
| [Deprecate table.getn/foreach/foreachi](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/deprecate-table-getn-foreach.md) | 2023-02-14 | |
| [Support `__len` metamethod for tables and `rawlen` function](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/len-metamethod-rawlen.md) | 2022-06-28 | |
| [never and unknown types](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/never-and-unknown-types.md) | 2022-06-22 | |
| [table.clone](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/function-table-clone.md) | 2022-02-28 | |
| [Generalized iteration](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/generalized-iteration.md) | 2022-02-14 | |
| [Unsealed table literals](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/unsealed-table-literals.md) | 2022-01-06 | |
| [Only strip optional properties from unsealed tables during subtyping](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/unsealed-table-subtyping-strips-optional-properties.md) | 2022-01-06 | |
| [String interpolation](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-string-interpolation.md) | 2021-11-22 | |
| [coroutine.close](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/function-coroutine-close.md) | 2021-11-17 | |
| [bit32.countlz/countrz](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/function-bit32-countlz-countrz.md) | 2021-11-09 | |
| [Write-only properties](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/property-writeonly.md) | 2021-10-27 | Superseded by *Syntax for table property access modifiers* (`read`/`write`), which is implemented. |
| [Type alias type packs](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-type-alias-type-packs.md) | 2021-10-27 | |
| [Read-only properties](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/property-readonly.md) | 2021-10-11 | Superseded by *Syntax for table property access modifiers* (`read`/`write`), which is implemented. |
| [Configure analysis via .luaurc](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/config-luaurc.md) | 2021-10-07 | |
| [Unsealed table assignment creates an optional property](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/unsealed-table-assign-optional-property.md) | 2021-10-05 | |
| [Recursive type restriction](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/recursive-type-restriction.md) | 2021-09-27 | |
| [Relaxing type assertions](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-type-ascription-bidi.md) | 2021-09-23 | |
| [Default type alias type parameters](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-default-type-alias-type-parameters.md) | 2021-08-20 | |
| [Deprecate getfenv/setfenv](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/deprecate-getfenv-setfenv.md) | 2021-06-24 | |
| [Sealed table subtyping](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/sealed-table-subtyping.md) | 2021-05-31 | |
| [Singleton types](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-singleton-types.md) | 2021-05-28 | |
| [Named function type arguments](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-named-function-type-args.md) | 2021-05-13 | |
| [Generic functions](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/generic-functions.md) | 2021-05-12 | |
| [table.freeze](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/function-table-freeze.md) | 2021-05-04 | |
| [if-then-else expression](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-if-expression.md) | 2021-05-04 | |
| [Always call `__eq` when comparing for equality](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/behavior-eq-metamethod.md) | 2021-05-03 | |
| [Change \_VERSION global to "Luau"](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/change-global-version.md) | 2021-05-03 | |
| [debug.info](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/function-debug-info.md) | 2021-05-03 | |
| [string.pack/unpack/packsize from Lua 5.3](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/function-string-pack-unpack.md) | 2021-05-03 | |
| [table.clear](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/function-table-clear.md) | 2021-05-03 | |
| [table.create and table.find](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/function-table-create-find.md) | 2021-05-03 | |
| [Array-like table types](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-array-like-table-types.md) | 2021-05-03 | |
| [Compound assignment using `op=` syntax](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-compound-assignment.md) | 2021-05-03 | |
| [continue statement](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-continue-statement.md) | 2021-05-03 | |
| [Extended numeric literal syntax](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-number-literals.md) | 2021-05-03 | |
| [Type ascriptions](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-type-ascription.md) | 2021-05-03 | |
| [Typed variadics](https://github.com/luau-lang/rfcs/blob/c03475e9e3ca53ceb3449296882a4edb75a7ca38/docs/syntax-typed-variadics.md) | 2021-05-03 | |

## Backported from upstream (63)

Upstream changes from after 0.730 that Luwu ported ahead of a sync, mostly performance fixes with no RFC. "Luwu FFlag" is
the flag that gates the port here: upstream's name where it was kept, or none where the port is always on. Ports Luwu
runs without a flag still name upstream's flag, so a later sync can find what it replaces.

| Feature | Upstream version | Upstream FFlag | Luwu FFlag | Reason |
| --- | --- | --- | --- | --- |
| Relaxed constraint ordering for `function_check` | 0.732 | `LuauRelaxConstraintOrderingForFunctionCheck` | `LuauRelaxConstraintOrderingForFunctionCheck` | A call inside a table literal passed to a call blocked the outer call's check, which made checking quadratic: 8000 such statements took 20.6s to check, and 0.94s with it. |
| Subtyping reasonings in `DenseHash2` | 0.734 | none | none | Every passing subtyping check allocated a set for reasonings nothing read. With the next row, 2000 checks of a table literal against a 150-field record went from 989ms to 556ms. |
| Unread subtyping reasonings skipped | [#2992](https://github.com/luau-lang/luau/pull/2992) | `LuauSubtypingSkipUnreadReasoning` | `LuauSubtypingSkipUnreadReasoning` | The same case as the row above. |
| Unused type traversals skipped | 0.741 ([#3006](https://github.com/luau-lang/luau/pull/3006)) | `LuauSkipUnusedTypeTraversals` | none | `shiftReferences` walked the target type to copy the source's dependencies even when there were none, and every `checkForInternalTypeFunction` scanned the whole function declaration stack before it knew it needed to. |
| Constraint lists store presence next to each vertex | 0.738 | `LuauTraverseScopeToFunction` (its `ConstraintList` part only) | none | Iterating the solver's dependency lists hashed every entry to check it was still present. Ported with Luwu's own constraint graph speedups, which cut discord-luau's check from 36.1s to 34.2s of CPU. |
| Reference counting stops at other arenas | 0.740 | `LuauReferenceCountInitializerIsIterative` (its arena check only) | none | Every constraint and every rebinding searched whole builtin and imported types for free types that only the module's arena can hold. |
| Cached absence of type functions | 0.742 | `LuauTypeFunctionsAbsenceCache` | none | The type checker walked every type it looked up for type function instances, including types it had already walked. |
| Instantiation skipped without generics to substitute | 0.745 | `LuauEarlyExitUnifierInstantiation` | none | Unifying with a free type ran a substitution over the whole type even when there was nothing to substitute. With the rows above and Luwu's constraint graph changes, discord-luau's check went from 36.1s to 26.9s of CPU. |
| Refinements wait only on blocked types they use | 0.734, fixed in [#3027](https://github.com/luau-lang/luau/pull/3027) | `LuauDontBlockRefinementUnconditionally`, `LuauRefineNotNilWaitsForBlockedTarget` | none | Every refinement walked its whole target type for blocked types and waited on any it found. It now waits only on blocked types left after normalizing, or in a `~= nil` target's union. |
| A separate internal error reporter for each module check | 0.742 | `LuauSplitIceHandler` | none | Modules checked on several threads all wrote the module name into the Frontend's one reporter. The race corrupted the heap: luwu-analyze crashed in about 1 of 60 runs on a 37-module project. |
| Tag propagation through fallback blocks | 0.734, fixed in 0.742 | `LuauCodegenPropagateFallbackTags` | none | Native code forgot every register's tag where a fallback block rejoined the fast path and checked them again. Guards that exit to the VM in a loop-heavy benchmark went from 61 to 31. 0.742's fix is for constant propagation limits, which Luwu doesn't have yet. |
| Move elision around inlined calls | 0.736, fixed in 0.742 | `LuauCompileMoveElision`, `LuauCompileMoveElisionFix` | none | An inlined call copied its result into the call's target, and copied a reassigned argument into a fresh register. Interpreted color math ran 35% slower than upstream. Under native code, each copy's 16-byte load can't be forwarded from the two smaller stores before it, which costs about 9 cycles per copy on Zen 3. |
| GC check on loop back-edges made permanent | 0.731, flag removed in 0.743 | `LuauBackedgeHeapCheck` | none | Upstream checks for a GC step on every loop back-edge and dropped the flag in 0.743. Luwu still tested the flag in the interpreter on every back-edge, which made a loop-heavy benchmark run 1.2% more instructions than upstream for identical bytecode. |
| Lazy restore locations stay lazy in conditional spills | 0.742 | `LuauCodegenScopedSpillKeepLazy` | none | Native code wrote a value to its lazy VM register only inside a write barrier's slow path, then reloaded it from that register on the path that skipped the barrier. Two inlined class constructions stored a class pointer tagged as an object, which corrupted the heap. The classes fuzzer found it at O2 with native code. |
| Running out of registers falls back to the interpreter | 0.742 | `LuauCodegenExitSyncUpdate` | none | The x64 allocator emitted code with no register when it ran out. Lowering now fails and the function runs in the interpreter. The same flag restored a VM exit's arguments into registers; 0.743's `LuauCodegenImprovedExitSync` replaced that, below. |
| Exit sync blocks rebuild their value tracking | 0.743 | `LuauCodegenImprovedExitSync` | none | A VM exit's stores could overwrite the register a pending value was restored from. 0.742 restored every such argument into a register, which with `LuauCodegenVmExitSyncMultiUse` ran x64 out of registers. An exit sync block now rebuilds the value tracker's registers from the exit's arguments, and restore locations record the instruction a conversion came from. |
| Ints spilled to the stack are reloaded from the stack | 0.740 ([#2987](https://github.com/luau-lang/luau/pull/2987)) | `LuauCodegenX64IntSpillRestore` | none | An int spilled to a stack slot was reloaded by converting the double in its VM register, which may hold a different value by then. A buffer index reloaded that way after its range check could read or write out of bounds. |
| Linear blocks never clone a call | 0.732 | `LuauCodegenLinearNoCall` | none | A call returns to the code after it in the block that holds it, never to a linear clone of that block. Values the clone kept as constants were never stored, so `local v = 71 return a + f(t.x, g(), v)` passed `nil` for `v` at `-O0` under native code. The do expression fuzzer found it. |
| Call feedback always on | 0.742 (VM), 0.748 (compiler) | `LuauCallFeedback`, `LuauEmitCallFeedback` | none | The compiler emits `CALLFB` for every call runtime inlining could inline, and the VM and native code always skip its feedback slot. With the compiler's flag on and the VM's off, the slot ran as an instruction: an assertion or a crash in the interpreter, `SIGILL` or `SIGSEGV` in native code. |
| Feedback slots follow long jump expansion | 0.742 | `LuauCompileCallFbRemap` | none | A jump too long for its instruction gets a trampoline, which moves every instruction after it. Feedback slots kept the old positions, so runtime inlining read whatever instruction moved there. |
| Functions that call `require` aren't inlined | 0.746 | `LuauCompileRequireNoInline` | none | `require` resolves paths from the chunk of the function that calls it. Inlined into another chunk's function, it resolved them from the wrong chunk. |
| Register versions stop at their limit | 0.741, 0.742 | `LuauCodegenLimitVersions`, `LuauCodegenLimitVersionsExtra` | none | Constant propagation packs a register's version into 20 bits of an IR operand. Past 2^20 versions it wrapped, and a load could be forwarded from an older value of the same register. It now stops learning about values once a register reaches the limit, and still applies substitutions and folds. |
| Load forwarding checks the register link | 0.732 | `LuauCodegenOriginVerifyMatch` | none | Constant propagation reused an earlier load linked to another register, which read a value that had changed since. |
| Builtin value checked with extra arguments | 0.733 | `LuauCodegenStoreTagCheck` | none | A buffer write builtin skipped the type check of its value when the call passed more arguments than it uses. |
| Pointer authentication in native code | 0.735 | none | none | Native code called C function pointers without authenticating them and returned through an unsigned address. Function pointers are signed in an `arm64e` process. Native code there jumped to an address with the signature still in it. |
| `continue` closes locals declared before it | 0.737 | `LuauCompileContinueEagerClose` | none | A second `continue` moved the point locals are closed from, so it left open a captured local declared after the first `continue`. |
| Jumps too long to encode are an error | 0.737 | `LuauCompileExpandLimit` | none | A jump still too long after its trampoline had its offset truncated, and the VM jumped somewhere else. |
| Trampolines at exactly the conservative distance | 0.738 | `LuauCompileExpandShortLimit` | none | A jump of exactly the conservative distance got no trampoline and could overflow once others were added. |
| Table array size limit | 0.739 | `LuauTableArrayAdjustCheck` | none | An array past `MAXSIZE` overflowed the size computations: `table.move({}, 1, maxinteger, 1)` corrupted memory. |
| Merged buffer checks cover the access's start | 0.741 | `LuauCodegenConstPropMinOffset` | none | A merged bounds check could start before the buffer, which let a negative index read or write out of bounds. |
| GC heap growth when the heap shrinks | 0.741 ([#2996](https://github.com/luau-lang/luau/pull/2996)) | `LuauGcHeapShrinkFix` | none | A heap that shrank between measurements made the growth computation wrap around, which is undefined behavior and broke GC pacing. |
| Operands of metamethod operators escape constant table folding | 0.742 | `LuauCompileTableFoldFix` | none | The compiler folded reads of a table that `__add`, `__concat`, `__index` or `__newindex` could change. |
| A scale of 0 is never folded | 0.742 | `LuauCodegenNoZeroScale` | none | `x * 4 * 0` is NaN when `x * 4` overflows, but was folded to `x * 0`, so two buffer indices shared one bounds check. |
| Dead store elimination tracks tag invalidation | 0.744 | `LuauCodegenDseTrackTagInvalidation` | none | A tag guard on a load from before a store told dead store elimination the register's tag, which the store had changed. |
| Native code unwind info registers on older macOS | 0.744 | none | none | Luwu registered native code's unwind info in the format of GCC's unwinder when `__unw_add_dynamic_fde` was missing. Older macOS versions use LLVM's unwinder without exposing that function. A C++ exception thrown through native code there could fail to unwind. |
| A64 left rotates by their own value | 0.744 | `LuauCodegenA64BitlrotateSelf` | none | Native code for `bit32.lrotate(y, y)` negated the rotation amount in the register that also held the value to rotate. It rotated the negated number. |
| A64 reloads of far constants | 0.744 | `LuauCodegenA64ReloadLargeConstOffset` | none | Native code that reloaded a constant far into a function's constant table had no address for it. It read the native stack instead, or failed an assert in builds with asserts. |
| `MARK_USED` and `MARK_DEAD` liveness | 0.745 | `LuauCodegenMarkUsed` | none | Dead store elimination removed a store a VM exit needed after a register was marked dead, and cloned blocks dropped the marks. |
| `CMP_ANY` has side effects | 0.745 | `LuauCodegenCmpAnySideEffecting` | none | A comparison whose result nothing used was removed, so its `__eq` or `__lt` never ran and its error was never raised. |
| X64 memory operands check for writes in between | 0.746 | `LuauCodegenX64ConflictCheck` | none | A load folded into a later instruction read the register after another instruction had written it. |
| Fastcall analysis stays inside the call's arguments | 0.747 | `LuauCodegenFastcallAnalysisLimit` | none | Bytecode analysis annotated three registers past a builtin call's base, which could run off the end of the register tags. |
| Unrolled loops keep `-0` | 0.747 | `LuauCompileLoopUnrollNegativeZero` | none | An unrolled `for i = -0, ...` loop's first iteration got `+0`, so `1 / i` gave `inf` instead of `-inf`. |
| Exit sync restores a known tag | 0.747 | `LuauCodegenExitSyncExpectedTag` | none | When dead store elimination had dropped a register's tag store because the tag was known, a VM exit wrote back only the register's value, and the interpreter read the slot's old tag. A plain Luau function at `-O2` with native code got `nil` where the interpreter computed a number. |
| Inlined calls into captured registers | 0.748 | `LuauCompileCapturedCallTarget` | none | Inlined code could write the call's target register before a closure that captured it read the old value. |
| Killing dead code is iterative | 0.750 | `LuauCodegenIterativeKill` | none | Killing an instruction or block recursed through every instruction and block that it left without uses. A long chain of dead blocks or dependent instructions could overflow the native stack while native code compiled a function. |
| `coroutine.finally` | 0.738, flag removed in 0.749 | `LuauCoroWrapFinalizeClear` (its wrap fix only) | none | `coroutine.finally(co, callback)` registers a callback that runs when the coroutine finishes, fails, or is closed. Hosts that resume threads run the callbacks through `lua_hasfinalizers` and `lua_pushfinalizerfunction`. Upstream starts each callback from the continuation of the one before it. Luwu calls them in a loop because a long list of callbacks would nest deeply on the C stack. |
| Coroutine resume checks the stack it pushes to | 0.750 | `LuauCoroResumeSpace` | none | `coroutine.resume` moved up to 19 results to the resuming thread without checking its free stack, which a host can leave below `LUA_MINSTACK`. |
| A64 constants aligned for their type | 0.750 | `LuauCodegenA64AlignTValue` | none | A64 native code embedded `TValue` keys for `GET_TABLE` and `SET_TABLE` at 4-byte alignment and passed their address to C functions that read them as 8-byte aligned. |
| Normalized type variables keep insertion order | 0.750 | none | none | `Normalizer` walked a type's variables in a `std::unordered_map`, whose order differs between standard libraries. A file could check with one and fail with "Type inference failed to complete" with another ([#2985](https://github.com/luau-lang/luau/issues/2985)). |
| Error hook runs before error functions | 0.751 | `LuauProtectedErrorBeforeHandler` | none | An error raised by a host's `debugprotectederror` callback escaped `pcall` and coroutine error handling and could abort the process. |
| `lua_encodepointer` with SipHash | 0.735 | `LuauNewPointerEncode` | none | `tostring` shows a function or table by a number that `lua_encodepointer` makes from its address once a host sets a key. The old linear formula let a script work out the key and real heap addresses. |
| Salted string interning table | 0.746 | `LuauSaltedInterningTable` | none | Once a host calls `lua_setpointerencodekey`, the VM picks string table buckets with a salt made from the key. A script could otherwise craft strings that all land in one bucket and slow down string creation. |
| Recursive type aliases in the compiler | 0.736 | `LuauCompileRecursiveAliases` | none | The compiler follows type aliases to work out a parameter's type for bytecode. An alias that named itself twice, like `type t = (t) \| (t)`, made it recurse until the native stack overflowed. Unlike upstream, Luwu resolves each alias once per annotation. It also stops 1000 levels deep. Long chains of aliases could otherwise take exponential time or overflow the stack. |
| Runtime inlining keeps each function's globals | 0.736 | none | none | A library function inlined into another module's function read its globals from that module's environment after 32 calls. Functions that read globals are now inlined only between functions that share an environment. |
| Register reuse after runtime inlining | 0.743 | `LuauBytecodeSlotAlloc` | `LuauBytecodeSlotAlloc` | An inlined body copied its arguments and results through extra registers. The pass gives values new registers within a block and drops the copies. |
| Constant folding in bytecode graphs keeps operand order | 0.732 to 0.751 | none | none | Folding `0 - x` and `1 / x` replaced both with `x`. Folding also left unreachable blocks and loops in the graph. |
| Skipping `LOADB` and `for` loops in bytecode graphs | 0.748 | `LuauBytecodeLoadbSkip` | none | A comparison used as a value compiles to two `LOADB`s, and the first skips the second. The graph had an edge between them that never runs. |
| Long jumps in bytecode graphs | 0.751 | `LuauBytecodeLongJumpParse` | none | A jump past 32767 instructions uses a trampoline. The graph parser misread trampolines when it rebuilt a function for runtime inlining. |
| Printer for bytecode graphs | 0.736 | none | none | `toString` and `dump` in `Luau/BytecodeDump.h` print a graph's blocks, edges, phis, and feedback slots. |
| A64 far constants and branches | 0.732 | `LuauCodegenA64FarRefs` | none | A64 native code reaches a constant over 1 MiB away with `adrp` and `add`, and a placed label too far for a conditional branch through an unconditional one. Modules that large failed to compile natively. Luwu also grows the code buffer after the `adrp`, which upstream doesn't. |
| Concatenation operands at the top of the stack | 0.733 | `LuauCompileConcatTargetTop` | none | Compiled each operand of `..` and `..=` with every register above it free, as call arguments already are. Calls inside a concatenation need fewer moves and registers that way. |
| Loops without iterations compile to nothing | 0.738 | `LuauCompileLoopUnrollZero` | none | Compiled a numeric `for` loop whose constant bounds give no iterations to nothing at optimization level 2. The cost model counts such a loop as free, but one that couldn't be unrolled was still compiled. An enclosing loop that was unrolled then repeated its whole body in the bytecode. |
| The REPL exits when its terminal closes | open ([#2409](https://github.com/luau-lang/luau/pull/2409)) | none | none | Made SIGHUP end the REPL, as Linumache's pull request does. The REPL survived the SIGHUP sent when its terminal closed. isocline then turned each failed read into a typed character and read again. That took a whole CPU core and allocated memory without limit. Upstream's fix is a SIGHUP handler that calls `exit`, and that isn't safe in a signal handler. Luwu's fix is in isocline's signal handler: every signal it catches also does what it does by default. Luwu also made isocline stop at the end of its input for a REPL started with SIGHUP ignored. |
| Heap walks report every reference | 0.734 | `LuauEnumMoreEdges` | none | Added the missing references to `luaC_enumheap`, the function a host's memory profiler calls to list every live object and what refers to it. It left out the names a function stores for debugging, an object's class, and everything the global state holds. A profiler then showed those objects as unreachable. Luwu also reports the type names that `type()` returns. |
| Faster `table.find` | 0.743 | `LuauTableFindImprovement` | none | Made `table.find` search the array part of a table directly when the value it looks for has no `__eq` metamethod. It looked up every index with a separate call and compared through the function that handles metamethods. Finding the last of 1000 numbers takes about a seventh of the time. Upstream's faster argument checks aren't ported. |
| Blocks that leave close locals once | 0.737 | `LuauCompileCleanBlockDeadClose` | none | Stopped the compiler from emitting `CLOSEUPVALS` after a `break`, `continue` or `return` that ends a block. Nothing could reach the instruction. |
