// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/FlagPresets.h"

#include "Luau/Common.h"

#include <string.h>

namespace Luau
{

namespace
{

// Each flag is listed under the first preset that has it. Recommended has every upstream flag except the ones upstream
// reverted, upstream's experimental type solver flags and the ones nothing reads. Integer limits and Debug flags never
// appear, except the DebugLuwu flags under WorkInProgress. A branch lists the flags it defines here, since a test
// requires every name to be a flag of the build.
const FlagPresetEntry kEntries[] = {
    // Upstream fixes upstream has made permanent, and Luwu's fixes
    {"LuauAllowIntersectionOfOneTableWithExtern", FlagPreset::Fixes},
    {"LuauAlsoInstantiateInferredArguments", FlagPreset::Fixes},
    {"LuauAlwaysIntersectTablesWithTables", FlagPreset::Fixes},
    {"LuauAutocompleteMetatableInheritance", FlagPreset::Fixes},
    {"LuauAutocompleteSkipErrorTypeInUnion", FlagPreset::Fixes},
    {"LuauAutoStack", FlagPreset::Fixes},
    {"LuauAvoidCascadingRecursiveConstraintViolationError", FlagPreset::Fixes},
    {"LuauAvoidTrivialPhis", FlagPreset::Fixes},
    {"LuauBidirectionalInferenceBetterLambdaHandling", FlagPreset::Fixes},
    {"LuauBidirectionalInferenceVariadics", FlagPreset::Fixes},
    {"LuauCheckTypeForDeprecated", FlagPreset::Fixes},
    {"LuauCloneTableFix", FlagPreset::Fixes},
    {"LuauCodegenA64ExitUseCheck", FlagPreset::Fixes},
    {"LuauCodegenBuilinDeadRange", FlagPreset::Fixes},
    {"LuauCodegenFixBufferLenCheck", FlagPreset::Fixes},
    {"LuauCodegenFixTwoResA64Builtin", FlagPreset::Fixes},
    {"LuauCodegenProtectData", FlagPreset::Fixes},
    {"LuauCodegenRexWidth", FlagPreset::Fixes},
    {"LuauCollapseDirectBoundCycles", FlagPreset::Fixes},
    {"LuauConcatDoesntAlwaysReturnString", FlagPreset::Fixes},
    {"LuauDeprecatedAttributeOnAnonymousFunctions", FlagPreset::Fixes},
    {"LuauDoNotEmplaceAnnotatedType", FlagPreset::Fixes},
    {"LuauDoNotOverwriteAstDefs", FlagPreset::Fixes},
    {"LuauDontBindOptionalGenericToNil", FlagPreset::Fixes},
    {"LuauFixInfiniteTypeRedundantBind", FlagPreset::Fixes},
    {"LuauFixPropReadsOnMetatableTypes", FlagPreset::Fixes},
    {"LuauFrontendSourceNodeErase", FlagPreset::Fixes},
    {"LuauGcMarkUdataAccess", FlagPreset::Fixes},
    {"LuauGcTableStepFix", FlagPreset::Fixes},
    {"LuauIndexingIntoErrorGivesError", FlagPreset::Fixes},
    {"LuauInstantiateFunctionTypeBeforePush", FlagPreset::Fixes},
    {"LuauInstantiationUsesPolarity", FlagPreset::Fixes},
    {"LuauLimitUnificationRecursion", FlagPreset::Fixes},
    {"LuauMathRoundNegZero", FlagPreset::Fixes},
    {"LuauNoDuplicateBinaryPrefix", FlagPreset::Fixes},
    {"LuauRemoveConstraintSolverEmplace", FlagPreset::Fixes},
    {"LuauRemovePrimitiveTypeConstraintAndSubtypingUnifier", FlagPreset::Fixes},
    {"LuauSelfIsSelfAndAlwaysSelf", FlagPreset::Fixes},
    {"LuauStoreConstKeywordBegin", FlagPreset::Fixes},
    {"LuauSubtypeUnionsTogether", FlagPreset::Fixes},
    {"LuauTableEntriesDontNeedToMatchIndent", FlagPreset::Fixes},
    {"LuauTrackPrefixLocal", FlagPreset::Fixes},
    {"LuauTypeFunctionSerializeArgNames", FlagPreset::Fixes},
    {"LuauTypeFunctionSupportsFrozen", FlagPreset::Fixes},
    {"LuauTypeFunctionTableIndexerIsReadOnly", FlagPreset::Fixes},
    {"LuauUdataMetatablePinned", FlagPreset::Fixes},
    {"LuauUdtfCreateSingletonFixErrorMessage", FlagPreset::Fixes},
    {"LuauXpcallFixMessageYieldPath", FlagPreset::Fixes},
    {"LuauYieldIter2", FlagPreset::Fixes},
    {"LuwuExportedClassIsNilWorkaround", FlagPreset::Fixes},
    {"LuwuExternTypeUseDefinitionScope", FlagPreset::Fixes},

    // Upstream's other flags: fixes still behind a flag upstream, speedups and features
    {"FixMathNoisePrecision", FlagPreset::Recommended},
    {"LuauAddRecursionCounterToNonStrictTypeChecker", FlagPreset::Recommended},
    {"LuauAllowGlobalDeclarationToBeCalledClass", FlagPreset::Recommended},
    {"LuauAutocompleteConst", FlagPreset::Recommended},
    {"LuauAutocompleteExport", FlagPreset::Recommended},
    {"LuauAutocompleteFunctionArglistSuggestion", FlagPreset::Recommended},
    {"LuauBidirectionalInferenceSimplifyTables", FlagPreset::Recommended},
    {"LuauCallFeedback", FlagPreset::Recommended},
    {"LuauCheckFunctionStatementTypes", FlagPreset::Recommended},
    {"LuauCIProto", FlagPreset::Recommended},
    {"LuauCodegenConstVectorBufferRead", FlagPreset::Recommended},
    {"LuauCodegenDseRestoreHints", FlagPreset::Recommended},
    {"LuauCodegenNoEcbData", FlagPreset::Recommended},
    {"LuauCodegenSharedLog", FlagPreset::Recommended},
    {"LuauCodegenSubstituteReplacements", FlagPreset::Recommended},
    {"LuauCodegenVmExitSyncMultiUse", FlagPreset::Recommended},
    {"LuauCompileIifeInline", FlagPreset::Recommended},
    {"LuauCompileStringInterpTargetTop", FlagPreset::Recommended},
    {"LuauCstAttr", FlagPreset::Recommended},
    {"LuauCustomYieldablePcalls", FlagPreset::Recommended},
    {"LuauCyclicRequireShortCircuit", FlagPreset::Recommended},
    {"LuauDirectFieldGet", FlagPreset::Recommended},
    {"LuauDisallowRedefiningBuiltinTypes", FlagPreset::Recommended},
    {"LuauDropUnionSubtypeReasoning", FlagPreset::Recommended},
    {"LuauEmitCallFeedback", FlagPreset::Recommended},
    {"LuauExportValueSyntax", FlagPreset::Recommended},
    {"LuauExportValueTypecheck", FlagPreset::Recommended},
    {"LuauGcTraceUdata", FlagPreset::Recommended},
    {"LuauHigherOrderGenericInference", FlagPreset::Recommended},
    {"LuauImproveUniqueTableWidthSubtyping", FlagPreset::Recommended},
    {"LuauPromoteProto", FlagPreset::Recommended},
    {"LuauPropertyModifierMismatchErrors", FlagPreset::Recommended},
    {"LuauRemoveExtraSubtypingInstances", FlagPreset::Recommended},
    {"LuauSubtypingMissingPropertiesAsNil", FlagPreset::Recommended},
    {"LuauTypeFunctionStructuredErrors", FlagPreset::Recommended},
    {"LuauUdataDirectAccess6", FlagPreset::Recommended},
    {"LuauUdtfTypeIsSubtypeOf", FlagPreset::Recommended},
    {"LuauUdtfTypeToStringMetamethod", FlagPreset::Recommended},
    {"LuauUdtfTypeUseTaggedMetatable", FlagPreset::Recommended},
    {"LuauVirtualBcBuilder", FlagPreset::Recommended},

    // Luwu's error messages and lints, small library additions, `none`, and embedder APIs that only add functions
    {"LuauBetterMissingPropertiesTypeError", FlagPreset::Recommended},
    {"LuauBetterPackAndVariadicMismatchErrors", FlagPreset::Recommended},
    {"LuauIndexerModifierMismatchErrors", FlagPreset::Recommended},
    {"LuauTruthyFalsy", FlagPreset::Recommended},
    {"LuwuBufferIsFrozen", FlagPreset::Recommended},
    {"LuwuExternallyManagedBuffers", FlagPreset::Recommended},
    {"LuwuExternalString", FlagPreset::Recommended},
    {"LuwuFatCClosure", FlagPreset::Recommended},
    {"LuwuHelpfulSubtypingErrors", FlagPreset::Recommended},
    {"LuwuManagedReferences2", FlagPreset::Recommended},
    {"LuwuNonePrimitive", FlagPreset::Recommended},
    {"LuwuPcallMulti", FlagPreset::Recommended},
    {"LuwuTableDiscard", FlagPreset::Recommended},
    {"LuwuTableRemoveFootgunLint", FlagPreset::Recommended},

    // Luwu's newer features
    {"LuwuAttributesEverywhere", FlagPreset::New},
    {"LuwuClasses", FlagPreset::New},
    {"LuwuDeclareStatements", FlagPreset::New},
    {"LuwuDefaultArguments", FlagPreset::New},
    {"LuwuDestructuring", FlagPreset::New},
    {"LuwuDoExpr", FlagPreset::New},
    {"LuwuExternTypeGenericMethods", FlagPreset::New},
    {"LuwuGenericNominals", FlagPreset::New},
    {"LuwuIfLocal", FlagPreset::New},
    {"LuwuInLuwuDocs", FlagPreset::New},
    {"LuwuNoinlineAttribute", FlagPreset::New},
    {"LuwuTableComprehensions", FlagPreset::New},
    {"LuwuTableFunctionFields", FlagPreset::New},
    {"LuwuTraits", FlagPreset::New},

    // The DebugLuwu flags the rest of the language needs
    {"DebugLuwuEncourageInline", FlagPreset::WorkInProgress},
    {"DebugLuwuLiteralTypes", FlagPreset::WorkInProgress},
    {"DebugLuwuMatchExpressions", FlagPreset::WorkInProgress},
    {"DebugLuwuPoperators", FlagPreset::WorkInProgress},
    {"DebugLuwuUserDefinedRefinements", FlagPreset::WorkInProgress},
};

// Turns on the boolean flag `name`; false when the build has no such flag
bool turnOn(const char* name)
{
    for (FValue<bool>* flag = FValue<bool>::list; flag; flag = flag->next)
    {
        if (strcmp(flag->name, name) == 0)
        {
            flag->value = true;
            return true;
        }
    }

    return false;
}

} // namespace

bool flagPresetFromName(const char* name, FlagPreset& preset)
{
    if (strcmp(name, "fixes") == 0)
        preset = FlagPreset::Fixes;
    else if (strcmp(name, "recommended") == 0)
        preset = FlagPreset::Recommended;
    else if (strcmp(name, "new") == 0)
        preset = FlagPreset::New;
    else if (strcmp(name, "workinprogress") == 0)
        preset = FlagPreset::WorkInProgress;
    else
        return false;

    return true;
}

int setFlagPreset(FlagPreset preset)
{
    int count = 0;
    for (const FlagPresetEntry& entry : kEntries)
    {
        bool inPreset = int(entry.preset) <= int(preset);
        if (inPreset && turnOn(entry.name))
            count++;
    }

    return count;
}

const FlagPresetEntry* flagPresetEntries(size_t* count)
{
    *count = sizeof(kEntries) / sizeof(kEntries[0]);
    return kEntries;
}

} // namespace Luau
