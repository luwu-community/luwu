# Luwu source is UTF-8

Status: Implemented (Flagged)

FFlag: DebugLuwuUnicodeIdentifiers

## Summary

A `.luwu` module and a `.luwon` data file must be valid UTF-8. A `.luau` or `.lua` module can still hold any bytes.

## Motivation

Luwu reads its source as UTF-8: names can be Unicode, and the text functions count characters. A file with bytes that
aren't text can't be shown, diffed or edited reliably, and every tool that reads it has to guess what it means. Luau
modules keep allowing any bytes because Roblox code relies on raw bytes in string literals.

## Design

- A byte in a `.luwu` module that isn't part of a valid UTF-8 character is a parse error that names the byte. That
  includes strings and comments. A stray continuation byte, an overlong form, a surrogate and a codepoint past U+10FFFF
  are all invalid.
- Escapes still put any byte in a string: `"\255"` and `"\xff"` are fine. Only the source text has to be UTF-8, not the
  strings it makes.
- `.luau` and `.lua` modules don't change.
- `Luwon.decode` refuses text that isn't UTF-8, and `Luwon.encode` writes a byte that isn't part of a character as a
  decimal escape, so every Luwu string still round-trips.

The rule is behind `DebugLuwuUnicodeIdentifiers` while Unicode names are.

## Drawbacks

A Luwu file that holds raw binary in a string literal has to switch to escapes, or become a `.luau` file.
