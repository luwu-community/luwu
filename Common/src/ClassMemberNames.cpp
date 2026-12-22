// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/ClassMemberNames.h"

#include <string.h>

namespace Luau
{

namespace
{

// Luwu Tags (rfcs/tags.md): tag classes take what classes take, except where an entry says otherwise
const uint8_t kBoth = ClassMemberName_InClasses | ClassMemberName_InTraits | ClassMemberName_InTags;
const uint8_t kNoPlacement = 0;
const uint8_t kAnyPlacement = (1 << int(ClassMemberNamePlacement::Shared)) | (1 << int(ClassMemberNamePlacement::Static)) |
                              (1 << int(ClassMemberNamePlacement::TraitOnly));
const uint8_t kTraitOnly = 1 << int(ClassMemberNamePlacement::TraitOnly);
const uint8_t kStaticOrTraitOnly = (1 << int(ClassMemberNamePlacement::Static)) | kTraitOnly;

const ClassMemberName kNames[] = {
    // A trait's `__init` is the constructor it expects, which implementing classes write themselves. Luwu Tags
    // (rfcs/tags.md): a tag class constructs with `__wrap` instead, since a tag has no object for `self` to be.
    {"__init", ClassMemberNameKind::Constructor, ClassMemberName_InClasses | ClassMemberName_InTraits, ClassMemberNamePlacement::Shared, kTraitOnly, true, "(self)", ClassMemberNameReturn::Nothing, false, ClassMemberNameAccess::Any},

    // A trait's factory, and its hook for each implementing class. Both run on the trait, never on an object.
    {"__create", ClassMemberNameKind::TraitHook, ClassMemberName_InTraits, ClassMemberNamePlacement::TraitOnly, kTraitOnly, true, "(...)", ClassMemberNameReturn::Anything, false, ClassMemberNameAccess::Any},
    {"__implemented", ClassMemberNameKind::TraitHook, ClassMemberName_InTraits, ClassMemberNamePlacement::TraitOnly, kTraitOnly, true, "(cls)", ClassMemberNameReturn::Anything, false, ClassMemberNameAccess::Any},

    // Luwu Tags (rfcs/tags.md): `Color(r, g, b)` calls `__wrap(r, g, b)` and makes a tag holding what it returns
    {"__wrap", ClassMemberNameKind::TagFactory, ClassMemberName_InTags, ClassMemberNamePlacement::Shared, kNoPlacement, false, "(...)", ClassMemberNameReturn::Value, false, ClassMemberNameAccess::Public},

    // The VM finds a metamethod on the object's class by name, so it's always shared. A metamethod can also be the class
    // value's (`static`, taking `Self`) or the trait value's (`own`), which the VM finds on that value the same way, except
    // `__call`: calling a class value constructs it, and calling a trait value runs its `__create`. Operators are public.
    // Outside its class, `tostring` ignores a private `__tostring` and gives the default text.
    {"__tostring", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self): string", ClassMemberNameReturn::String, true, ClassMemberNameAccess::Any},
    // Luwu Tags (rfcs/tags.md): tags compare by declaration and payload, as table keys do, so they take no `__eq`
    {"__eq", ClassMemberNameKind::Metamethod, ClassMemberName_InClasses | ClassMemberName_InTraits, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other): boolean", ClassMemberNameReturn::Boolean, true, ClassMemberNameAccess::Public},
    {"__lt", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other): boolean", ClassMemberNameReturn::Boolean, true, ClassMemberNameAccess::Public},
    {"__le", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other): boolean", ClassMemberNameReturn::Boolean, true, ClassMemberNameAccess::Public},
    {"__len", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self): number", ClassMemberNameReturn::Number, true, ClassMemberNameAccess::Public},
    {"__add", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other)", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},
    {"__sub", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other)", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},
    {"__mul", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other)", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},
    {"__div", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other)", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},
    {"__idiv", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other)", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},
    {"__mod", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other)", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},
    {"__pow", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other)", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},
    {"__unm", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self)", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},
    {"__concat", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other)", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},
    // Luwu Classes (rfcs/classes): reflected operators for an object, class or trait value on the right. `3 * v` calls
    // `v:__rmul(3)` when `3` has no `__mul`. The left operand's operator always comes first.
    {"__radd", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other)", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},
    {"__rsub", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other)", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},
    {"__rmul", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other)", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},
    {"__rdiv", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other)", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},
    {"__ridiv", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other)", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},
    {"__rmod", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other)", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},
    {"__rpow", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other)", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},
    {"__rconcat", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self, other)", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},

    {"__call", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kNoPlacement, false, "(self, ...)", ClassMemberNameReturn::Anything, false, ClassMemberNameAccess::Public},
    {"__iter", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self)", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},
    // Luwu Push and Pop Operators (rfcs/push-pop-operators.md): `<+` and `<-` call these. Completion leaves them out while
    // the operators are behind a Debug flag.
    {"__push", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, nullptr, ClassMemberNameReturn::Anything, true, ClassMemberNameAccess::Public},
    {"__pop", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, nullptr, ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},
    // Luwu Integers (rfcs/integers.md): `integer.cast` and calling a mode convert a value through it, so it isn't a tag method
    {"__tointeger", ClassMemberNameKind::Metamethod, kBoth, ClassMemberNamePlacement::Shared, kStaticOrTraitOnly, false, "(self): integer", ClassMemberNameReturn::Value, true, ClassMemberNameAccess::Public},

    // Classes have their own member lookup and layout, which these would replace
    {"__index", ClassMemberNameKind::ForbiddenMetamethod, kBoth, ClassMemberNamePlacement::Shared, kNoPlacement, false, nullptr, ClassMemberNameReturn::Anything, false, ClassMemberNameAccess::Any},
    {"__newindex", ClassMemberNameKind::ForbiddenMetamethod, kBoth, ClassMemberNamePlacement::Shared, kNoPlacement, false, nullptr, ClassMemberNameReturn::Anything, false, ClassMemberNameAccess::Any},
    {"__mode", ClassMemberNameKind::ForbiddenMetamethod, kBoth, ClassMemberNamePlacement::Shared, kNoPlacement, false, nullptr, ClassMemberNameReturn::Anything, false, ClassMemberNameAccess::Any},
    {"__metatable", ClassMemberNameKind::ForbiddenMetamethod, kBoth, ClassMemberNamePlacement::Shared, kNoPlacement, false, nullptr, ClassMemberNameReturn::Anything, false, ClassMemberNameAccess::Any},
    {"__type", ClassMemberNameKind::ForbiddenMetamethod, kBoth, ClassMemberNamePlacement::Shared, kNoPlacement, false, nullptr, ClassMemberNameReturn::Anything, false, ClassMemberNameAccess::Any},

    // The one field name that starts with `__`, in any placement. It's private, so only the class decides whether it's ok.
    {"__ok", ClassMemberNameKind::Field, kBoth, ClassMemberNamePlacement::Shared, kAnyPlacement, false, nullptr, ClassMemberNameReturn::Anything, false, ClassMemberNameAccess::Private},

    // Luwu Serialization (rfcs/serialization.md): the tag every format writes a class's objects with and decodes them by:
    // a class name, or a namespace, `.` and a class name. It's the class's, so it's written `static`.
    {"__tag", ClassMemberNameKind::Field, ClassMemberName_InClasses, ClassMemberNamePlacement::Static, 1 << int(ClassMemberNamePlacement::Static), false, nullptr, ClassMemberNameReturn::Anything, false, ClassMemberNameAccess::Any},

    // Luwu opaque values: `class.Opaque`'s mark, which classes get by implementing it
    {"__opaque", ClassMemberNameKind::BuiltinTraitField, ClassMemberName_InTraits, ClassMemberNamePlacement::Shared, kNoPlacement, false, nullptr, ClassMemberNameReturn::Anything, false, ClassMemberNameAccess::Private},

    // What the compiler writes: a class's computed field defaults and its trait initialization without an `__init`, and a
    // trait's initializer and `needs` list. A trait's are the VM's, which implementing classes don't get.
    {"__defaults", ClassMemberNameKind::Internal, ClassMemberName_InClasses | ClassMemberName_InTags, ClassMemberNamePlacement::Shared, kNoPlacement, false, nullptr, ClassMemberNameReturn::Anything, false, ClassMemberNameAccess::Any},
    {"__implements", ClassMemberNameKind::Internal, ClassMemberName_InClasses | ClassMemberName_InTags, ClassMemberNamePlacement::Shared, kNoPlacement, false, nullptr, ClassMemberNameReturn::Anything, false, ClassMemberNameAccess::Any},
    {"__traitinit", ClassMemberNameKind::Internal, ClassMemberName_InTraits, ClassMemberNamePlacement::Shared, kNoPlacement, true, nullptr, ClassMemberNameReturn::Anything, false, ClassMemberNameAccess::Any},
    {"__needs", ClassMemberNameKind::Internal, ClassMemberName_InTraits, ClassMemberNamePlacement::Shared, kNoPlacement, true, nullptr, ClassMemberNameReturn::Anything, false, ClassMemberNameAccess::Any},
};

} // namespace

const ClassMemberName* findClassMemberName(const char* name)
{
    if (!name || name[0] != '_' || name[1] != '_')
        return nullptr;

    for (const ClassMemberName& entry : kNames)
        if (strcmp(entry.name, name) == 0)
            return &entry;

    return nullptr;
}

const ClassMemberName* classMemberNames(size_t* count)
{
    *count = sizeof(kNames) / sizeof(kNames[0]);
    return kNames;
}

} // namespace Luau
