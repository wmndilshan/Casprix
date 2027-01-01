/* How values of enums with payloads are stored.
 *
 * Every value is one machine word. A variant whose payload is small enough is
 * in the word itself, without an object:
 *
 *     bit 0        1
 *     bits 1..7    position of the variant in the declaration
 *     bits 8..     the values, one after the other, the first one lowest
 *
 * Every other variant is an object, and the word points to it. Objects are at
 * even addresses (see arc_is_object), so bit 0 tells the two apart. An object
 * has the position times two in its tag field. Read either way, the result is
 * the `code` of the variant, so a word can never pass for a variant that is an
 * object and have its bits taken for an address. 0 is neither; it is the empty
 * reference, as for other objects.
 *
 * If no variant of an enum needs an object, its values are numbers for all the
 * rest of the compiler: nothing retains, releases or scans them. */
#include "mir_lower_internal.h"

enum { WORD_BITS = 64, CODE_BITS = 8, PLAIN_ENUM_BITS = 32 };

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

/* An enum that contains itself finds the unfinished entry and is an object
 * there. That does not depend on where the search began: no enum on such a
 * circle can be a word. */
static void choose_storage(MirLowerCtx* ctx, ClassSymbol* type) {
    bool all = true;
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
        if (bits > WORD_BITS) all = false;
        else if (bits > type->word_bits) type->word_bits = bits;
    }
    if (all) type->storage = ENUM_STORAGE_WORD;
}

static bool variant_is_word(MirLowerCtx* ctx, ClassSymbol* variant) {
    (void)is_word(ctx, variant->parent); /* decides for the variants too */
    return variant->storage == ENUM_STORAGE_WORD;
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

MirValueId mir_lower_variant_code(MirLowerCtx* ctx, ClassSymbol* variant) {
    return number(ctx, (uint64_t)variant->variant_index * 2 + variant_is_word(ctx, variant));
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
    if (!variant_is_word(ctx, variant)) return MIR_VALUE_NONE;
    word = mir_lower_variant_code(ctx, variant);
    for (int i = 0; i < variant->field_count; i++) {
        MirValueId bits = value_bits(ctx, values[i], &variant->fields[i]);
        word = mir_build_or(&ctx->builder, word,
                            mir_build_shl(&ctx->builder, bits, number(ctx, (uint64_t)at)));
        at += payload_bits(ctx, &variant->fields[i]);
    }
    if (is_word(ctx, variant->parent)) return word;
    return mir_build_bitcast(&ctx->builder, word,
                             mir_type_ptr(ctx->module, mir_type_i8(ctx->module)));
}

MirValueId mir_lower_variant_value(MirLowerCtx* ctx, MirValueId value, ClassSymbol* variant,
                                   int index) {
    const FieldSymbol* field = &variant->fields[index];
    int at = CODE_BITS;
    if (!variant_is_word(ctx, variant))
        return mir_build_load(&ctx->builder, mir_lower_class_field(ctx, value, field, NULL),
                              mir_lower_named_type(ctx, field->type, field->class_name));
    if (!is_word(ctx, variant->parent))
        value = mir_build_bitcast(&ctx->builder, value, mir_lower_type(ctx, TYPE_U64));
    for (int i = 0; i < index; i++) at += payload_bits(ctx, &variant->fields[i]);
    return value_from_bits(ctx, mir_build_ushr(&ctx->builder, value, number(ctx, (uint64_t)at)),
                           field, payload_bits(ctx, field));
}

MirValueId mir_lower_enum_code(MirLowerCtx* ctx, MirValueId value, ClassSymbol* type) {
    MirBuilder* b = &ctx->builder;
    MirType* word = mir_lower_type(ctx, TYPE_U64);
    const bool never_object = is_word(ctx, type);
    MirBlock* in_word = mir_function_add_block(b->func, "enum.word");
    MirBlock* in_object = mir_function_add_block(b->func, "enum.object");
    MirBlock* end = never_object ? NULL : mir_function_add_block(b->func, "enum.code");
    MirValueId code = never_object ? MIR_VALUE_NONE : mir_build_alloca(b, word);
    MirValueId bits = never_object ? value : mir_build_bitcast(b, value, word);
    MirValueId object, place;

    mir_build_condbr(b, mir_build_cmp_ne(b, mir_build_and(b, bits, number(ctx, 1)),
                                         number(ctx, 0)), in_word, in_object);
    mir_builder_set_block(b, in_object);
    object = never_object
        ? mir_build_bitcast(b, value, mir_type_ptr(ctx->module, mir_type_i8(ctx->module))) : value;
    place = mir_build_checked(b,
        mir_lower_class_field(ctx, object, find_field(type, ENUM_TAG_FIELD), NULL));
    if (never_object) {
        mir_build_unreachable(b, MIR_TRAP_ENUM); /* neither a word nor empty */
    } else {
        mir_build_store(b, code, mir_build_load(b, place, word));
        mir_build_br(b, end);
    }

    mir_builder_set_block(b, in_word);
    bits = mir_build_and(b, bits, number(ctx, (1 << CODE_BITS) - 1));
    if (never_object) return bits;
    mir_build_store(b, code, bits);
    mir_build_br(b, end);
    mir_builder_set_block(b, end);
    return mir_build_load(b, code, word);
}
