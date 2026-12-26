/**
 * @file options.h
 *
 * The options that can be passed to parsing.
 */
#ifndef PRISM_OPTIONS_H
#define PRISM_OPTIONS_H

#include "prism/compiler/exported.h"
#include "prism/compiler/nodiscard.h"
#include "prism/compiler/nonnull.h"

#include "prism/stringy.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * A scope of locals surrounding the code that is being parsed.
 */
typedef struct pm_options_scope_t pm_options_scope_t;

/**
 * The options that can be passed to the parser.
 */
typedef struct pm_options_t pm_options_t;

/**
 * String literals should not be frozen.
 */
#define PM_OPTIONS_FROZEN_STRING_LITERAL_DISABLED   ((int8_t) -1)

/**
 * String literals may be frozen or mutable depending on the implementation
 * default.
 */
#define PM_OPTIONS_FROZEN_STRING_LITERAL_UNSET      ((int8_t)  0)

/**
 * String literals should be made frozen.
 */
#define PM_OPTIONS_FROZEN_STRING_LITERAL_ENABLED    ((int8_t)  1)

/** The default value for parameters. */
static const uint8_t PM_OPTIONS_SCOPE_FORWARDING_NONE = 0x0;

/** When the scope is forwarding with the * parameter. */
static const uint8_t PM_OPTIONS_SCOPE_FORWARDING_POSITIONALS = 0x1;

/** When the scope is forwarding with the ** parameter. */
static const uint8_t PM_OPTIONS_SCOPE_FORWARDING_KEYWORDS = 0x2;

/** When the scope is forwarding with the & parameter. */
static const uint8_t PM_OPTIONS_SCOPE_FORWARDING_BLOCK = 0x4;

/** When the scope is forwarding with the ... parameter. */
static const uint8_t PM_OPTIONS_SCOPE_FORWARDING_ALL = 0x8;

/**
 * The callback called when additional switches are found in a shebang comment
 * that need to be processed by the runtime.
 *
 * @param options The options struct that may be updated by this callback.
 *   Certain fields will be checked for changes, specifically encoding,
 *   command_line, and frozen_string_literal.
 * @param source The source of the shebang comment.
 * @param length The length of the source.
 * @param shebang_callback_data Any additional data that should be passed along
 *   to the callback.
 */
typedef void (*pm_options_shebang_callback_t)(pm_options_t *options, const uint8_t *source, size_t length, void *shebang_callback_data);

/**
 * A bit representing whether or not the command line -a option was set. -a
 * splits the input line $_ into $F.
 */
static const uint8_t PM_OPTIONS_COMMAND_LINE_A = 0x1;

/**
 * A bit representing whether or not the command line -e option was set. -e
 * allow the user to specify a script to be executed. This is necessary for
 * prism to know because certain warnings are not generated when -e is used.
 */
static const uint8_t PM_OPTIONS_COMMAND_LINE_E = 0x2;

/**
 * A bit representing whether or not the command line -l option was set. -l
 * chomps the input line by default.
 */
static const uint8_t PM_OPTIONS_COMMAND_LINE_L = 0x4;

/**
 * A bit representing whether or not the command line -n option was set. -n
 * wraps the script in a while gets loop.
 */
static const uint8_t PM_OPTIONS_COMMAND_LINE_N = 0x8;

/**
 * A bit representing whether or not the command line -p option was set. -p
 * prints the value of $_ at the end of each loop.
 */
static const uint8_t PM_OPTIONS_COMMAND_LINE_P = 0x10;

/**
 * A bit representing whether or not the command line -x option was set. -x
 * searches the input file for a shebang that includes "ruby".
 */
static const uint8_t PM_OPTIONS_COMMAND_LINE_X = 0x20;

/**
 * Allocate a new options struct. If the options struct cannot be allocated,
 * this function aborts the process.
 *
 * @returns A new options struct with default values. It is the responsibility
 *     of the caller to free this struct using pm_options_free().
 */
