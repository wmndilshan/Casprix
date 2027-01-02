/* How values of enums with payloads are stored.
 *
 * Every value is one machine word. A variant whose payload is small enough is
 * in the word itself, without an object:
 *
 *     bit 0        1
 *     bits 1..7    position of the variant in the declaration
 *     bits 8..     the values, one after the other, the first one lowest
 *
 * The first three variants whose only payload is a reference are that reference,
 * with the variant in bits that are 0 in every address (ARC_TAG_BITS in arc.h):
 *
 *     bit 0        0
 *     bits 1, 2    1, 2 or 3 for these variants
 *     bits 3..     the address, or 0 if the payload is an empty reference
 *
 * The value owns what its payload owned. Retaining, releasing and scanning work on
 * the object behind it; arc_object finds it.
 *
 * Every other variant is an object, and the word is its plain address. It has the
 * position times eight in its tag field. Each form gives the `code` of the variant:
 * odd, 2 to 6, or divisible by 8, which is checked where the tag is read. A value
 * can therefore never pass for a variant of another form and have its bits taken for
 * an address. 0 is none of them; it is the empty reference, as for other objects.
 *
 * If no variant of an enum refers to an object, its values are numbers for all the
 * rest of the compiler: nothing retains, releases or scans them. */
#include "mir_lower_internal.h"

enum { WORD_BITS = 64, CODE_BITS = 8, PLAIN_ENUM_BITS = 32,
       FIRST_TAG = 2, TAG_BITS = 6 /* ARC_TAG_BITS in runtime/memory/arc.h */ };

static ClassSymbol* find_type(MirLowerCtx* ctx, const char* name) {
    return name && ctx->symtable ? lookup_class(ctx->symtable, name) : NULL;
}

static void choose_storage(MirLowerCtx* ctx, ClassSymbol* type);

static bool is_word(MirLowerCtx* ctx, ClassSymbol* type) {
    if (type->storage == ENUM_STORAGE_UNKNOWN) choose_storage(ctx, type);
    return type->storage == ENUM_STORAGE_WORD;
}

/* Bits a value needs in the word of its enum, 0 if it cannot be there. */
static int payload_bits(MirLowerCtx* ctx, const FieldSymbol* field) {
    ClassSymbol* type;
    switch (field->type) {
        case TYPE_BOOL: return 1;
        case TYPE_CHAR: case TYPE_I8: case TYPE_U8: return 8;
        case TYPE_I16: case TYPE_U16: return 16;
        case TYPE_I32: case TYPE_U32: return 32;
        case TYPE_CLASS:
            type = find_type(ctx, field->class_name);
            if (!type) return 0;
            if (type->is_enum) return PLAIN_ENUM_BITS;
            return type->has_payloads && is_word(ctx, type) ? type->word_bits : 0;
        default: return 0;
    }
}

/* A payload whose word is the plain address of an object, or empty. The word of
 * another enum uses the tag bits itself. */
static bool is_plain_reference(MirLowerCtx* ctx, const FieldSymbol* field) {
    if (field->type == TYPE_CLASS) {
        const ClassSymbol* type = find_type(ctx, field->class_name);
        if (!type || type->has_payloads) return false;
    }
    return mir_lower_type_is_arc_class(ctx, field->type, field->class_name);
}

/* An enum that contains itself finds the unfinished entry and is an object
 * there. That does not depend on where the search began: no enum on such a
 * circle can be a word. */
static void choose_storage(MirLowerCtx* ctx, ClassSymbol* type) {
    bool all = true;
    int tag = FIRST_TAG;
    type->storage = ENUM_STORAGE_OBJECT;
    type->word_bits = CODE_BITS;
    for (int i = 0; i < type->enum_variant_count; i++) {
        ClassSymbol* variant = lookup_variant(ctx->symtable, type, type->enum_variants[i]);
        int bits = type->enum_variant_count <= 1 << (CODE_BITS - 1) ? CODE_BITS : WORD_BITS + 1;
        if (!variant) return; /* a template has no values */
        for (int j = 0; j < variant->field_count && bits <= WORD_BITS; j++) {
            const int more = payload_bits(ctx, &variant->fields[j]);
            bits = more ? bits + more : WORD_BITS + 1;
        }
        variant->storage = bits <= WORD_BITS ? ENUM_STORAGE_WORD : ENUM_STORAGE_OBJECT;
        if (variant->field_count == 1 && tag <= TAG_BITS &&
            is_plain_reference(ctx, &variant->fields[0])) {
            variant->storage = ENUM_STORAGE_TAGGED;
            variant->reference_tag = tag;
            tag += FIRST_TAG;
        }
        if (bits > WORD_BITS) all = false;
        else if (bits > type->word_bits) type->word_bits = bits;
    }
    if (all) type->storage = ENUM_STORAGE_WORD;
}

