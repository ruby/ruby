#include <naraku/internal/allocator.h>
#include <naraku/internal/engine/engine.h>
#include <naraku/internal/engine/nfa.h>

#include <string.h>

nk_error_t ink_program_make_cache(const nk_program_t* prog, ink_program_cache_t** out) {
  ink_program_cache_t* cache = NARAKU_XMALLOC(sizeof(ink_program_cache_t));
  if (cache == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  memset(cache, 0, sizeof(*cache));
  // The rows of the transitions are counted in 32 bits.
  size_t dfa_limit = prog->max_dfa_cache_size < UINT32_MAX ? prog->max_dfa_cache_size : UINT32_MAX;
  for (size_t r = 0; r < INK_DFA_ROLES; r++) {
    cache->dfas[r].limit = dfa_limit;
  }
  cache->classes.limit = prog->max_pike_cache_size;
  *out = cache;
  return NK_SUCCESS;
}

void ink_program_cache_free(ink_program_cache_t* cache) {
  if (cache == NULL) {
    return;
  }
  for (size_t r = 0; r < INK_DFA_ROLES; r++) {
    ink_dfa_free(&cache->dfas[r]);
  }
  ink_pike_classes_free(&cache->classes);
  NARAKU_XFREE_SIZED(cache, sizeof(ink_program_cache_t));
}

static nk_error_t complete_dfas(ink_program_cache_t* cache, const ink_program_body_t* prog, bool* fits) {
  *fits = true;
  if (prog->alphabet.num_classes == 0) {
    return NK_SUCCESS;
  }
  const ink_nfa_t* nfa = &prog->nfa;
  const ink_nfa_t* reverse = &prog->reverse_nfa;
  uint32_t roots[2] = {nfa->start, nfa->search_start};
  uint32_t reverse_roots[2] = {reverse->start, reverse->search_start};
  nk_error_t err =
    ink_dfa_complete(&cache->dfas[INK_DFA_FORWARD], prog, false, roots, nfa->num_states > 0 ? 2 : 0, true, fits);
  if (err == NK_SUCCESS && *fits) {
    err = ink_dfa_complete(
      &cache->dfas[INK_DFA_REVERSE],
      prog,
      true,
      reverse_roots,
      reverse->num_states > 0 ? 2 : 0,
      false,
      fits
    );
  }
  return err;
}

static nk_error_t complete_absences(ink_program_cache_t* cache, const ink_program_body_t* prog, bool* fits) {
  *fits = true;
  const ink_program_body_t* automata = prog->absences_data;
  if (automata == NULL) {
    return NK_SUCCESS;
  }
  size_t n = prog->num_shortest_matches;
  uint32_t* roots = NARAKU_XMALLOC(2 * n * sizeof(uint32_t));
  if (roots == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  size_t num_forward = 0;
  size_t num_reverse = 0;
  uint32_t* reverse_roots = roots + n;
  for (size_t i = 0; i < n; i++) {
    const ink_absence_t* a = &prog->absences[i];
    if ((a->flags & INK_ABSENCE_DFA) == 0) {
      continue;
    }
    bool backward = (a->flags & INK_ABSENCE_BACKWARD) != 0;
    roots[num_forward++] = backward ? a->start : a->search;
    reverse_roots[num_reverse++] = backward ? a->search : a->start;
  }
  nk_error_t err =
    ink_dfa_complete(&cache->dfas[INK_DFA_ABSENCE_FORWARD], automata, false, roots, num_forward, false, fits);
  if (err == NK_SUCCESS && *fits) {
    err =
      ink_dfa_complete(&cache->dfas[INK_DFA_ABSENCE_REVERSE], automata, true, reverse_roots, num_reverse, false, fits);
  }
  NARAKU_XFREE_SIZED(roots, 2 * n * sizeof(uint32_t));
  return err;
}

bool nk_program_complete(nk_program_t* program) {
  if (nk_program_stateless(program)) {
    return true;
  }
  if (program->stateless_status == INK_STATELESS_STATUS_TOO_LARGE) {
    return false;
  }
  const ink_program_body_t* body;
  if (ink_program_upgrade(program, NULL, &body, NULL) != NK_SUCCESS) {
    return false;
  }
  nk_program_release_fast_compile(program);
  if (nk_program_stateless(program)) {
    return true;
  }
  ink_program_cache_t* cache;
  if (body->fast_compile || ink_program_cache_of(program, &cache) != NK_SUCCESS) {
    return false;
  }
  bool fits;
  nk_error_t err = complete_dfas(cache, body, &fits);
  if (err == NK_SUCCESS && fits) {
    err = complete_absences(cache, body, &fits);
  }
  if (err == NK_SUCCESS && fits && body->no_backtrack) {
    err = ink_pike_complete(&cache->classes, body, &fits);
  }
  if (err != NK_SUCCESS) {
    return false;
  }
  if (!fits) {
    program->stateless_status = INK_STATELESS_STATUS_TOO_LARGE;
    return false;
  }
  for (size_t r = 0; r < INK_DFA_ROLES; r++) {
    cache->dfas[r].frozen = true;
  }
  cache->classes.frozen = true;
  program->stateless_status = INK_STATELESS_STATUS_COMPLETED;
  return true;
}

bool nk_program_stateless(const nk_program_t* program) {
  switch (program->stateless_status) {
    case INK_STATELESS_STATUS_COMPLETED:
    case INK_STATELESS_STATUS_CACHE_PER_MATCH:
    case INK_STATELESS_STATUS_NO_CACHE_NEEDED:
      return true;
    default:
      return false;
  }
}

void ink_program_set_cache_per_match(nk_program_t* prog) {
  if (!nk_program_stateless(prog)) {
    ink_program_cache_free(prog->cache);
    prog->cache = NULL;
    prog->stateless_status = INK_STATELESS_STATUS_CACHE_PER_MATCH;
  }
}