PRISM_NODISCARD PRISM_EXPORTED_FUNCTION pm_options_t * pm_options_new(void);

/**
 * Free both the held memory of the given options struct and the struct itself.
 *
 * @param options The options struct to free.
 */
PRISM_EXPORTED_FUNCTION void pm_options_free(pm_options_t *options) PRISM_NONNULL(1);

/**
 * Set the shebang callback option on the given options struct.
 *
 * @param options The options struct to set the shebang callback on.
 * @param shebang_callback The shebang callback to set.
 * @param shebang_callback_data Any additional data that should be passed along
 *   to the callback.
 */
PRISM_EXPORTED_FUNCTION void pm_options_shebang_callback_set(pm_options_t *options, pm_options_shebang_callback_t shebang_callback, void *shebang_callback_data) PRISM_NONNULL(1);

/**
 * Get the filepath option on the given options struct.
 *
 * @param options The options struct to get the filepath from.
 * @returns The filepath.
 */
PRISM_EXPORTED_FUNCTION const pm_string_t * pm_options_filepath(const pm_options_t *options) PRISM_NONNULL(1);

/**
 * Set the filepath option on the given options struct.
 *
 * @param options The options struct to set the filepath on.
 * @param filepath The filepath to set.
 * @param length The length of the filepath in bytes.
 */
PRISM_EXPORTED_FUNCTION void pm_options_filepath_set(pm_options_t *options, const char *filepath, size_t length) PRISM_NONNULL(1);

/**
 * Set the encoding of the filepath. The caller owns the canonical encoding
 * name and must keep it alive while the parser is in use.
 * When omitted, the filepath uses the source encoding.
 *
 * @param options The options to configure.
 * @param name The canonical name of the filepath encoding.
 * @param length The length of the encoding name in bytes.
 * @param ascii_compatible Whether the encoding is ASCII-compatible.
 */
PRISM_EXPORTED_FUNCTION void pm_options_filepath_encoding_set(pm_options_t *options, const char *name, size_t length, bool ascii_compatible) PRISM_NONNULL(1, 2);

/**
 * Set the line option on the given options struct.
 *
 * @param options The options struct to set the line on.
 * @param line The line to set.
 */
PRISM_EXPORTED_FUNCTION void pm_options_line_set(pm_options_t *options, int32_t line) PRISM_NONNULL(1);

/**
 * Set the encoding option on the given options struct.
 *
 * @param options The options struct to set the encoding on.
 * @param encoding The encoding to set.
 * @param length The length of the encoding name in bytes.
 */
PRISM_EXPORTED_FUNCTION void pm_options_encoding_set(pm_options_t *options, const char *encoding, size_t length) PRISM_NONNULL(1);

/**
 * Set the encoding_locked option on the given options struct.
 *
 * @param options The options struct to set the encoding_locked value on.
 * @param encoding_locked The encoding_locked value to set.
 */
PRISM_EXPORTED_FUNCTION void pm_options_encoding_locked_set(pm_options_t *options, bool encoding_locked) PRISM_NONNULL(1);

/**
 * Set the frozen string literal option on the given options struct.
 *
 * @param options The options struct to set the frozen string literal value on.
 * @param frozen_string_literal The frozen string literal value to set.
 */
PRISM_EXPORTED_FUNCTION void pm_options_frozen_string_literal_set(pm_options_t *options, bool frozen_string_literal) PRISM_NONNULL(1);

/**
 * Sets the command line option on the given options struct.
 *
 * @param options The options struct to set the command line option on.
 * @param command_line The command_line value to set.
 */
PRISM_EXPORTED_FUNCTION void pm_options_command_line_set(pm_options_t *options, uint8_t command_line) PRISM_NONNULL(1);

/**
 * Set the version option on the given options struct by parsing the given
 * string. If the string contains an invalid option, this returns false.
 * Otherwise, it returns true.
 *
 * @param options The options struct to set the version on.
 * @param version The version to set.
 * @param length The length of the version string.
 * @returns Whether or not the version was parsed successfully.
 */