static bool variant_is(MirLowerCtx* ctx, ClassSymbol* variant, int storage) {
    (void)is_word(ctx, variant->parent); /* decides for the variants too */
    return (int)variant->storage == storage;
}

static bool has_variant(MirLowerCtx* ctx, ClassSymbol* type, int storage) {
    for (int i = 0; i < type->enum_variant_count; i++) {
        ClassSymbol* variant = lookup_variant(ctx->symtable, type, type->enum_variants[i]);
        if (variant && variant_is(ctx, variant, storage)) return true;
    }
    return false;
}

MirType* mir_lower_enum_type(MirLowerCtx* ctx, const char* name) {
    ClassSymbol* type = find_type(ctx, name);
    if (!type) return NULL;
    if (type->is_enum) return mir_type_i64(ctx->module);
    return type->has_payloads && is_word(ctx, type) ? mir_lower_type(ctx, TYPE_U64) : NULL;
}

static MirValueId number(MirLowerCtx* ctx, uint64_t value) {
    return mir_build_const_int(&ctx->builder, (int64_t)value, mir_lower_type(ctx, TYPE_U64));
}

static MirValueId as_word(MirLowerCtx* ctx, MirValueId reference) {
    return mir_build_bitcast(&ctx->builder, reference, mir_lower_type(ctx, TYPE_U64));
}

