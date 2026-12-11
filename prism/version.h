/**
 * @file version.h
 *
 * The version of the Prism library.
 */
#ifndef PRISM_VERSION_H
#define PRISM_VERSION_H

#include "prism/compiler/exported.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * The major version of the Prism library as an int.
 */
#define PRISM_VERSION_MAJOR 2

/**
 * The minor version of the Prism library as an int.
 */
#define PRISM_VERSION_MINOR 3

/**
 * The patch version of the Prism library as an int.
 */
#define PRISM_VERSION_PATCH 0

/**
 * The version of the Prism library as a constant string.
 */
#define PRISM_VERSION "2.3.0"

/**
 * Compatibility version for syntax tree structure and node ID assignment.
 * See docs/ast_version.md for the release history and bump criteria.
 */
#define PRISM_AST_VERSION 18

/**
 * The prism version and the serialization format.
 *
 * @returns The prism version as a constant string.
 */
PRISM_EXPORTED_FUNCTION const char * pm_version(void);

/**
 * @returns the AST version of the linked parser.
 */
PRISM_EXPORTED_FUNCTION uint32_t pm_ast_version(void);

#ifdef __cplusplus
}
#endif

#endif