PRISM_EXPORTED_FUNCTION bool pm_options_version_set(pm_options_t *options, const char *version, size_t length) PRISM_NONNULL(1);

/**
 * Check whether prism supports the given version of Ruby, written the way that
 * pm_options_version_set reads it, such as "3.4", "4.0.1", or "latest".
 *
 * @param version The version to check.
 * @param length The length of the version string.
 * @returns Whether or not prism supports the version.
 */
PRISM_EXPORTED_FUNCTION bool pm_options_version_supported_p(const char *version, size_t length) PRISM_NONNULL(1);

/**
 * Set the version option on the given options struct to the lowest version of
 * Ruby that prism supports.
 *
 * @param options The options struct to set the version on.
 */
PRISM_EXPORTED_FUNCTION void pm_options_version_set_lowest(pm_options_t *options) PRISM_NONNULL(1);

/**
 * Set the version option on the given options struct to the highest version of
 * Ruby that prism supports.
 *
 * @param options The options struct to set the version on.
 */
PRISM_EXPORTED_FUNCTION void pm_options_version_set_highest(pm_options_t *options) PRISM_NONNULL(1);

/**
 * Set the main script option on the given options struct.
 *
 * @param options The options struct to set the main script value on.
 * @param main_script The main script value to set.
 */
PRISM_EXPORTED_FUNCTION void pm_options_main_script_set(pm_options_t *options, bool main_script) PRISM_NONNULL(1);

/**
 * Set the partial script option on the given options struct.
 *
 * @param options The options struct to set the partial script value on.
 * @param partial_script The partial script value to set.
 */
PRISM_EXPORTED_FUNCTION void pm_options_partial_script_set(pm_options_t *options, bool partial_script) PRISM_NONNULL(1);

/**
 * Get the freeze option on the given options struct.
 *
 * @param options The options struct to get the freeze value from.
 * @returns The freeze value.
 */
PRISM_EXPORTED_FUNCTION bool pm_options_freeze(const pm_options_t *options) PRISM_NONNULL(1);

/**
 * Set the freeze option on the given options struct.
 *
 * @param options The options struct to set the freeze value on.
 * @param freeze The freeze value to set.
 */
PRISM_EXPORTED_FUNCTION void pm_options_freeze_set(pm_options_t *options, bool freeze) PRISM_NONNULL(1);

/**
 * Get the attach_comments option on the given options struct.
 *
 * @param options The options struct to get the attach_comments value from.
 * @returns The attach_comments value.
 */
PRISM_EXPORTED_FUNCTION bool pm_options_attach_comments(const pm_options_t *options) PRISM_NONNULL(1);

/**
 * Set the attach_comments option on the given options struct. When this is
 * set, the parser's comment list is sorted by start offset after parsing and
 * every comment is assigned an owning node. Without it, comments are left in
 * the order they were lexed and no nodes own any comments.
 *
 * @param options The options struct to set the attach_comments value on.
 * @param attach_comments The attach_comments value to set.
 */
PRISM_EXPORTED_FUNCTION void pm_options_attach_comments_set(pm_options_t *options, bool attach_comments) PRISM_NONNULL(1);

/**
 * Get the raise_error option on the given options struct.
 *
 * @param options The options struct to get the raise_error value from.
 * @returns The raise_error value.
 */
PRISM_EXPORTED_FUNCTION uint8_t pm_options_raise_error(const pm_options_t *options) PRISM_NONNULL(1);

/**
 * Set the raise_error option on the given options struct.
 *
 * @param options The options struct to set the raise_error value on.
 * @param raise_error The raise_error value to set.
 */
PRISM_EXPORTED_FUNCTION void pm_options_raise_error_set(pm_options_t *options, uint8_t raise_error) PRISM_NONNULL(1);