static MirValueId as_reference(MirLowerCtx* ctx, MirValueId word) {
    return mir_build_bitcast(&ctx->builder, word,
                             mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
}

MirValueId mir_lower_variant_code(MirLowerCtx* ctx, ClassSymbol* variant) {
    const uint64_t position = (uint64_t)variant->variant_index;
    if (variant_is(ctx, variant, ENUM_STORAGE_TAGGED))
        return number(ctx, (uint64_t)variant->reference_tag);
    return number(ctx, variant_is(ctx, variant, ENUM_STORAGE_WORD) ? position * 2 + 1
                                                                   : position * 8);
}

/* The bits of a payload value, the others 0. */
static MirValueId value_bits(MirLowerCtx* ctx, MirValueId value, const FieldSymbol* field) {
    MirType* word = mir_lower_type(ctx, TYPE_U64);
    DataType bits;
    switch (field->type) {
        case TYPE_BOOL: return mir_build_zext(&ctx->builder, value, word);
        case TYPE_CLASS:
            if (!find_type(ctx, field->class_name)->is_enum) return value;
            bits = TYPE_U32;
            break;
        case TYPE_CHAR: case TYPE_I8: case TYPE_U8: bits = TYPE_U8; break;
        case TYPE_I16: case TYPE_U16: bits = TYPE_U16; break;
        default: bits = TYPE_U32; break;
    }
    return mir_build_zext(&ctx->builder,
        mir_build_trunc(&ctx->builder, value, mir_lower_type(ctx, bits)), word);
}

static MirValueId value_from_bits(MirLowerCtx* ctx, MirValueId bits, const FieldSymbol* field,
                                  int width) {
    MirType* type = mir_lower_named_type(ctx, field->type, field->class_name);
    if (field->type == TYPE_BOOL)
        return mir_build_cmp_ne(&ctx->builder,
            mir_build_and(&ctx->builder, bits, number(ctx, 1)), number(ctx, 0));
    if (field->type != TYPE_CLASS) return mir_build_trunc(&ctx->builder, bits, type);
    if (find_type(ctx, field->class_name)->is_enum)
        return mir_build_sext(&ctx->builder,
            mir_build_trunc(&ctx->builder, bits, mir_lower_type(ctx, TYPE_I32)), type);
    /* A nested word is at most 56 bits wide. */
    return mir_build_and(&ctx->builder, bits, number(ctx, (UINT64_C(1) << width) - 1));
}

MirValueId mir_lower_variant_word(MirLowerCtx* ctx, ClassSymbol* variant,
                                  const MirValueId* values) {
    MirValueId word;
    int at = CODE_BITS;
    if (variant_is(ctx, variant, ENUM_STORAGE_TAGGED))
        return as_reference(ctx, mir_build_or(&ctx->builder, as_word(ctx, values[0]),
                                              mir_lower_variant_code(ctx, variant)));
    if (!variant_is(ctx, variant, ENUM_STORAGE_WORD)) return MIR_VALUE_NONE;
    word = mir_lower_variant_code(ctx, variant);
    for (int i = 0; i < variant->field_count; i++) {
        MirValueId bits = value_bits(ctx, values[i], &variant->fields[i]);
        word = mir_build_or(&ctx->builder, word,
                            mir_build_shl(&ctx->builder, bits, number(ctx, (uint64_t)at)));
        at += payload_bits(ctx, &variant->fields[i]);
    }
    if (is_word(ctx, variant->parent)) return word;
    return as_reference(ctx, word);
}

MirValueId mir_lower_variant_value(MirLowerCtx* ctx, MirValueId value, ClassSymbol* variant,
                                   int index) {
    const FieldSymbol* field = &variant->fields[index];
    int at = CODE_BITS;
    if (variant_is(ctx, variant, ENUM_STORAGE_TAGGED))
        return as_reference(ctx, mir_build_and(&ctx->builder, as_word(ctx, value),
                                               number(ctx, ~(uint64_t)TAG_BITS)));
    if (!variant_is(ctx, variant, ENUM_STORAGE_WORD))
        return mir_build_load(&ctx->builder, mir_lower_class_field(ctx, value, field, NULL),
                              mir_lower_named_type(ctx, field->type, field->class_name));
    if (!is_word(ctx, variant->parent))
        value = as_word(ctx, value);
    for (int i = 0; i < index; i++) at += payload_bits(ctx, &variant->fields[i]);
    return value_from_bits(ctx, mir_build_ushr(&ctx->builder, value, number(ctx, (uint64_t)at)),
                           field, payload_bits(ctx, field));
}

MirValueId mir_lower_enum_code(MirLowerCtx* ctx, MirValueId value, ClassSymbol* type) {
    MirBuilder* b = &ctx->builder;
    MirType* word = mir_lower_type(ctx, TYPE_U64);
    const bool only_words = is_word(ctx, type);
    const bool has_objects = has_variant(ctx, type, ENUM_STORAGE_OBJECT);
    MirBlock* in_word = mir_function_add_block(b->func, "enum.word");
    MirBlock* in_object = mir_function_add_block(b->func, "enum.object");
    MirBlock* end = only_words ? NULL : mir_function_add_block(b->func, "enum.code");
    MirValueId code = only_words ? MIR_VALUE_NONE : mir_build_alloca(b, word);
    MirValueId bits = only_words ? value : as_word(ctx, value);
    MirValueId place;
    MirBlock* in_reference = in_object;

    if (has_variant(ctx, type, ENUM_STORAGE_TAGGED))
        in_reference = mir_function_add_block(b->func, "enum.reference");
    mir_build_condbr(b, mir_build_cmp_ne(b, mir_build_and(b, bits, number(ctx, 1)),
                                         number(ctx, 0)), in_word, in_reference);
    if (in_reference != in_object) {
        MirValueId tag;
        mir_builder_set_block(b, in_reference);
        tag = mir_build_and(b, bits, number(ctx, TAG_BITS));
        mir_build_store(b, code, tag);
        mir_build_condbr(b, mir_build_cmp_ne(b, tag, number(ctx, 0)), end, in_object);
    }

    mir_builder_set_block(b, in_object);
    place = mir_build_checked(b, mir_lower_class_field(ctx,
        only_words ? as_reference(ctx, value) : value, find_field(type, ENUM_TAG_FIELD), NULL));
    if (has_objects) {
        /* A spoiled tag must not pass for a variant of another form. */
        MirBlock* spoiled = mir_function_add_block(b->func, "enum.spoiled");
        MirValueId tag = mir_build_load(b, place, word);
        mir_build_store(b, code, tag);
        mir_build_condbr(b, mir_build_cmp_eq(b, mir_build_and(b, tag, number(ctx, 7)),
                                             number(ctx, 0)), end, spoiled);
        mir_builder_set_block(b, spoiled);
        mir_build_unreachable(b, MIR_TRAP_ENUM);
    } else {
        mir_build_unreachable(b, MIR_TRAP_ENUM); /* neither a variant nor empty */
    }

    mir_builder_set_block(b, in_word);
    bits = mir_build_and(b, bits, number(ctx, (1 << CODE_BITS) - 1));
    if (only_words) return bits;
    mir_build_store(b, code, bits);
    mir_build_br(b, end);
    mir_builder_set_block(b, end);
    return mir_build_load(b, code, word);
}
