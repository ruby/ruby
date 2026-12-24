# frozen_string_literal: true

# Original examples grouped by dialect. The last two columns are a full
# match and a non-match under Ruby semantics.
module RegexpCorpus
  PORTABLE = {
    posix_ere: [
      ['[[:alpha:]_][[:alnum:]_]*', 'item_23', '3items'],
      ['[[:xdigit:]]{2}(:[[:xdigit:]]{2}){5}', '0A:20:ff:01:BC:00', 'zz:01'],
      ['[[:upper:]]{2}[[:digit:]]{3}', 'NZ001', 'Nz001'],
      ['[[:graph:]]+[[:blank:]]+[[:print:]]+', "key\tvalue 1", "key\nvalue"],
      ['[[:punct:]]{2,4}', '!?', '!9'],
      ['[-+]?[0-9]+([.][0-9]+)?', '-31.25', '3.'],
      ['(dev|test|prod)-[a-z]+', 'prod-east', 'prod-4'],
      ['[^,]*,([^,]*,)*[^,]*', 'x,,y', 'x'],
    ],
    ecmascript: [
      ['(?:https?://)?[a-z0-9.-]+/[a-z/]*', 'https://example.org/a/b', 'ftp://x/'],
      ['#[a-fA-F0-9]{3}(?:[a-fA-F0-9]{3})?', '#aBc309', '#1234'],
      ['[$_a-zA-Z][$_a-zA-Z0-9]*', '$value_1', 'item-2'],
      ['(?:[^%]|%[0-9A-Fa-f]{2})+', 'red%20hat', '%3'],
      ['(\d{4})-(\d{2})-(\d{2})', '2026-12-15', '26-12-15'],
      ['(?<quote>["\'])[^"\']*\k<quote>', '"hi"', %q{"hi'}],
      ['(?!tmp\b)[a-z]+', 'temp', 'tmp'],
      ['(?!0\d)\d+(?:\.\d+)?(?:[Ee][+-]?\d+)?', '5.4e-2', '007'],
    ],
    python: [
      ['(?i:readme)(?:\.txt)?', 'ReadMe.txt', 'read.Me'],
      ['(\w+)\s+\1', 'echo echo', 'echo exit'],
      ['(a)?b(?(1)c|d)', 'bd', 'bc'],
      ['(?x: [a-z]+ \s* = \s* \d+ )', 'a = 7', 'a = x'],
      ['[^/]+(?:/[^/]+)*', 'src/lib/file', 'src//file'],
      ['\bcat\b[.!]?', 'cat!', 'cats'],
    ],
    perl: [
      ['(?i:([a-z]+):\1)', 'Hello:HELLO', 'Hello:Hell'],
      ['(?>ab|a)c', 'abc', 'abbc'],
      ['(?<tag>[a-z]+)=(?:\k<tag>|none)', 'id=id', 'id=no'],
      ['[a-z]++:[0-9]++', 'abc:42', 'abc:xx'],
      ['a(?# separator)b', 'ab', 'a b'],
      ['[[:xdigit:]]{2}(?:-[[:xdigit:]]{2})+', 'DE-AD', 'DE-ZZ'],
    ],
    java: [
      ['(?d)abc', 'abc', 'ABC'],
      ['[a-z&&[^aeiou]]+', 'rhythm', 'rhyme'],
      ['[a-z&&[d-z]&&[^q]]+', 'dog', 'quiz'],
      ['[A-Z][a-z]*+(?:[A-Z][a-z]*+)*', 'NewYork', 'newYork'],
      ['(?<key>[a-z]+):\k<key>', 'os:os', 'os:id'],
      ['\d+(?<=0)ms', '100ms', '101ms'],
      ['\d++(?!\.)[a-z]+', '8px', '8.5px'],
    ],
    dotnet: [
      ['(?<open-close>a)', 'a', 'b'],
      ['(?i:[a-z]+)\s+(?=v)\w+', 'NAME v2', 'name x2'],
      ['(?<id>\d+)-\k<id>', '007-007', '007-7'],
      ['(\+)?(?(1)\d{2} )\d{3}', '+81 123', '+123'],
      ['(?<![a-z])[A-Z]+', 'ABC', 'abc'],
      ['(?<row>[0-9]+),(?<col>[0-9]+)', '13,2', '1;2'],
    ],
    re2: [
      ['(?:INFO|WARN|ERROR)\s+\[[0-9]+\]', 'WARN [70]', 'INFO x'],
      ['[0-9]{1,3}(?:\.[0-9]{1,3}){3}', '192.0.2.1', '1.2.3'],
      ['v[0-9]+\.[0-9]+(?:\.[0-9]+)?', 'v1.2.3', 'v1.2.'],
      ['[A-Za-z0-9+/]+={0,2}', 'YQ==', 'YQ==='],
      ['(?:a|ab|abc){1,3}', 'aababc', 'ababd'],
      ['\A[^\r\n]*\z', 'line', "line\n"],
    ],
    rust: [
      ['0x[0-9a-fA-F]+(?:_[0-9a-fA-F]+)*', '0xFF_f0', '0x_FF'],
      ['(?i:yes|true|on)', 'TRUE', 'TRUTH'],
      ['[a-z]+(?:_+[a-z0-9]+)*', 'cpu_0', 'cpu_'],
      ['(?:[a-z]+::)*[A-Z]\w*', 'std::io::Error', 'std:::Error'],
      ["[^\0]+", "a\tb", "a\0b"],
    ],
  }

  UNICODE = [
    ['\p{Greek}+', 'Αθήνα', 'Athens'],
    ['\p{Han}+\p{Hiragana}*', '日本語です', 'かな'],
    ['\p{Cyrillic}+', 'Киев', 'Kyiv'],
    ['\p{Arabic}+', 'كتاب', '123'],
    ['\p{Devanagari}+', 'भारत', 'India'],
    ['\p{Nd}+', '٠١٢٣', '四'],
    ['\p{L}\p{M}*', "e\u0301", 'ee'],
    ['\X', "a\u0308", "a\u0308b"],
    ['\R', "\r\n", "\r\nx"],
    ['(?i:(\p{L}+):\1)', 'Été:ÉTÉ', 'Été:ÉT'],
    ['(?i:Straße)', 'STRASSE', 'STRAS'],
    ['[^\p{ASCII}]+', '東京', '東京1'],
  ]

  UNSUPPORTED = {
    python: ['(?P<word>abc)', '(?P=word)'],
    pcre: ['(?|cat|dog)', '(*UTF)abc', '(?R)', '(?&word)'],
    java: ['(?U)abc'],
    dotnet: ['(?n:abc)'],
    rust: ['(?-u:abc)'],
  }
end
