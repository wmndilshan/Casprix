/**
 * native_link.h - the host tools: assembling and linking native programs
 */
#ifndef CASPRIX_DRIVER_NATIVE_LINK_H
#define CASPRIX_DRIVER_NATIVE_LINK_H

#include <stdbool.h>
#include "compiler/frontend/ast.h"

/** The libraries a program needs besides the managed runtime. */
typedef struct {
    bool gui;          /**< imports lib/skia or lib/android */
    bool full_runtime; /**< declares an extern function that C does not have */
} NativeLinkNeeds;

void native_link_needs_module(NativeLinkNeeds* needs, const char* module_name);
void native_link_needs_statement(NativeLinkNeeds* needs, const Stmt* stmt);

/** Assembles with NASM. @return 0, or 74 after reporting the failure. */
int native_assemble(const char* asm_file_path, const char* obj_file_path);

/**
 * Compiles or links `input` (an object file or generated C) with the libraries
 * the program needs. The executable appears at exe_path only when complete; an
 * older one stays in place on failure. @return 0, or 74 after reporting.
 */
int native_link(const char* input, const char* exe_path, const NativeLinkNeeds* needs);

#endif /* CASPRIX_DRIVER_NATIVE_LINK_H */
