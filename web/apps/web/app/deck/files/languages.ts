// What a language looks like, as far as colours need it: how its comments and texts begin and end,
// and its words. No grammar: a look at a file has to be quick to read, not right about each symbol.

/** Each part is the source of a regular expression; `extra` comes before numbers and words. */
export interface Language {
  readonly comment?: string;
  readonly string?: string;
  readonly extra?: readonly (readonly [Paint, string])[];
  readonly words?: string;
  /** What may be in a word besides letters, digits and `_`; a `-` stands last. */
  readonly wordChars?: string;
  /** Its words are the same in capitals. */
  readonly anyCase?: boolean;
  /** `name(` is no call there, and `Name` no type. */
  readonly plainNames?: boolean;
}

export type Paint =
  /** As the rest of the text, although it looks like something else. */
  | 'plain'
  | 'comment'
  | 'string'
  | 'number'
  | 'keyword'
  | 'call'
  | 'type'
  | 'key'
  | 'tag'
  | 'added'
  | 'removed'
  | 'heading';

// An end that is missing is the end of the line, or of the file: so each of them takes what it has
// looked at, and no text makes the search start over again and again.
const SLASHES = String.raw`\/\/[^\n]*|\/\*[\s\S]*?(?:\*\/|$(?![\s\S]))`;
const HASH = String.raw`(?<![^\s;])#[^\n]*`;
const DASHES = String.raw`--[^\n]*`;
const DOUBLE = String.raw`"(?:\\[\s\S]|[^"\\\n])*"?`;
const SINGLE = String.raw`'(?:\\[\s\S]|[^'\\\n])*'?`;
/** `R"sql(…)sql"`, over as many lines as it likes. */
const RAW = String.raw`(?:u8|[uUL])?R"\w{0,16}\([\s\S]*?(?:\)\w{0,16}"|$(?![\s\S]))`;
const BACKTICK = '`(?:\\\\[\\s\\S]|[^`\\\\])*`?';
const QUOTES = `${DOUBLE}|${SINGLE}`;
/** Where there are sentences, too: the `'` in `don't` begins no text. */
const APART = String.raw`${DOUBLE}|(?<!\w)${SINGLE}`;
/** `'a'` is a letter there, and a lone `'` something else. */
const LETTER = String.raw`'(?:\\[^\n]{1,8}?|[^'\\\n])'`;
const TRIPLE = String.raw`[a-zA-Z]{0,2}(?:"""[\s\S]*?(?:"""|$(?![\s\S]))|'''[\s\S]*?(?:'''|$(?![\s\S])))`;
const ANNOTATION = ['call', String.raw`@[\w.]+`] as const;
const DOLLAR = ['tag', String.raw`\$(?:\{[^}\n]*\}?|[\w?@#*!$-])[\w]*`] as const;

/**
 * Words several languages have. In an object, because the bundler writes a constant out again at
 * every place that names it, and the browser would load each list as often.
 */
const WORDS = {
  flow: 'break case const continue default do else enum false for if return static switch true void while',
  classes:
    'abstract as catch class extends finally implements instanceof interface namespace new null private protected public readonly string this throw try var yield',
  c: 'auto char double extern float goto inline int long register restrict short signed sizeof struct typedef union unsigned volatile bool NULL nullptr',
};

const SCRIPT: Language = {
  comment: SLASHES,
  string: `${APART}|${BACKTICK}`,
  extra: [
    // After what a value stands behind, else it is a division.
    [
      'string',
      String.raw`(?<=(?:[(,=:[!&|?{};>]|return)[ \t]*)\/(?![*\/])(?:\\[^\n]|\[(?:\\[^\n]|[^\]\\\n])*\]|[^\/\\\n[])+\/[a-z]*`,
    ],
    ['tag', String.raw`(?<=(?<![\w)\]])<|<\/)[A-Za-z][\w.:-]*`],
    ['key', String.raw`(?<=\s)[\w:-]+(?==["{])`],
    ['plain', String.raw`[\w$]+(?=\??: )`],
    ANNOTATION,
  ],
  wordChars: '$',
  words: `${WORDS.flow} ${WORDS.classes} any asserts async await boolean debugger declare delete export from function get import in infer is keyof let module never number object of override satisfies set super symbol type typeof undefined unique unknown using with`,
};