/**
 * Set the stack_budget option on the given options struct. This is the number
 * of bytes of C stack that the parser may use, measured from where pm_parse is
 * called. Deeply nested input that would go past it produces a
 * PM_ERR_STACK_EXHAUSTED error instead of overflowing the stack. That error
 * has PM_ERROR_LEVEL_STACK rather than PM_ERROR_LEVEL_SYNTAX, since the same
 * source may parse with a larger budget, and it is reported once per parse.
 * Callers should pass less than the stack they actually have left, since the
 * parser checks the budget between frames rather than inside every one, and
 * anything that walks the tree afterward recurses on the same stack. A budget
 * of 0 leaves no room for any expression. A budget of SIZE_MAX (the default)
 * disables the check, leaving PRISM_DEPTH_MAXIMUM as the only bound, which
 * assumes a stack of roughly 8MB.
 *
 * @param options The options struct to set the stack_budget value on.
 * @param stack_budget The stack_budget value to set, in bytes, or SIZE_MAX for
 *     no budget.
 */
PRISM_EXPORTED_FUNCTION void pm_options_stack_budget_set(pm_options_t *options, size_t stack_budget) PRISM_NONNULL(1);

/**
 * Allocate and zero out the scopes array on the given options struct.
 *
 * @param options The options struct to initialize the scopes array on.
 * @param scopes_count The number of scopes to allocate.
 * @returns Whether the scopes array was initialized successfully. Returns
 *     false if its size overflows or allocation fails.
 */
PRISM_EXPORTED_FUNCTION bool pm_options_scopes_init(pm_options_t *options, size_t scopes_count) PRISM_NONNULL(1);

/**
 * Return a constant pointer to the scope at the given index within the given
 * options.
 *
 * @param options The options struct to get the scope from.
 * @param index The index of the scope to get.
 * @returns A constant pointer to the scope at the given index.
 */
PRISM_EXPORTED_FUNCTION const pm_options_scope_t * pm_options_scope(const pm_options_t *options, size_t index) PRISM_NONNULL(1);

/**
 * Return a mutable pointer to the scope at the given index within the given
 * options.
 *
 * @param options The options struct to get the scope from.
 * @param index The index of the scope to get.
 * @returns A mutable pointer to the scope at the given index.
 */
PRISM_EXPORTED_FUNCTION pm_options_scope_t * pm_options_scope_mut(pm_options_t *options, size_t index) PRISM_NONNULL(1);

/**
 * Create a new options scope struct. This will hold a set of locals that are in
 * scope surrounding the code that is being parsed. If the scope was unable to
 * allocate its locals, this function will abort the process.
 *
 * @param scope The scope struct to initialize.
 * @param locals_count The number of locals to allocate.
 */
PRISM_EXPORTED_FUNCTION void pm_options_scope_init(pm_options_scope_t *scope, size_t locals_count) PRISM_NONNULL(1);

/**
 * Return a constant pointer to the local at the given index within the given
 * scope.
 *
 * @param scope The scope struct to get the local from.
 * @param index The index of the local to get.
 * @returns A constant pointer to the local at the given index.
 */
PRISM_EXPORTED_FUNCTION const pm_string_t * pm_options_scope_local(const pm_options_scope_t *scope, size_t index) PRISM_NONNULL(1);

/**
 * Return a mutable pointer to the local at the given index within the given
 * scope, for setting the local's name with pm_string_init. The parser copies
 * the name when it is created, so its bytes must remain valid until then.
 *
 * @param scope The scope struct to get the local from.
 * @param index The index of the local to get.
 * @returns A mutable pointer to the local at the given index.
 */
PRISM_EXPORTED_FUNCTION pm_string_t * pm_options_scope_local_mut(pm_options_scope_t *scope, size_t index) PRISM_NONNULL(1);

/**
 * Set the forwarding option on the given scope struct.
 *
 * @param scope The scope struct to set the forwarding on.
 * @param forwarding The forwarding value to set.
 */
PRISM_EXPORTED_FUNCTION void pm_options_scope_forwarding_set(pm_options_scope_t *scope, uint8_t forwarding) PRISM_NONNULL(1);

#ifdef __cplusplus
}
#endif

#endif
