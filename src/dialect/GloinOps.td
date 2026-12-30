#ifndef GLOIN_OPS
#define GLOIN_OPS

include "GloinBase.td"
include "GloinTypes.td"
include "mlir/Interfaces/SideEffectInterfaces.td"
include "mlir/Interfaces/ControlFlowInterfaces.td"
include "mlir/Interfaces/CallInterfaces.td"
include "mlir/IR/SymbolInterfaces.td" // Added for Symbol trait

class Gloin_Op<string mnemonic, list<Trait> traits = []> :
    Op<Gloin_Dialect, mnemonic, traits>;

def StructDefinitionOp : Gloin_Op<"struct_definition", [Symbol]> {
    let summary = "Declare a checked nominal struct and its ordered field types";
    let arguments = (ins SymbolNameAttr:$sym_name, TypeAttr:$layout_type,
                     ArrayAttr:$field_source_types);
    let hasVerifier = 1;
}

def PackedLiteralOp : Gloin_Op<"packed_literal", [Pure]> {
    let arguments = (ins Variadic<AnyType>:$fields, DenseI64ArrayAttr:$indices,
                         TypeAttr:$source_type, TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}
def PackedExtractOp : Gloin_Op<"packed_extract", [Pure]> {
    let arguments = (ins AnyType:$aggregate, I64Attr:$index,
                         TypeAttr:$source_type, TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}
def PackedLoadOp : Gloin_Op<"packed_load", [MemoryEffects<[MemRead]>]> {
    let arguments = (ins AnyType:$address, I64Attr:$index,
                         TypeAttr:$source_type, TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}
// Boundary bytes are read before the field's bits are replaced.
def PackedStoreOp : Gloin_Op<"packed_store", [MemoryEffects<[MemRead, MemWrite]>]> {
    let arguments = (ins AnyType:$address, AnyType:$value, I64Attr:$index,
                         TypeAttr:$source_type);
    let hasVerifier = 1;
}
def PackedAddressOp : Gloin_Op<"packed_address", [Pure]> {
    let arguments = (ins AnyType:$base, I64Attr:$index, TypeAttr:$source_type);
    let results = (outs AnyType:$address);
    let hasVerifier = 1;
}

def PackedArrayLiteralOp : Gloin_Op<"packed_array_literal", [Pure]> {
    let summary = "Encode elements into exact packed array bytes";
    let arguments = (ins Variadic<AnyType>:$elements, TypeAttr:$source_type,
                         TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def PackedArrayRepeatOp : Gloin_Op<"packed_array_repeat", [Pure]> {
    let arguments = (ins AnyType:$element, TypeAttr:$source_type, TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

// Effectful: selection traps on an invalid index before subsequent expressions.
def PackedArraySelectOp : Gloin_Op<"packed_array_select"> {
    let arguments = (ins AnyType:$base, I64:$index, TypeAttr:$source_type, TypeAttr:$slot_type);
    let results = (outs AnyType:$slot);
    let hasVerifier = 1;
}

// Only byte-aligned packed records have ordinary element references.
// Effectful: retain the non-null reference check even for empty records.
def PackedSlotAddressOp : Gloin_Op<"packed_slot_address"> {
    let arguments = (ins AnyType:$slot, TypeAttr:$slot_type);
    let results = (outs AnyType:$address);
    let hasVerifier = 1;
}

def PackedElementLoadOp : Gloin_Op<"packed_element_load", [MemoryEffects<[MemRead]>]> {
    let arguments = (ins AnyType:$slot, TypeAttr:$slot_type, TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def PackedElementStoreOp : Gloin_Op<"packed_element_store", [MemoryEffects<[MemRead, MemWrite]>]> {
    let arguments = (ins AnyType:$slot, AnyType:$value, TypeAttr:$slot_type);
    let hasVerifier = 1;
}

def PackedSliceFromArrayOp : Gloin_Op<"packed_slice_from_array"> {
    let arguments = (ins AnyType:$base, I64:$start, I64:$end, TypeAttr:$array_type,
                         TypeAttr:$source_type, BoolAttr:$start_signed, BoolAttr:$end_signed);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def PackedSliceSubrangeOp : Gloin_Op<"packed_slice_subrange"> {
    let arguments = (ins AnyType:$base, I64:$start, I64:$end, TypeAttr:$source_type,
                         BoolAttr:$start_signed, BoolAttr:$end_signed);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def PackedSliceSelectOp : Gloin_Op<"packed_slice_select"> {
    let arguments = (ins AnyType:$base, I64:$index, TypeAttr:$source_type,
                         TypeAttr:$slot_type, BoolAttr:$index_signed);
    let results = (outs AnyType:$slot);
    let hasVerifier = 1;
}

// Equal-length, same-encoding memmove semantics; boundary bytes are read and written.
def PackedSliceCopyOp : Gloin_Op<"packed_slice_copy", [MemoryEffects<[MemRead, MemWrite]>]> {
    let arguments = (ins AnyType:$destination, AnyType:$source, TypeAttr:$source_type);
    let hasVerifier = 1;
}

def PackedSliceBitOffsetOp : Gloin_Op<"packed_slice_bit_offset", [Pure]> {
    let summary = "Read the normalized starting bit without touching backing bytes";
    let arguments = (ins AnyType:$base, TypeAttr:$source_type);
    let results = (outs I64:$offset);
    let hasVerifier = 1;
}

// Validate a borrowed byte extent without accessing its backing memory.
// Error policy/messages are supplied by the Gloin standard-library wrapper.
def CheckedPackedViewOp : Gloin_Op<"checked_packed_view", [Pure]> {
    let arguments = (ins AnyType:$bytes, I64:$bit_offset, I64:$count,
                         AnyType:$invalid_error, AnyType:$overflow_error, AnyType:$bounds_error,
                         TypeAttr:$source_type, TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

// Validate raw capacity/alignment before any write, initialize one captured fill,
// and publish an ordinary or packed slice. Packed trailing bits are zeroed.
def InitializeSliceOp : Gloin_Op<"initialize_slice"> {
    let arguments = (ins AnyType:$storage, I64:$available, I64:$count, AnyType:$fill,
                         TypeAttr:$source_type, TypeAttr:$layout_type, TypeAttr:$element_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

// Checked function boundaries retain source identity in func signatures while
// the existing function bodies still work with their LLVM-compatible layout.
def FromLayoutOp : Gloin_Op<"from_layout", [Pure]> {
    let summary = "Convert an LLVM layout value to a checked source value";
    let arguments = (ins AnyType:$value);
    let results = (outs AnyType:$source_value);
    let hasVerifier = 1;
}

def ToLayoutOp : Gloin_Op<"to_layout", [Pure]> {
    let summary = "Convert a checked source value to its LLVM layout";
    let arguments = (ins AnyType:$source_value);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def AbiCallOp : Gloin_Op<"abi_call"> {
    let summary = "Call a declared runtime ABI function with layout values";
    let arguments = (ins FlatSymbolRefAttr:$callee, Variadic<AnyType>:$args);
    let results = (outs Variadic<AnyType>:$results);
    let hasVerifier = 1;
}

// A nominal payloadless enum is checked before IR construction. These ops
// retain enum intent until the Gloin-to-LLVM conversion pass.
def EnumConstantOp : Gloin_Op<"enum_constant", [Pure]> {
    let summary = "Construct a checked payloadless enum variant";
    let arguments = (ins I32Attr:$tag, TypeAttr:$source_type,
                     TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def EnumCompareOp : Gloin_Op<"enum_compare", [Pure]> {
    let summary = "Compare two values of the same checked enum type";
    let arguments = (ins AnyType:$lhs, AnyType:$rhs, BoolAttr:$not_equal,
                     TypeAttr:$source_type);
    let results = (outs I1:$result);
    let hasVerifier = 1;
}

// Dispatch retains source types and checked case keys until GIR lowering.
def CaseTestOp : Gloin_Op<"case_test"> {
    let arguments = (ins AnyType:$subject, AnyAttr:$key, TypeAttr:$source_type);
    let results = (outs I1:$matches);
    let hasVerifier = 1;
}

def SwitchOp : Gloin_Op<"switch", [Terminator]> {
    let arguments = (ins AnyType:$subject, ArrayAttr:$keys, TypeAttr:$source_type,
                         I64Attr:$domain_size);
    // One successor per key, then the unmatched continuation.
    let successors = (successor VariadicSuccessor<AnySuccessor>:$destinations);
    let hasVerifier = 1;
}

def MatchOp : Gloin_Op<"match", [RecursiveMemoryEffects,
                               DeclareOpInterfaceMethods<MemoryEffectsOpInterface>]> {
    let arguments = (ins AnyType:$subject, ArrayAttr:$keys, TypeAttr:$source_type,
                         I64Attr:$domain_size, TypeAttr:$value_type, TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let regions = (region VariadicRegion<AnyRegion>:$arms);
    let hasVerifier = 1;
}

def MatchYieldOp : Gloin_Op<"match_yield", [Pure, Terminator]> {
    let arguments = (ins AnyType:$value);
    let hasVerifier = 1;
}

// Basic Constant Op
def ConstantOp : Gloin_Op<"constant", [Pure]> {
  let summary = "constant operation";
  let arguments = (ins AnyAttr:$value);
  let results = (outs AnyType:$result);
  let hasVerifier = 1;
  // let assemblyFormat = "$value attr-dict `:` type($result)";
}

// A failed checked-language precondition traps before the guarded operation.
def AssertOp : Gloin_Op<"assert"> {
    let summary = "Require a checked language runtime precondition";
    let arguments = (ins I1:$condition);
}

def ExactIntegerWidenOp : Gloin_Op<"exact_int_widen", [Pure]> {
    let summary = "Widen an integer exactly with explicit source signedness";
    let description = [{
      Extend a supported integer to a strictly wider supported integer. Signed
      sources use sign extension; unsigned sources use zero extension. This
      cannot fail and does not introduce implicit source-language conversions.
    }];
    let arguments = (ins AnyType:$input, BoolAttr:$is_signed);
    let results = (outs AnyType:$result);
    let hasVerifier = 1;
}

def EndianConvertOp : Gloin_Op<"endian_convert", [Pure]> {
    let summary = "Preserve an integer's numeric value while changing its byte-order type";
    let arguments = (ins AnyType:$input, TypeAttr:$source_type, TypeAttr:$target_type);
    let results = (outs AnyType:$result);
    let hasVerifier = 1;
}

// Conversion failure is a recoverable OVERFLOW result, never a trap.
def IntegerConvertOp : Gloin_Op<"integer_convert", [Pure]> {
    let summary = "Convert an integer value to a success or overflow result";
    let arguments = (ins AnyType:$input, AnyType:$overflow_error,
                         TypeAttr:$source_type, TypeAttr:$target_type, TypeAttr:$layout_type);
    let results = (outs AnyType:$result);
    let hasVerifier = 1;
}

def CheckedIntegerBinaryOp : Gloin_Op<"checked_int_binary"> {
    let summary = "Integer arithmetic with Gloin overflow and division checks";
    let arguments = (ins AnyType:$lhs, AnyType:$rhs, StrAttr:$kind,
                     BoolAttr:$is_signed);
    let results = (outs AnyType:$result);
    let hasVerifier = 1;
}

def CheckedFloatBinaryOp : Gloin_Op<"checked_float_binary"> {
    let summary = "Finite floating arithmetic with Gloin division checks";
    let arguments = (ins AnyType:$lhs, AnyType:$rhs, StrAttr:$kind);
    let results = (outs AnyType:$result);
    let hasVerifier = 1;
}

// This check is observable even when the arithmetic result is unused.
def RequireFiniteOp : Gloin_Op<"require_finite"> {
    let summary = "Trap unless a floating value is finite";
    let arguments = (ins AnyType:$value);
    let hasVerifier = 1;
}

def CheckedIntegerCompareOp : Gloin_Op<"checked_int_compare", [Pure]> {
    let summary = "Compare checked integer values with explicit signedness";
    let arguments = (ins AnyType:$lhs, AnyType:$rhs, StrAttr:$kind,
                     BoolAttr:$is_signed);
    let results = (outs I1:$result);
    let hasVerifier = 1;
}

def CheckedFloatCompareOp : Gloin_Op<"checked_float_compare", [Pure]> {
    let summary = "Compare checked floating values with Gloin NaN rules";
    let arguments = (ins AnyType:$lhs, AnyType:$rhs, StrAttr:$kind);
    let results = (outs I1:$result);
    let hasVerifier = 1;
}

def ArrayLiteralOp : Gloin_Op<"array_literal", [Pure]> {
    let summary = "Construct a checked fixed array from ordered element values";
    let arguments = (ins Variadic<AnyType>:$elements, TypeAttr:$source_type,
                     TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def RepeatArrayOp : Gloin_Op<"repeat_array", [Pure]> {
    let summary = "Construct a fixed array by repeating one checked value";
    let arguments = (ins AnyType:$element, TypeAttr:$source_type,
                     TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def ArrayFillOp : Gloin_Op<"array_fill"> {
    let summary = "Fill writable fixed-array storage with one captured element value";
    let description = [{
      Repeat the captured element across one or more complete nested array
      dimensions. The element's source type identifies the stopping depth.
      This writes existing storage; it neither evaluates the initializer nor
      changes array value-copy semantics. Zero-length dimensions write nothing.
    }];
    let arguments = (ins AnyType:$address, AnyType:$element,
                     TypeAttr:$source_type, TypeAttr:$layout_type,
                     TypeAttr:$element_source_type, TypeAttr:$element_type);
    let hasVerifier = 1;
}

def StructLiteralOp : Gloin_Op<"struct_literal", [Pure]> {
    let summary = "Construct a checked struct in source initializer order";
    let arguments = (ins Variadic<AnyType>:$fields, DenseI64ArrayAttr:$indices,
                     TypeAttr:$source_type, TypeAttr:$layout_type,
                     ArrayAttr:$field_source_types);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def ZeroedArrayOp : Gloin_Op<"zeroed_array", [Pure]> {
    let summary = "Construct a recursively zeroed checked fixed array";
    let arguments = (ins TypeAttr:$source_type, TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def StringLiteralOp : Gloin_Op<"string_literal", [Pure]> {
    let summary = "Construct a checked string from static byte storage and length";
    let arguments = (ins AnyType:$data, I64:$length,
                     TypeAttr:$source_type, TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def ErrorLiteralOp : Gloin_Op<"error_literal", [Pure]> {
    let summary = "Construct an error from a static message and explicit diagnostic codes";
    let arguments = (ins AnyType:$message, I32:$code, I32:$os_error, TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def ErrorMessageOp : Gloin_Op<"error_message", [Pure]> {
    let summary = "Read the public message of an error";
    let arguments = (ins AnyType:$error, TypeAttr:$layout_type);
    let results = (outs AnyType:$message);
    let hasVerifier = 1;
}

def ErrorCodeOp : Gloin_Op<"error_code", [Pure]> {
    let summary = "Read the library or application diagnostic code of an error";
    let arguments = (ins AnyType:$error);
    let results = (outs I32:$code);
    let hasVerifier = 1;
}

def ErrorOsErrorOp : Gloin_Op<"error_os_error", [Pure]> {
    let summary = "Read the captured native OS diagnostic code of an error";
    let arguments = (ins AnyType:$error);
    let results = (outs I32:$os_error);
    let hasVerifier = 1;
}

def ResultSuccessOp : Gloin_Op<"result_success", [Pure]> {
    let summary = "Construct the success variant of a result";
    let arguments = (ins Variadic<AnyType>:$payload, TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def ResultFailureOp : Gloin_Op<"result_failure", [Pure]> {
    let summary = "Construct the error variant of a result";
    let arguments = (ins AnyType:$error, TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def ResultIsErrorOp : Gloin_Op<"result_is_error", [Pure]> {
    let summary = "Inspect the active result variant";
    let arguments = (ins AnyType:$value);
    let results = (outs I1:$erroneous);
    let hasVerifier = 1;
}

def ResultValueOp : Gloin_Op<"result_value"> {
    let summary = "Extract a statically proven success value";
    let arguments = (ins AnyType:$outcome, TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def ResultErrorOp : Gloin_Op<"result_error"> {
    let summary = "Extract a statically proven error";
    let arguments = (ins AnyType:$outcome, TypeAttr:$layout_type);
    let results = (outs AnyType:$error);
    let hasVerifier = 1;
}

def NullOp : Gloin_Op<"null", [Pure]> {
    let summary = "Construct a checked nullable pointer null value";
    let arguments = (ins TypeAttr:$source_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def ArenaTypedPointerOp : Gloin_Op<"arena_typed_pointer"> {
    let summary = "Type arena byte storage for a checked element initializer";
    let arguments = (ins AnyType:$storage, TypeAttr:$source_type,
                     TypeAttr:$element_type);
    let results = (outs AnyType:$pointer);
    let hasVerifier = 1;
}

def RawReserveOp : Gloin_Op<"raw_reserve", [Pure]> {
    let summary = "Check uninitialized typed capacity in raw storage without reading or writing it";
    let arguments = (ins AnyType:$storage, I64:$available, I64:$count,
                     TypeAttr:$source_type, TypeAttr:$element_type);
    let results = (outs AnyType:$pointer);
    let hasVerifier = 1;
}

def RawIsAlignedOp : Gloin_Op<"raw_is_aligned", [Pure]> {
    let summary = "Test non-null byte storage against a positive power-of-two byte alignment";
    let arguments = (ins AnyType:$storage, I64:$alignment);
    let results = (outs I1:$aligned);
    let hasVerifier = 1;
}

def RawPlaceOp : Gloin_Op<"raw_place"> {
    let summary = "Check raw storage and initialize one typed value";
    let arguments = (ins AnyType:$storage, I64:$available, AnyType:$initial,
                     TypeAttr:$source_type, TypeAttr:$element_source_type,
                     TypeAttr:$element_type);
    let results = (outs AnyType:$pointer);
    let hasVerifier = 1;
}

def RawPackedPointerOp : Gloin_Op<"raw_packed_pointer", [Pure]> {
    let summary = "View raw bytes as an alignment-one packed record; bounds are caller checked";
    let arguments = (ins AnyType:$storage, TypeAttr:$source_type);
    let results = (outs AnyType:$pointer);
    let hasVerifier = 1;
}

def RawPaddingOp : Gloin_Op<"raw_padding", [Pure]> {
    let summary = "Compute padding for a typed raw storage address";
    let arguments = (ins AnyType:$storage, TypeAttr:$element_type);
    let results = (outs I64:$padding);
    let hasVerifier = 1;
}

def PointerOffsetOp : Gloin_Op<"pointer_offset"> {
    let summary = "Offset a pointer by typed elements, trapping on a null base";
    let arguments = (ins AnyType:$base, AnyType:$offset, TypeAttr:$element_type,
                     TypeAttr:$source_type);
    let results = (outs AnyType:$address);
    let hasVerifier = 1;
}

def RequireNonNullOp : Gloin_Op<"require_nonnull"> {
    let summary = "Require a nullable pointer to be non-null before access";
    let arguments = (ins AnyType:$pointer, TypeAttr:$source_type);
    let results = (outs AnyType:$checked_pointer);
    let hasVerifier = 1;
}

def PointerCompareOp : Gloin_Op<"pointer_compare", [Pure]> {
    let summary = "Compare two checked pointers for equality or inequality";
    let arguments = (ins AnyType:$lhs, AnyType:$rhs, BoolAttr:$not_equal,
                     TypeAttr:$source_type);
    let results = (outs I1:$result);
    let hasVerifier = 1;
}

// Internal copy-direction query, not general source-language pointer ordering.
// True when destination's byte address is above source's. No memory access.
// Either direction is safe for distinct allocations or equal addresses.
def CopyBackwardOp : Gloin_Op<"copy_backward", [Pure]> {
    let arguments = (ins AnyType:$destination, AnyType:$source, TypeAttr:$source_type);
    let results = (outs I1:$result);
    let hasVerifier = 1;
}

def ArrayElementAddressOp : Gloin_Op<"array_element_address"> {
    let summary = "Address a fixed-array element, trapping on an out-of-bounds index";
    let arguments = (ins AnyType:$base, I64:$index, TypeAttr:$array_type,
                     TypeAttr:$source_type);
    let results = (outs AnyType:$address);
    let hasVerifier = 1;
}

def SliceFromArrayOp : Gloin_Op<"slice_from_array"> {
    let summary = "Borrow a checked subrange of fixed-array storage";
    let arguments = (ins AnyType:$base, I64:$start, I64:$end,
                     TypeAttr:$array_type, TypeAttr:$source_type, TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def SliceFromPointerOp : Gloin_Op<"slice_from_pointer"> {
    let summary = "Borrow a checked range of trusted pointer storage";
    let arguments = (ins AnyType:$base, I64:$start, I64:$end,
                     TypeAttr:$source_type, TypeAttr:$layout_type,
                     TypeAttr:$element_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def SliceSubrangeOp : Gloin_Op<"slice_subrange"> {
    let summary = "Borrow a checked subrange of a slice";
    let arguments = (ins AnyType:$base, I64:$start, I64:$end,
                     TypeAttr:$source_type, TypeAttr:$layout_type,
                     TypeAttr:$element_type, BoolAttr:$start_signed, BoolAttr:$end_signed);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def SliceElementAddressOp : Gloin_Op<"slice_element_address"> {
    let summary = "Address a slice element with a bounds check";
    let arguments = (ins AnyType:$base, I64:$index, TypeAttr:$source_type,
                     TypeAttr:$layout_type, TypeAttr:$element_type, BoolAttr:$index_signed);
    let results = (outs AnyType:$address);
    let hasVerifier = 1;
}

def SliceLengthOp : Gloin_Op<"slice_length", [Pure]> {
    let summary = "Read the length of a slice";
    let arguments = (ins AnyType:$base, TypeAttr:$source_type, TypeAttr:$layout_type);
    let results = (outs I64:$length);
    let hasVerifier = 1;
}

def ArenaFillOp : Gloin_Op<"arena_fill"> {
    let summary = "Initialize each element of a typed arena allocation with a captured value";
    let arguments = (ins AnyType:$base, AnyType:$fill, I64:$count,
                     TypeAttr:$source_type, TypeAttr:$element_source_type,
                     TypeAttr:$element_type);
    let hasVerifier = 1;
}

def StackAllocOp : Gloin_Op<"stack_alloc"> {
    let summary = "Reserve one checked local value in the function entry block";
    let arguments = (ins TypeAttr:$element_type, TypeAttr:$source_type);
    let results = (outs AnyType:$address);
    let hasVerifier = 1;
}

def LoadOp : Gloin_Op<"load"> {
    let summary = "Read a checked value from an address";
    let arguments = (ins AnyType:$address, TypeAttr:$source_type,
                     TypeAttr:$layout_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

def StoreOp : Gloin_Op<"store"> {
    let summary = "Write a checked value to an address";
    let arguments = (ins AnyType:$value, AnyType:$address, TypeAttr:$source_type);
    let hasVerifier = 1;
}

def CopyOp : Gloin_Op<"copy"> {
    let summary = "Copy a materialized value's complete representation, including padding";
    let description = [{
      Source and destination have the same source type and layout. Copy all
      storage bytes with memmove semantics; never decode or encode fields.
    }];
    let arguments = (ins AnyType:$source, AnyType:$destination,
                     TypeAttr:$source_type, TypeAttr:$layout_type);
    let hasVerifier = 1;
}

def FieldAddressOp : Gloin_Op<"field_address", [Pure]> {
    let summary = "Address a checked struct field by its verified layout index";
    let arguments = (ins AnyType:$base, TypeAttr:$struct_type, I64Attr:$index,
                     TypeAttr:$source_type, TypeAttr:$field_source_type);
    let results = (outs AnyType:$address);
    let hasVerifier = 1;
}

def ExtractFieldOp : Gloin_Op<"extract_field", [Pure]> {
    let summary = "Read a field from a checked struct value";
    let arguments = (ins AnyType:$aggregate, I64Attr:$index,
                     TypeAttr:$source_type, TypeAttr:$layout_type,
                     TypeAttr:$field_source_type);
    let results = (outs AnyType:$value);
    let hasVerifier = 1;
}

// Yield Op (for blocks)
def YieldOp : Gloin_Op<"yield", [Pure, Terminator]> {
    let summary = "Yield values from a region";
    let arguments = (ins Variadic<AnyType>:$results);
    // let assemblyFormat = "attr-dict ($results^ `:` type($results))?";
}

// If Op
def IfOp : Gloin_Op<"if", [RecursiveMemoryEffects, NoRegionArguments]> {
    let summary = "If statement";
    let arguments = (ins I1:$condition);
    let regions = (region SizedRegion<1>:$thenRegion, AnyRegion:$elseRegion);
    
    // let assemblyFormat = "$condition $thenRegion (`else` $elseRegion)? attr-dict";
}

// Unless Op (Sugar for If !condition)
def UnlessOp : Gloin_Op<"unless", [RecursiveMemoryEffects, NoRegionArguments]> {
    let summary = "Unless statement (inverted if)";
    let arguments = (ins I1:$condition);
    let regions = (region SizedRegion<1>:$bodyRegion);
    
    // let assemblyFormat = "$condition $bodyRegion attr-dict";
}

// Defer Op
// Executes the region on scope exit
def DeferOp : Gloin_Op<"defer", []> {
    let summary = "Defer execution until scope exit";
    let regions = (region SizedRegion<1>:$bodyRegion);
    // let assemblyFormat = "$bodyRegion attr-dict";
}

// Concurrency Ops
// run engine.compute_heavy_pi(1000000) -> Spawn<T>
def SpawnOp : Gloin_Op<"spawn", [CallOpInterface]> {
    let summary = "Run a spawnable function in a new thread";
    let arguments = (ins FlatSymbolRefAttr:$callee, Variadic<AnyType>:$operands);
    let results = (outs GloinResult:$handle);
    let hasVerifier = 1;
    
    let extraClassDeclaration = [{
        ::mlir::CallInterfaceCallable getCallableForCallee() {
            return (*this)->getAttrOfType<::mlir::SymbolRefAttr>("callee");
        }
        
        void setCalleeFromCallable(::mlir::CallInterfaceCallable callee) {
            (*this)->setAttr("callee", callee.get<::mlir::SymbolRefAttr>());
        }
        
        ::mlir::Operation::operand_range getArgOperands() {
            return getOperands();
        }
        
        ::mlir::MutableOperandRange getArgOperandsMutable() {
            return getOperandsMutable();
        }

        ::mlir::ArrayAttr getArgAttrsAttr() {
          return nullptr;
        }

        ::mlir::ArrayAttr getResAttrsAttr() {
          return nullptr;
        }

        void setArgAttrsAttr(::mlir::ArrayAttr attrs) {
          // No-op for now or throw error if not supported
        }

        void setResAttrsAttr(::mlir::ArrayAttr attrs) {
           // No-op
        }

        ::mlir::Attribute removeArgAttrsAttr() {
            return nullptr;
        }

        ::mlir::Attribute removeResAttrsAttr() {
            return nullptr;
        }
    }];
}

def WorkerSlotsOp : Gloin_Op<"worker_slots"> {
    let summary = "Create private, initially empty fixed worker slots";
    let results = (outs GloinArray:$slots);
    let hasVerifier = 1;
}

def WorkerSlotsEndOp : Gloin_Op<"worker_slots_end"> {
    let summary = "End the scope of empty worker slots";
    let arguments = (ins GloinArray:$slots);
    let hasVerifier = 1;
}

def WorkerPutOp : Gloin_Op<"worker_put"> {
    let summary = "Move a fresh launch success into an empty slot";
    let arguments = (ins GloinArray:$slots, I64:$index, GloinSpawn:$handle);
    let hasVerifier = 1;
}

def WorkerTakeOp : Gloin_Op<"worker_take"> {
    let summary = "Consume a live slot for its immediately following join";
    let arguments = (ins GloinArray:$slots, I64:$index);
    let results = (outs GloinSpawn:$handle);
    let hasVerifier = 1;
}

def JoinOp : Gloin_Op<"join", []> {
    let summary = "Consume one successful worker launch and collect its outcome";
    let hasVerifier = 1;
    let arguments = (ins GloinSpawn:$handle, TypeAttr:$layout_type);
    let results = (outs GloinResult:$result); 
    // let assemblyFormat = "$handle attr-dict `:` type($handle) `->` type($result)";
}

def ScheduleOp : Gloin_Op<"schedule"> {
    let arguments = (ins GloinPointer:$executor, FlatSymbolRefAttr:$callee, Variadic<AnyType>:$inputs);
    let results = (outs GloinResult:$handle);
    let hasVerifier = 1;
}
def TaskDeferOp : Gloin_Op<"task_defer"> {
    let summary = "Capture a synchronous call for the terminal exit of this deferred task";
    let arguments = (ins FlatSymbolRefAttr:$callee, Variadic<AnyType>:$captures);
    let hasVerifier = 1;
}
def CancelOp : Gloin_Op<"cancel"> {
    let arguments = (ins GloinPointer:$executor, GloinDeferred:$handle);
    let hasVerifier = 1;
}
def CollectOp : Gloin_Op<"collect"> {
    let arguments = (ins GloinPointer:$executor, GloinDeferred:$handle, TypeAttr:$layout_type);
    let results = (outs GloinResult:$result);
    let hasVerifier = 1;
}
def SuspendReadOp : Gloin_Op<"suspend_read"> {
    let arguments = (ins GloinStruct:$connection, GloinStruct:$deadline);
    let results = (outs GloinResult:$reply);
    let hasVerifier = 1;
}
def SuspendReadIntoOp : Gloin_Op<"suspend_read_into"> {
    let summary = "Read into a checked range of a private byte array in the task frame";
    let arguments = (ins GloinStruct:$connection, GloinSlice:$bytes, GloinStruct:$deadline);
    let results = (outs GloinResult:$reply);
    let hasVerifier = 1;
}
def SuspendWriteOp : Gloin_Op<"suspend_write"> {
    let summary = "Suspend until a stream write from task-owned storage makes progress";
    let arguments = (ins GloinStruct:$connection, GloinSlice:$bytes, GloinStruct:$deadline);
    let results = (outs GloinResult:$reply);
    let hasVerifier = 1;
}

// Async Call Op (for deferred functions)
// def handle: Deferred<Result<T, E>> = fetch_config(...);
def AsyncCallOp : Gloin_Op<"async_call", [CallOpInterface]> {
    let summary = "Call a function asynchronously";
    let arguments = (ins FlatSymbolRefAttr:$callee, Variadic<AnyType>:$operands);
    let results = (outs GloinDeferred:$handle);
    
    let extraClassDeclaration = [{
        ::mlir::CallInterfaceCallable getCallableForCallee() {
            return (*this)->getAttrOfType<::mlir::SymbolRefAttr>("callee");
        }
        
        void setCalleeFromCallable(::mlir::CallInterfaceCallable callee) {
            (*this)->setAttr("callee", callee.get<::mlir::SymbolRefAttr>());
        }
        
        ::mlir::Operation::operand_range getArgOperands() {
            return getOperands();
        }
        
        ::mlir::MutableOperandRange getArgOperandsMutable() {
            return getOperandsMutable();
        }

        ::mlir::ArrayAttr getArgAttrsAttr() {
          return nullptr;
        }

        ::mlir::ArrayAttr getResAttrsAttr() {
          return nullptr;
        }

        void setArgAttrsAttr(::mlir::ArrayAttr attrs) {
          // No-op for now or throw error if not supported
        }

        void setResAttrsAttr(::mlir::ArrayAttr attrs) {
           // No-op
        }

        ::mlir::Attribute removeArgAttrsAttr() {
            return nullptr;
        }

        ::mlir::Attribute removeResAttrsAttr() {
            return nullptr;
        }
    }];
}

// Struct Definition Op (to capture layout)
// def struct Person { ... }
def StructDefOp : Gloin_Op<"struct_def", [Symbol]> {
    let summary = "Define a struct layout";
    let arguments = (ins 
        SymbolNameAttr:$sym_name, 
        BoolAttr:$is_packed,
        TypeArrayAttr:$field_types,
        StrArrayAttr:$field_names,
        // Optional: specific offsets for bit-fields if needed
        OptionalAttr<I64ArrayAttr>:$bit_offsets
    );
    let regions = (region AnyRegion:$body); // Optional body for methods?
}

#endif // GLOIN_OPS