const MARKUP: Language = {
  comment: String.raw`<!--[\s\S]*?(?:-->|$(?![\s\S]))|<![^>\n]*>?`,
  string: String.raw`(?<==[ \t]*)(?:"[^"]*"?|'[^']*'?)`,
  extra: [
    ['tag', String.raw`<[\/?]?[\w:.-]+|[\/?]?>`],
    ['key', String.raw`[\w:@.#-]+(?==)`],
    ['number', String.raw`&[\w#]{1,12};`],
  ],
  wordChars: ':@.#-',
  plainNames: true,
};

const STYLE: Language = {
  // The two in an address without quotes are none: `url(https://…)`.
  comment: `(?<!:)(?:${SLASHES})`,
  string: QUOTES,
  extra: [
    ['keyword', String.raw`@[\w-]+|![a-z]+`],
    ['number', String.raw`#[\da-fA-F]{3,8}\b`],
    ['tag', String.raw`\$[\w-]+|--[\w-]+`],
    ['key', String.raw`[\w-]+(?=[ \t]*:[ \t\n])`],
    ['type', String.raw`[.#%&][\w-]+`],
  ],
  wordChars: '-',
};

/** Settings: `key: value`, `key = value` and `[part]`. */
const SETTINGS: Language = {
  comment: `${HASH}|${String.raw`(?<=^[ \t]*);[^\n]*`}`,
  string: `${TRIPLE}|${APART}`,
  extra: [
    ['type', String.raw`(?<=^[ \t]*)\[{1,2}[^\]\n]*\]{0,2}(?=[ \t]*(?:#[^\n]*)?$)`],
    [
      'key',
      String.raw`(?<=^[ \t]*(?:- +)*(?:export +)?)["']?[\w.\/@*$-]+["']?(?=[ \t]*(?::(?=\s|$)|=))`,
    ],
    DOLLAR,
    ['tag', String.raw`(?<=[\s[,])[&*!][\w!.\/-]+`],
    // As a whole value alone: in a sentence they are words like the others.
    [
      'keyword',
      String.raw`(?<=(?:[:=[-]|\[[^\]\n]{0,200},)[ \t]*)(?:[Tt]rue|[Ff]alse|[Nn]ull|[Yy]es|[Nn]o|[Oo]n|[Oo]ff)(?=[ \t]*(?:[,\]}#]|$))`,
    ],
  ],
  wordChars: '.\\/@-',
  plainNames: true,
};

const SHELL: Language = {
  comment: HASH,
  // In the text of a help page one `'` would turn all that is below it inside out.
  string: String.raw`"(?:\\[\s\S]|[^"\\])*"?|(?<!\w)\$?'[^']*'?`,
  extra: [DOLLAR, ['key', String.raw`(?<=\s)--?[A-Za-z][\w-]*`]],
  wordChars: '-',
  words:
    'if then elif else fi for while until do done case esac in function select return exit local export readonly declare set unset shift source trap eval exec cd echo printf read test sudo break continue',
};

