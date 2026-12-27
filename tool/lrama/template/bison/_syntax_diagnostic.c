typedef struct
{
  YYPTRDIFF_T first, last;
} yysyntaxdiag_capture;

/* Read a base-128 offset from a packed row header.  */
static int
yysyntaxdiag_unsigned (const yytype_uint8 **bytes)
{
  int value = 0, shift = 0;
  int byte;
  do
    {
      byte = *(*bytes)++;
      value |= (byte & 127) << shift;
      shift += 7;
    }
  while (byte & 128);
  return value;
}

static int
yysyntaxdiag_edge (int row, int state)
{
  int key = yysyntaxdiag_alphabet[state];
  const yytype_uint8 *data = yysyntaxdiag_bytes + yysyntaxdiag_offsets[yysyntaxdiag_rows[row]];
  int palette = yysyntaxdiag_unsigned (&data);
  int width = *data++, n = yysyntaxdiag_unsigned (&data);
  int index = 0, i, slot = 0;
  if (n)
    {
      int low = 0, high = n - 2;
      while (low <= high)
        {
          int mid = low + (high - low) / 2, x = 0;
          for (i = YYSYNTAXDIAG_KEY_BYTES; i > 0; --i)
            x = 256 * x + data[mid * YYSYNTAXDIAG_KEY_BYTES + i - 1];
          if (key == x)
            break;
          if (key < x)
            high = mid - 1;
          else
            low = mid + 1;
        }
      if (low > high)
        return yysyntaxdiag_palette[palette];
      index = low + (high - low) / 2;
      data += (n - 1) * YYSYNTAXDIAG_KEY_BYTES;
    }
  else
    {
      int bit = 1 << (key % 8), byte;
      if (!(data[key / 8] & bit))
        return yysyntaxdiag_palette[palette];
      for (i = 0; i <= key / 8; ++i)
        {
          byte = data[i];
          if (i == key / 8)
            byte &= bit - 1;
          while (byte)
            {
              ++index;
              byte &= byte - 1;
            }
        }
      data += YYSYNTAXDIAG_MASK_BYTES;
    }
  for (i = 0; i < width; ++i)
    {
      YYSIZE_T pos = YY_CAST (YYSIZE_T, index) * YY_CAST (YYSIZE_T, width) + YY_CAST (YYSIZE_T, i);
      slot |= ((data[pos / 8] >> (pos % 8)) & 1) << i;
    }
  return yysyntaxdiag_palette[palette + 1 + slot];
}

#if !YYSYNTAXDIAG_SHIFTED_STATE_ONLY
static YYPTRDIFF_T
yysyntaxdiag_register (const YYPTRDIFF_T *current, int source, YYPTRDIFF_T frame)
{
  return source < 2 ? frame + source : current[source - 2];
}

#endif

/* The DFA advances once per original frame. Copy and update the capture
   registers attached to each surviving thread before moving down the stack.  */
YY_ATTRIBUTE_UNUSED
static int
yysyntaxdiag_match (const yypcontext_t *ctx, int pattern, yysyntaxdiag_capture *result,
              YYPTRDIFF_T *length)
{
  int entry = 4 * pattern, first = yysyntaxdiag_entries[pattern];
  int tokens = yysyntaxdiag_patterns[entry + 2], n = yysyntaxdiag_patterns[entry + 3] - 1;
  int i;
#if !YYSYNTAXDIAG_SHIFTED_STATE_ONLY
  int count = yysyntaxdiag_patterns[entry];
  YYPTRDIFF_T slots = yysyntaxdiag_patterns[entry + 1];
  int row = 0, matched = 0;
  YYPTRDIFF_T frame;
  YYPTRDIFF_T local[64];
  YYPTRDIFF_T *memory = local, *current, *next;


#endif
  if (n >= 0)
    {
      for (i = 0; i < n; ++i)
        if (yysyntaxdiag_data[tokens + i] == yypcontext_token (ctx))
          break;
      if (i == n)
        return 0;
    }
#if YYSYNTAXDIAG_SHIFTED_STATE_ONLY
  {
    int code = yysyntaxdiag_actions[yysyntaxdiag_edge (first, ctx->last_shift)];
    YY_USE (result);
    *length = code - 1;
    return code != 0;
  }
#else
  if (slots > 32)
    {
      if (YYSIZE_MAXIMUM / (2 * YYSIZEOF (*memory)) < slots)
        return YYENOMEM;
      memory = YY_CAST (YYPTRDIFF_T *, YYMALLOC (2 * sizeof *memory * YY_CAST (YYSIZE_T, slots)));
      if (!memory)
        return YYENOMEM;
    }
  current = memory;
  next = memory + slots;
  for (i = 0; i < slots; ++i)
    current[i] = -1;

  for (frame = yysyntaxdiag_top (ctx); frame >= 0; --frame)
    {
      int edge = yysyntaxdiag_edge (first + row, yysyntaxdiag_state (ctx, frame));
      int action = yysyntaxdiag_actions[edge], pc = action / 2, accept = action % 2;
      int moves;
      YYPTRDIFF_T *swap;
      row = yysyntaxdiag_destinations[edge] - 2;
      if (row == -1)
        break;
      if (accept)
        {
          for (i = 0; i < count; ++i)
            {
              result[i].first = yysyntaxdiag_register (current, yysyntaxdiag_data[pc++], frame);
              result[i].last = yysyntaxdiag_register (current, yysyntaxdiag_data[pc++], frame);
            }
          *length = yysyntaxdiag_top (ctx) - frame;
          matched = 1;
        }
      moves = yysyntaxdiag_data[pc++];
      for (i = 0; i < moves; ++i)
        next[i] = yysyntaxdiag_register (current, yysyntaxdiag_data[pc++], frame);
      if (row == -2)
        break;
      swap = current;
      current = next;
      next = swap;
    }
  if (memory != local)
    YYFREE (memory);
  return matched;
#endif
}

/* Alternatives share an action. The shortest match leaves the most frames
   on the stack. Equal lengths retain the first alternative.  */
YY_ATTRIBUTE_UNUSED
static int
yysyntaxdiag_choose (const yypcontext_t *ctx, int first, int count,
               yysyntaxdiag_capture *winner, yysyntaxdiag_capture *candidate)
{
  int pattern, selected = 0;
  YYPTRDIFF_T best = -1;
  for (pattern = first; pattern < first + count; ++pattern)
    {
      YYPTRDIFF_T length = -1;
      int status = yysyntaxdiag_match (ctx, pattern, candidate, &length);
      if (status < 0)
        return status;
      if (status && (best < 0 || length < best))
        {
          int slots = yysyntaxdiag_patterns[4 * pattern];
          int i;
          if (winner != candidate)
            for (i = 0; i < slots; ++i)
              winner[i] = candidate[i];
          selected = pattern + 1;
          best = length;
          if (!length)
            break;
        }
    }
  return selected;
}
