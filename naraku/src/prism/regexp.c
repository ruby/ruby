#include <naraku_prism.h>
#include <naraku/internal/syntax.h>

nk_prism_regexp_result_t nk_prism_parse_regexp(
  const uint8_t* pattern_bytes,
  size_t pattern_bytes_len,
  const nk_prism_encoding_t* enc,
  nk_parser_options_t options,
  bool fixed_encoding,
  bool no_encoding,
  const nk_prism_regexp_callbacks_t* callbacks
) {
  nk_parse_light_callbacks_t light_callbacks = {0};
  if (callbacks != NULL) {
    light_callbacks = (nk_parse_light_callbacks_t){
      .data = callbacks->data,
      .warning = callbacks->warning,
      .named_capture = callbacks->named_capture,
      .error = callbacks->error,
    };
  }
  nk_parse_light_result_t result = ink_parse_light_by_scheme(
    pattern_bytes,
    pattern_bytes_len,
    enc->scheme,
    options,
    fixed_encoding,
    no_encoding,
    NULL,
    &light_callbacks
  );
  return (nk_prism_regexp_result_t){
    .error = result.error,
    .error_offset = result.error_offset,
    .error_length = result.error_length,
    .num_capture_groups = result.num_capture_groups,
    .has_named_captures = result.has_named_captures,
    .encoding = result.encoding,
  };
}

nk_prism_fragments_result_t nk_prism_parse_regexp_fragments(
  const nk_fragment_t* fragments,
  size_t fragments_len,
  const nk_prism_encoding_t* enc,
  nk_parser_options_t options,
  bool fixed_encoding,
  bool no_encoding,
  const nk_prism_fragments_callbacks_t* callbacks
) {
  nk_parse_fragments_callbacks_t fragments_callbacks = {0};
  if (callbacks != NULL) {
    fragments_callbacks = (nk_parse_fragments_callbacks_t){.data = callbacks->data, .error = callbacks->error};
  }
  nk_parse_fragments_result_t result = ink_parse_fragments_by_scheme(
    fragments,
    fragments_len,
    enc->scheme,
    options,
    fixed_encoding,
    no_encoding,
    &fragments_callbacks
  );
  return (nk_prism_fragments_result_t){
    .error = result.error,
    .error_fragment_index = result.error_fragment_index,
    .error_offset = result.error_offset,
    .error_length = result.error_length,
  };
}