const LANGUAGES = {
  script: SCRIPT,
  markup: MARKUP,
  style: STYLE,
  settings: SETTINGS,
  shell: SHELL,
  json: {
    comment: SLASHES,
    extra: [
      ['key', String.raw`"(?:\\[^\n]|[^"\\\n])*"(?=\s*:)`],
      ['string', DOUBLE],
    ],
    words: 'true false null',
    plainNames: true,
  },
  python: {
    comment: String.raw`#[^\n]*`,
    string: `${TRIPLE}|[rbfuRBFU]{0,2}(?:${QUOTES})`,
    extra: [ANNOTATION],
    words:
      'and as assert async await break case class continue def del elif else except False finally for from global if import in is lambda match None nonlocal not or pass raise return self True try while with yield',
  },
  ruby: {
    comment: String.raw`#(?!\{)[^\n]*|(?<=^)=begin[\s\S]*?(?:^=end|$(?![\s\S]))`,
    string: `${QUOTES}|${BACKTICK}`,
    extra: [
      ['number', String.raw`(?<![:\w]):[a-zA-Z_]\w*[?!]?|\b[a-z_]\w*:(?!:)`],
      ['tag', String.raw`@{1,2}\w+|\$\w+`],
    ],
    wordChars: '?!',
    words:
      'alias and attr_accessor attr_reader attr_writer begin break case class def defined? do else elsif end ensure extend false for if in include module next nil not or prepend private protected public raise redo require require_relative rescue retry return self super then true undef unless until when while yield',
  },
  go: {
    comment: SLASHES,
    string: `${DOUBLE}|${LETTER}|${BACKTICK}`,
    words:
      'any bool break byte case chan comparable const continue default defer else error fallthrough false float32 float64 for func go goto if import int int8 int16 int32 int64 interface iota map nil package range return rune select string struct switch true type uint uint8 uint16 uint32 uint64 uintptr var',
  },
  rust: {
    comment: SLASHES,
    string: String.raw`b?r#*"[\s\S]*?(?:"#*|$(?![\s\S]))|b?"(?:\\[\s\S]|[^"\\])*"?|b?${LETTER}`,
    extra: [
      ['call', String.raw`#!?\[[^\]\n]*\]?|\b\w+!(?=[ \t]*[(\[{])`],
      ['tag', String.raw`'[a-z_]\w*`],
    ],
    words:
      'as async await bool break const continue crate dyn else enum extern f32 f64 false fn for i8 i16 i32 i64 i128 if impl in isize let loop match mod move mut pub ref return self Self static str struct super trait true type u8 u16 u32 u64 u128 union unsafe use usize where while',
  },
  c: {
    comment: SLASHES,
    string: `${RAW}|${DOUBLE}|${LETTER}`,
    extra: [
      ['keyword', String.raw`(?<=^[ \t]*)#[ \t]*\w+`],
      ['string', String.raw`(?<=#[ \t]*include[ \t]*)<[^>\n]*>?`],
    ],
    words: `${WORDS.flow} ${WORDS.c} alignas alignof catch class concept consteval constexpr constinit co_await co_return co_yield decltype delete explicit export final friend mutable namespace new noexcept operator override private protected public requires static_assert static_cast template this thread_local throw try typeid typename using virtual`,
  },
  /** Java, Kotlin, C#, Swift, Scala, Dart: near enough to each other for a look. */
  curly: {
    comment: SLASHES,
    string: `${TRIPLE}|${QUOTES}`,
    extra: [ANNOTATION],
    words: `${WORDS.flow} ${WORDS.c} ${WORDS.classes} async await base boolean byte companion data def delegate extension fileprivate final foreach fun func guard import in init internal is lazy let match native nil object open operator out override package protocol record sealed self some super suspend synchronized throws trait transient type typealias using val virtual when where with`,
  },
  php: {
    comment: `${SLASHES}|#(?!\\[)[^\\n]*`,
    string: QUOTES,
    extra: [
      ['tag', String.raw`\$\w+`],
      ['keyword', String.raw`<\?(?:php|=)?|\?>`],
    ],
    words: `${WORDS.flow} ${WORDS.classes} array bool callable clone declare echo elseif final float fn foreach function global include int isset list match mixed require require_once self trait unset use`,
  },
  sql: {
    comment: `${DASHES}|${SLASHES}`,
    string: `${SINGLE}|${DOUBLE}`,
    anyCase: true,
    words:
      'add all alter and as asc begin between bigint boolean by bytea cascade case check column commit constraint create cross date default delete desc distinct drop else end enum exists false foreign from full function grant group having if in index inner insert int integer interval into is join json jsonb key left like limit materialized not null numeric offset on or order outer over partition policy primary references returning returns right rollback schema select set table text then timestamp timestamptz transaction trigger true truncate type union unique update using uuid values varchar view when where with',
  },
  lua: {
    comment: String.raw`--\[\[[\s\S]*?(?:\]\]|$(?![\s\S]))|--[^\n]*`,
    string: QUOTES,
    words:
      'and break do else elseif end false for function goto if in local nil not or repeat return self then true until while',
  },
  elixir: {
    comment: String.raw`#[^\n]*`,
    string: `${TRIPLE}|${QUOTES}`,
    extra: [
      ['number', String.raw`(?<![:\w]):[a-zA-Z_]\w*[?!]?|\b[a-z_]\w*:(?!:)`],
      ['call', String.raw`@\w+`],
    ],
    wordChars: '?!',
    words:
      'after alias and case catch cond def defimpl defmacro defmodule defp defprotocol defstruct do else end false fn for if import in nil not or quote raise receive require rescue true try unless use when with',
  },
  docker: {
    comment: HASH,
    string: QUOTES,
    extra: [DOLLAR, ['key', String.raw`(?<=\s)--[a-z][\w-]*`]],
    words:
      'FROM AS RUN CMD LABEL EXPOSE ENV ADD COPY ENTRYPOINT VOLUME USER WORKDIR ARG ONBUILD STOPSIGNAL HEALTHCHECK SHELL',
    plainNames: true,
  },
  make: {
    comment: HASH,
    string: QUOTES,
    extra: [
      ['tag', String.raw`\$(?:\([^)\n]*\)?|\{[^}\n]*\}?|[@<^+?*%])`],
      ['call', String.raw`(?<=^)[\w.%\/-]+(?=[^:=\n]*:(?!=))`],
      ['key', String.raw`(?<=^)[\w.-]+(?=[ \t]*[:?+]?=)`],
    ],
    wordChars: '.\\/-',
    words: 'include define endef ifeq ifneq ifdef ifndef else endif export',
  },
  cmake: {
    comment: String.raw`#[^\n]*`,
    string: DOUBLE,
    extra: [DOLLAR],
    anyCase: true,
    words:
      'if else elseif endif foreach endforeach while endwhile function endfunction macro endmacro return include set unset and or not',
  },
  graph: {
    comment: `${HASH}|${SLASHES}`,
    string: `${TRIPLE}|${DOUBLE}`,
    extra: [ANNOTATION, ['key', String.raw`\b[a-z_]\w*(?=[ \t]*[:=])`]],
    words:
      'data enum extend extends for_each fragment import input interface locals message module mutation oneof on option optional output package provider query repeated required reserved resource returns rpc scalar schema service stream subscription syntax terraform true false null type union variable implements',
  },
  diff: {
    comment: String.raw`(?<=^)(?:diff |index |--- |\+\+\+ |new file|deleted file|similarity|rename )[^\n]*`,
    extra: [
      ['heading', String.raw`(?<=^)@@[^\n]*`],
      ['added', String.raw`(?<=^)\+[^\n]*`],
      ['removed', String.raw`(?<=^)-[^\n]*`],
    ],
    plainNames: true,
  },
  markdown: {
    comment: String.raw`<!--[\s\S]*?(?:-->|$(?![\s\S]))|(?<=^)>[^\n]*`,
    string: '`[^`\\n]+`',
    extra: [
      ['heading', String.raw`(?<=^)#{1,6} [^\n]*`],
      ['keyword', String.raw`(?<=^[ \t]*)(?:[-*+]|\d{1,9}[.)])(?= )`],
      ['type', String.raw`\*\*[^*\n]+\*\*`],
      ['call', String.raw`!?\[[^\]\n]{0,300}\](?=\()`],
      ['key', String.raw`(?<=\])\([^)\n]{0,1000}\)|<?https?:\/\/[^\s)>]+>?`],
    ],
    plainNames: true,
  },
} as const satisfies Readonly<Record<string, Language>>;

export type LanguageName = keyof typeof LANGUAGES;

export const languageOf = (name: LanguageName): Language => LANGUAGES[name];
