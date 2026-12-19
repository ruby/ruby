#include <naraku/error.h>

#include <naraku/internal/error_messages.h>

#include <stddef.h>

#define MESSAGE_CASE(code, message) \
  case code:                        \
    return (const uint8_t*)(message);

const uint8_t* nk_error_message(nk_error_t err) {
  switch (err) {
    case NK_SUCCESS:
      return NULL;
      INK_PARSER_ERROR_MESSAGES(MESSAGE_CASE)
      INK_NON_PARSER_ERROR_MESSAGES(MESSAGE_CASE)
  }

  return (const uint8_t*)"BUG: unknown error";
}

const uint8_t* nk_warning_message(nk_warning_t warning) {
  switch (warning) { INK_WARNING_MESSAGES(MESSAGE_CASE) }

  return (const uint8_t*)"BUG: unknown warning";
}
