#ifndef PRISM_BUILD_NARAKU

/* src/encoding.c answers the questions about the characters of the encodings in
 * the build without Naraku. */
typedef int pm_encoding_naraku_unused_t;

#else

#include "prism/internal/encoding.h"

#include "prism/compiler/branch.h"
#include "prism/internal/strncasecmp.h"

/**
 * Each element of the following table contains a bitfield that indicates a
 * piece of information about the corresponding US-ASCII character. Every
 * encoding that prism supports is ASCII-compatible, so this table answers for
 * the bytes below 0x80 in all of them.
 */
const uint8_t pm_encoding_ascii_table[256] = {
/*  0  1  2  3  4  5  6  7  8  9  A  B  C  D  E  F */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, /* 0x */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, /* 1x */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, /* 2x */
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 0, 0, 0, 0, 0, 0, /* 3x */
    0, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, /* 4x */
    7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 0, 0, 0, 0, 0, /* 5x */
    0, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, /* 6x */
    3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 0, 0, 0, 0, 0, /* 7x */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, /* 8x */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, /* 9x */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, /* Ax */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, /* Bx */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, /* Cx */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, /* Dx */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, /* Ex */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, /* Fx */
};

/*
 * The width of a character in each scheme, a function of its own with the
 * scheme as a constant, so that the inline function of Naraku is specialized
 * for it. It is not inlined into pm_encoding_char_width, so that the common
 * characters of each scheme are answered without the frame that its calls
 * for the others need.
 */
#if defined(__GNUC__) || defined(__clang__)
#define PM_NARAKU_NOINLINE __attribute__((noinline))
#else
#define PM_NARAKU_NOINLINE
#endif

#define PM_NARAKU_CHAR_WIDTH(name_, scheme_) \
    static PM_NARAKU_NOINLINE size_t \
    pm_encoding_##name_##_char_width(const uint8_t *b, ptrdiff_t n) { \
        int length = nk_scheme_length_inline(scheme_, b, (size_t) n); \
        if (PRISM_LIKELY(length > 0)) return (size_t) length; \
        return 0; \
    }

PM_NARAKU_CHAR_WIDTH(single_byte, NK_SCHEME_SINGLE_BYTE)
PM_NARAKU_CHAR_WIDTH(us_ascii, NK_SCHEME_US_ASCII)
PM_NARAKU_CHAR_WIDTH(utf_8_scheme, NK_SCHEME_UTF_8)
PM_NARAKU_CHAR_WIDTH(cesu_8, NK_SCHEME_CESU_8)
PM_NARAKU_CHAR_WIDTH(shift_jis, NK_SCHEME_SHIFT_JIS)
PM_NARAKU_CHAR_WIDTH(euc_jp, NK_SCHEME_EUC_JP)
PM_NARAKU_CHAR_WIDTH(euc_kr, NK_SCHEME_EUC_KR)
PM_NARAKU_CHAR_WIDTH(euc_tw, NK_SCHEME_EUC_TW)
PM_NARAKU_CHAR_WIDTH(big5, NK_SCHEME_BIG5)
PM_NARAKU_CHAR_WIDTH(big5_hkscs, NK_SCHEME_BIG5_HKSCS)
PM_NARAKU_CHAR_WIDTH(big5_uao, NK_SCHEME_BIG5_UAO)
PM_NARAKU_CHAR_WIDTH(gbk, NK_SCHEME_GBK)
PM_NARAKU_CHAR_WIDTH(cp949, NK_SCHEME_CP949)
PM_NARAKU_CHAR_WIDTH(gb18030, NK_SCHEME_GB18030)
PM_NARAKU_CHAR_WIDTH(emacs_mule, NK_SCHEME_EMACS_MULE)

#undef PM_NARAKU_CHAR_WIDTH
#undef PM_NARAKU_NOINLINE

/**
 * Return the number of bytes in the next character in the given encoding, or 0
 * if the bytes do not form one.
 */
size_t
pm_encoding_char_width(const pm_encoding_t *encoding, const uint8_t *b, ptrdiff_t n) {
    if (n <= 0) return 0;

    switch ((nk_scheme_t) encoding->naraku_scheme) {
        case NK_SCHEME_SINGLE_BYTE: return pm_encoding_single_byte_char_width(b, n);
        case NK_SCHEME_US_ASCII: return pm_encoding_us_ascii_char_width(b, n);
        case NK_SCHEME_UTF_8: return pm_encoding_utf_8_scheme_char_width(b, n);
        case NK_SCHEME_CESU_8: return pm_encoding_cesu_8_char_width(b, n);
        case NK_SCHEME_SHIFT_JIS: return pm_encoding_shift_jis_char_width(b, n);
        case NK_SCHEME_EUC_JP: return pm_encoding_euc_jp_char_width(b, n);
        case NK_SCHEME_EUC_KR: return pm_encoding_euc_kr_char_width(b, n);
        case NK_SCHEME_EUC_TW: return pm_encoding_euc_tw_char_width(b, n);
        case NK_SCHEME_BIG5: return pm_encoding_big5_char_width(b, n);
        case NK_SCHEME_BIG5_HKSCS: return pm_encoding_big5_hkscs_char_width(b, n);
        case NK_SCHEME_BIG5_UAO: return pm_encoding_big5_uao_char_width(b, n);
        case NK_SCHEME_GBK: return pm_encoding_gbk_char_width(b, n);
        case NK_SCHEME_CP949: return pm_encoding_cp949_char_width(b, n);
        case NK_SCHEME_GB18030: return pm_encoding_gb18030_char_width(b, n);
        case NK_SCHEME_EMACS_MULE: return pm_encoding_emacs_mule_char_width(b, n);
        default: {
            /* The schemes of no encoding of prism. */
            int length = nk_scheme_length_inline((nk_scheme_t) encoding->naraku_scheme, b, (size_t) n);
            return length > 0 ? (size_t) length : 0;
        }
    }
}

/**
 * Return the code point of a valid character, if the characters of the
 * encoding are Unicode code points. Otherwise return -1.
 */
int32_t
pm_encoding_unicode_codepoint(const pm_encoding_t *encoding, const uint8_t *b, size_t width) {
    nk_scheme_t scheme = (nk_scheme_t) encoding->naraku_scheme;
    if (scheme == NK_SCHEME_UTF_8) {
        return (int32_t) nk_scheme_utf_8_next_inline(b, width).code;
    }
    if (scheme == NK_SCHEME_CESU_8) {
        return (int32_t) nk_scheme_next_inline(scheme, b, width).code;
    }
    return -1;
}

/**
 * The version of Unicode of the given version of Ruby: Ruby 3.3 and 3.4 use
 * Unicode 15.0.0, Ruby 4.0 uses Unicode 17.0.0, and Ruby 4.1 uses Unicode
 * 18.0.0.
 */
static PRISM_INLINE uint32_t
pm_encoding_unicode_version(pm_options_version_t version) {
    if (version < PM_OPTIONS_VERSION_CRUBY_4_0) return 0x0F0000;
    if (version < PM_OPTIONS_VERSION_CRUBY_4_1) return 0x110000;
    return 0x120000;
}

/**
 * Return true if the next character in the UTF-8 encoding is uppercase, or
 * titlecase, in the given version of Ruby.
 */
bool
pm_encoding_utf_8_isupper_char(const uint8_t *b, ptrdiff_t n, pm_options_version_t version) {
    if (n <= 0) return false;
    if (*b < 0x80) return pm_encoding_ascii_upper_p(*b);

    nk_char_t character = nk_scheme_utf_8_next_inline(b, (size_t) n);
    return character.status == NK_CHAR_VALID &&
        nk_prism_encoding_starts_constant(&nk_prism_encoding_utf_8, character.code, pm_encoding_unicode_version(version));
}

/**
 * Return true if the next character in the given encoding is uppercase, or
 * titlecase, in the given version of Ruby. The answer depends on the version
 * only in an encoding whose characters are Unicode code points.
 */
bool
pm_encoding_isupper_char(const pm_encoding_t *encoding, const uint8_t *b, ptrdiff_t n, pm_options_version_t version) {
    if (n <= 0) return false;
    if (*b < 0x80) return pm_encoding_ascii_upper_p(*b);

    nk_scheme_t scheme = (nk_scheme_t) encoding->naraku_scheme;
    if (scheme == NK_SCHEME_UTF_8) return pm_encoding_utf_8_isupper_char(b, n, version);

    nk_char_t character = nk_scheme_next_inline(scheme, b, (size_t) n);
    if (character.status != NK_CHAR_VALID) return false;

    return nk_prism_encoding_starts_constant(encoding->naraku, character.code, pm_encoding_unicode_version(version));
}

#define PM_ENCODING_NAME(name_) .name = "" name_, .name_length = sizeof(name_) - 1

/* The encoding for prism of Naraku, and its scheme. */
#define PM_ENCODING_NARAKU(name_, scheme_) .naraku_scheme = NK_SCHEME_##scheme_, .naraku = &nk_prism_encoding_##name_

/**
 * This is the table of all of the encodings that prism supports.
 */
const pm_encoding_t pm_encodings[] = {
    [PM_ENCODING_UTF_8] = {
        PM_ENCODING_NAME("UTF-8"),
        PM_ENCODING_NARAKU(utf_8, UTF_8)
    },
    [PM_ENCODING_US_ASCII] = {
        PM_ENCODING_NAME("US-ASCII"),
        PM_ENCODING_NARAKU(us_ascii, US_ASCII)
    },
    [PM_ENCODING_ASCII_8BIT] = {
        PM_ENCODING_NAME("ASCII-8BIT"),
        PM_ENCODING_NARAKU(ascii_8bit, SINGLE_BYTE)
    },
    [PM_ENCODING_EUC_JP] = {
        PM_ENCODING_NAME("EUC-JP"),
        PM_ENCODING_NARAKU(euc_jp, EUC_JP)
    },
    [PM_ENCODING_WINDOWS_31J] = {
        PM_ENCODING_NAME("Windows-31J"),
        PM_ENCODING_NARAKU(windows_31j, SHIFT_JIS)
    },

#ifndef PRISM_ENCODING_EXCLUDE_FULL
    [PM_ENCODING_BIG5] = {
        PM_ENCODING_NAME("Big5"),
        PM_ENCODING_NARAKU(big5, BIG5)
    },
    [PM_ENCODING_BIG5_HKSCS] = {
        PM_ENCODING_NAME("Big5-HKSCS"),
        PM_ENCODING_NARAKU(big5_hkscs, BIG5_HKSCS)
    },
    [PM_ENCODING_BIG5_UAO] = {
        PM_ENCODING_NAME("Big5-UAO"),
        PM_ENCODING_NARAKU(big5_uao, BIG5_UAO)
    },
    [PM_ENCODING_CESU_8] = {
        PM_ENCODING_NAME("CESU-8"),
        PM_ENCODING_NARAKU(cesu_8, CESU_8)
    },
    [PM_ENCODING_CP51932] = {
        PM_ENCODING_NAME("CP51932"),
        PM_ENCODING_NARAKU(cp51932, EUC_JP)
    },
    [PM_ENCODING_CP850] = {
        PM_ENCODING_NAME("CP850"),
        PM_ENCODING_NARAKU(cp850, SINGLE_BYTE)
    },
    [PM_ENCODING_CP852] = {
        PM_ENCODING_NAME("CP852"),
        PM_ENCODING_NARAKU(cp852, SINGLE_BYTE)
    },
    [PM_ENCODING_CP855] = {
        PM_ENCODING_NAME("CP855"),
        PM_ENCODING_NARAKU(cp855, SINGLE_BYTE)
    },
    [PM_ENCODING_CP949] = {
        PM_ENCODING_NAME("CP949"),
        PM_ENCODING_NARAKU(cp949, CP949)
    },
    [PM_ENCODING_CP950] = {
        PM_ENCODING_NAME("CP950"),
        PM_ENCODING_NARAKU(cp950, BIG5)
    },
    [PM_ENCODING_CP951] = {
        PM_ENCODING_NAME("CP951"),
        PM_ENCODING_NARAKU(cp951, BIG5_HKSCS)
    },
    [PM_ENCODING_EMACS_MULE] = {
        PM_ENCODING_NAME("Emacs-Mule"),
        PM_ENCODING_NARAKU(emacs_mule, EMACS_MULE)
    },
    [PM_ENCODING_EUC_JP_MS] = {
        PM_ENCODING_NAME("eucJP-ms"),
        PM_ENCODING_NARAKU(eucjp_ms, EUC_JP)
    },
    [PM_ENCODING_EUC_JIS_2004] = {
        PM_ENCODING_NAME("EUC-JIS-2004"),
        PM_ENCODING_NARAKU(euc_jis_2004, EUC_JP)
    },
    [PM_ENCODING_EUC_KR] = {
        PM_ENCODING_NAME("EUC-KR"),
        PM_ENCODING_NARAKU(euc_kr, EUC_KR)
    },
    [PM_ENCODING_EUC_TW] = {
        PM_ENCODING_NAME("EUC-TW"),
        PM_ENCODING_NARAKU(euc_tw, EUC_TW)
    },
    [PM_ENCODING_GB12345] = {
        PM_ENCODING_NAME("GB12345"),
        PM_ENCODING_NARAKU(gb12345, EUC_KR)
    },
    [PM_ENCODING_GB18030] = {
        PM_ENCODING_NAME("GB18030"),
        PM_ENCODING_NARAKU(gb18030, GB18030)
    },
    [PM_ENCODING_GB1988] = {
        PM_ENCODING_NAME("GB1988"),
        PM_ENCODING_NARAKU(gb1988, SINGLE_BYTE)
    },
    [PM_ENCODING_GB2312] = {
        PM_ENCODING_NAME("GB2312"),
        PM_ENCODING_NARAKU(gb2312, EUC_KR)
    },
    [PM_ENCODING_GBK] = {
        PM_ENCODING_NAME("GBK"),
        PM_ENCODING_NARAKU(gbk, GBK)
    },
    [PM_ENCODING_IBM437] = {
        PM_ENCODING_NAME("IBM437"),
        PM_ENCODING_NARAKU(ibm437, SINGLE_BYTE)
    },
    [PM_ENCODING_IBM720] = {
        PM_ENCODING_NAME("IBM720"),
        PM_ENCODING_NARAKU(ibm720, SINGLE_BYTE)
    },
    [PM_ENCODING_IBM737] = {
        PM_ENCODING_NAME("IBM737"),
        PM_ENCODING_NARAKU(ibm737, SINGLE_BYTE)
    },
    [PM_ENCODING_IBM775] = {
        PM_ENCODING_NAME("IBM775"),
        PM_ENCODING_NARAKU(ibm775, SINGLE_BYTE)
    },
    [PM_ENCODING_IBM852] = {
        PM_ENCODING_NAME("IBM852"),
        PM_ENCODING_NARAKU(ibm852, SINGLE_BYTE)
    },
    [PM_ENCODING_IBM855] = {
        PM_ENCODING_NAME("IBM855"),
        PM_ENCODING_NARAKU(ibm855, SINGLE_BYTE)
    },
    [PM_ENCODING_IBM857] = {
        PM_ENCODING_NAME("IBM857"),
        PM_ENCODING_NARAKU(ibm857, SINGLE_BYTE)
    },
    [PM_ENCODING_IBM860] = {
        PM_ENCODING_NAME("IBM860"),
        PM_ENCODING_NARAKU(ibm860, SINGLE_BYTE)
    },
    [PM_ENCODING_IBM861] = {
        PM_ENCODING_NAME("IBM861"),
        PM_ENCODING_NARAKU(ibm861, SINGLE_BYTE)
    },
    [PM_ENCODING_IBM862] = {
        PM_ENCODING_NAME("IBM862"),
        PM_ENCODING_NARAKU(ibm862, SINGLE_BYTE)
    },
    [PM_ENCODING_IBM863] = {
        PM_ENCODING_NAME("IBM863"),
        PM_ENCODING_NARAKU(ibm863, SINGLE_BYTE)
    },
    [PM_ENCODING_IBM864] = {
        PM_ENCODING_NAME("IBM864"),
        PM_ENCODING_NARAKU(ibm864, SINGLE_BYTE)
    },
    [PM_ENCODING_IBM865] = {
        PM_ENCODING_NAME("IBM865"),
        PM_ENCODING_NARAKU(ibm865, SINGLE_BYTE)
    },
    [PM_ENCODING_IBM866] = {
        PM_ENCODING_NAME("IBM866"),
        PM_ENCODING_NARAKU(ibm866, SINGLE_BYTE)
    },
    [PM_ENCODING_IBM869] = {
        PM_ENCODING_NAME("IBM869"),
        PM_ENCODING_NARAKU(ibm869, SINGLE_BYTE)
    },
    [PM_ENCODING_ISO_8859_1] = {
        PM_ENCODING_NAME("ISO-8859-1"),
        PM_ENCODING_NARAKU(iso_8859_1, SINGLE_BYTE)
    },
    [PM_ENCODING_ISO_8859_2] = {
        PM_ENCODING_NAME("ISO-8859-2"),
        PM_ENCODING_NARAKU(iso_8859_2, SINGLE_BYTE)
    },
    [PM_ENCODING_ISO_8859_3] = {
        PM_ENCODING_NAME("ISO-8859-3"),
        PM_ENCODING_NARAKU(iso_8859_3, SINGLE_BYTE)
    },
    [PM_ENCODING_ISO_8859_4] = {
        PM_ENCODING_NAME("ISO-8859-4"),
        PM_ENCODING_NARAKU(iso_8859_4, SINGLE_BYTE)
    },
    [PM_ENCODING_ISO_8859_5] = {
        PM_ENCODING_NAME("ISO-8859-5"),
        PM_ENCODING_NARAKU(iso_8859_5, SINGLE_BYTE)
    },
    [PM_ENCODING_ISO_8859_6] = {
        PM_ENCODING_NAME("ISO-8859-6"),
        PM_ENCODING_NARAKU(iso_8859_6, SINGLE_BYTE)
    },
    [PM_ENCODING_ISO_8859_7] = {
        PM_ENCODING_NAME("ISO-8859-7"),
        PM_ENCODING_NARAKU(iso_8859_7, SINGLE_BYTE)
    },
    [PM_ENCODING_ISO_8859_8] = {
        PM_ENCODING_NAME("ISO-8859-8"),
        PM_ENCODING_NARAKU(iso_8859_8, SINGLE_BYTE)
    },
    [PM_ENCODING_ISO_8859_9] = {
        PM_ENCODING_NAME("ISO-8859-9"),
        PM_ENCODING_NARAKU(iso_8859_9, SINGLE_BYTE)
    },
    [PM_ENCODING_ISO_8859_10] = {
        PM_ENCODING_NAME("ISO-8859-10"),
        PM_ENCODING_NARAKU(iso_8859_10, SINGLE_BYTE)
    },
    [PM_ENCODING_ISO_8859_11] = {
        PM_ENCODING_NAME("ISO-8859-11"),
        PM_ENCODING_NARAKU(iso_8859_11, SINGLE_BYTE)
    },
    [PM_ENCODING_ISO_8859_13] = {
        PM_ENCODING_NAME("ISO-8859-13"),
        PM_ENCODING_NARAKU(iso_8859_13, SINGLE_BYTE)
    },
    [PM_ENCODING_ISO_8859_14] = {
        PM_ENCODING_NAME("ISO-8859-14"),
        PM_ENCODING_NARAKU(iso_8859_14, SINGLE_BYTE)
    },
    [PM_ENCODING_ISO_8859_15] = {
        PM_ENCODING_NAME("ISO-8859-15"),
        PM_ENCODING_NARAKU(iso_8859_15, SINGLE_BYTE)
    },
    [PM_ENCODING_ISO_8859_16] = {
        PM_ENCODING_NAME("ISO-8859-16"),
        PM_ENCODING_NARAKU(iso_8859_16, SINGLE_BYTE)
    },
    [PM_ENCODING_KOI8_R] = {
        PM_ENCODING_NAME("KOI8-R"),
        PM_ENCODING_NARAKU(koi8_r, SINGLE_BYTE)
    },
    [PM_ENCODING_KOI8_U] = {
        PM_ENCODING_NAME("KOI8-U"),
        PM_ENCODING_NARAKU(koi8_u, SINGLE_BYTE)
    },
    [PM_ENCODING_MAC_CENT_EURO] = {
        PM_ENCODING_NAME("macCentEuro"),
        PM_ENCODING_NARAKU(mac_cent_euro, SINGLE_BYTE)
    },
    [PM_ENCODING_MAC_CROATIAN] = {
        PM_ENCODING_NAME("macCroatian"),
        PM_ENCODING_NARAKU(mac_croatian, SINGLE_BYTE)
    },
    [PM_ENCODING_MAC_CYRILLIC] = {
        PM_ENCODING_NAME("macCyrillic"),
        PM_ENCODING_NARAKU(mac_cyrillic, SINGLE_BYTE)
    },
    [PM_ENCODING_MAC_GREEK] = {
        PM_ENCODING_NAME("macGreek"),
        PM_ENCODING_NARAKU(mac_greek, SINGLE_BYTE)
    },
    [PM_ENCODING_MAC_ICELAND] = {
        PM_ENCODING_NAME("macIceland"),
        PM_ENCODING_NARAKU(mac_iceland, SINGLE_BYTE)
    },
    [PM_ENCODING_MAC_JAPANESE] = {
        PM_ENCODING_NAME("MacJapanese"),
        PM_ENCODING_NARAKU(mac_japanese, SHIFT_JIS)
    },
    [PM_ENCODING_MAC_ROMAN] = {
        PM_ENCODING_NAME("macRoman"),
        PM_ENCODING_NARAKU(mac_roman, SINGLE_BYTE)
    },
    [PM_ENCODING_MAC_ROMANIA] = {
        PM_ENCODING_NAME("macRomania"),
        PM_ENCODING_NARAKU(mac_romania, SINGLE_BYTE)
    },
    [PM_ENCODING_MAC_THAI] = {
        PM_ENCODING_NAME("macThai"),
        PM_ENCODING_NARAKU(mac_thai, SINGLE_BYTE)
    },
    [PM_ENCODING_MAC_TURKISH] = {
        PM_ENCODING_NAME("macTurkish"),
        PM_ENCODING_NARAKU(mac_turkish, SINGLE_BYTE)
    },
    [PM_ENCODING_MAC_UKRAINE] = {
        PM_ENCODING_NAME("macUkraine"),
        PM_ENCODING_NARAKU(mac_ukraine, SINGLE_BYTE)
    },
    [PM_ENCODING_SHIFT_JIS] = {
        PM_ENCODING_NAME("Shift_JIS"),
        PM_ENCODING_NARAKU(shift_jis, SHIFT_JIS)
    },
    [PM_ENCODING_SJIS_DOCOMO] = {
        PM_ENCODING_NAME("SJIS-DoCoMo"),
        PM_ENCODING_NARAKU(sjis_docomo, SHIFT_JIS)
    },
    [PM_ENCODING_SJIS_KDDI] = {
        PM_ENCODING_NAME("SJIS-KDDI"),
        PM_ENCODING_NARAKU(sjis_kddi, SHIFT_JIS)
    },
    [PM_ENCODING_SJIS_SOFTBANK] = {
        PM_ENCODING_NAME("SJIS-SoftBank"),
        PM_ENCODING_NARAKU(sjis_softbank, SHIFT_JIS)
    },
    [PM_ENCODING_STATELESS_ISO_2022_JP] = {
        PM_ENCODING_NAME("stateless-ISO-2022-JP"),
        PM_ENCODING_NARAKU(stateless_iso_2022_jp, EMACS_MULE)
    },
    [PM_ENCODING_STATELESS_ISO_2022_JP_KDDI] = {
        PM_ENCODING_NAME("stateless-ISO-2022-JP-KDDI"),
        PM_ENCODING_NARAKU(stateless_iso_2022_jp_kddi, EMACS_MULE)
    },
    [PM_ENCODING_TIS_620] = {
        PM_ENCODING_NAME("TIS-620"),
        PM_ENCODING_NARAKU(tis_620, SINGLE_BYTE)
    },
    [PM_ENCODING_UTF8_MAC] = {
        PM_ENCODING_NAME("UTF8-MAC"),
        PM_ENCODING_NARAKU(utf_8, UTF_8)
    },
    [PM_ENCODING_UTF8_DOCOMO] = {
        PM_ENCODING_NAME("UTF8-DoCoMo"),
        PM_ENCODING_NARAKU(utf_8, UTF_8)
    },
    [PM_ENCODING_UTF8_KDDI] = {
        PM_ENCODING_NAME("UTF8-KDDI"),
        PM_ENCODING_NARAKU(utf_8, UTF_8)
    },
    [PM_ENCODING_UTF8_SOFTBANK] = {
        PM_ENCODING_NAME("UTF8-SoftBank"),
        PM_ENCODING_NARAKU(utf_8, UTF_8)
    },
    [PM_ENCODING_WINDOWS_1250] = {
        PM_ENCODING_NAME("Windows-1250"),
        PM_ENCODING_NARAKU(windows_1250, SINGLE_BYTE)
    },
    [PM_ENCODING_WINDOWS_1251] = {
        PM_ENCODING_NAME("Windows-1251"),
        PM_ENCODING_NARAKU(windows_1251, SINGLE_BYTE)
    },
    [PM_ENCODING_WINDOWS_1252] = {
        PM_ENCODING_NAME("Windows-1252"),
        PM_ENCODING_NARAKU(windows_1252, SINGLE_BYTE)
    },
    [PM_ENCODING_WINDOWS_1253] = {
        PM_ENCODING_NAME("Windows-1253"),
        PM_ENCODING_NARAKU(windows_1253, SINGLE_BYTE)
    },
    [PM_ENCODING_WINDOWS_1254] = {
        PM_ENCODING_NAME("Windows-1254"),
        PM_ENCODING_NARAKU(windows_1254, SINGLE_BYTE)
    },
    [PM_ENCODING_WINDOWS_1255] = {
        PM_ENCODING_NAME("Windows-1255"),
        PM_ENCODING_NARAKU(windows_1255, SINGLE_BYTE)
    },
    [PM_ENCODING_WINDOWS_1256] = {
        PM_ENCODING_NAME("Windows-1256"),
        PM_ENCODING_NARAKU(windows_1256, SINGLE_BYTE)
    },
    [PM_ENCODING_WINDOWS_1257] = {
        PM_ENCODING_NAME("Windows-1257"),
        PM_ENCODING_NARAKU(windows_1257, SINGLE_BYTE)
    },
    [PM_ENCODING_WINDOWS_1258] = {
        PM_ENCODING_NAME("Windows-1258"),
        PM_ENCODING_NARAKU(windows_1258, SINGLE_BYTE)
    },
    [PM_ENCODING_WINDOWS_874] = {
        PM_ENCODING_NAME("Windows-874"),
        PM_ENCODING_NARAKU(windows_874, SINGLE_BYTE)
    }
#endif
};

#undef PM_ENCODING_NARAKU
#undef PM_ENCODING_UPPERCASE
#undef PM_ENCODING_NAME

/**
 * Parse the given name of an encoding and return a pointer to the corresponding
 * encoding struct if one can be found, otherwise return NULL.
 */
const pm_encoding_t *
pm_encoding_find(const uint8_t *start, const uint8_t *end) {
    size_t width = (size_t) (end - start);

    /* Check UTF-8 first as it is the most common encoding. */
    if (width == 5 && pm_strncasecmp(start, (const uint8_t *) "UTF-8", 5) == 0) {
        return PM_ENCODING_UTF_8_ENTRY;
    }

    // Next, we're going to loop through each of the encodings that we handle
    // explicitly. If we found one that we understand, we'll use that value.
#define ENCODING1(name, encoding) if (width == sizeof(name) - 1 && pm_strncasecmp(start, (const uint8_t *) name, width) == 0) return &pm_encodings[encoding];
#define ENCODING2(name1, name2, encoding) ENCODING1(name1, encoding) ENCODING1(name2, encoding)

    if (width >= 3) {
        switch (*start) {
            case 'A': case 'a':
                ENCODING1("ASCII", PM_ENCODING_US_ASCII);
                ENCODING1("ASCII-8BIT", PM_ENCODING_ASCII_8BIT);
                ENCODING1("ANSI_X3.4-1968", PM_ENCODING_US_ASCII);
                break;
            case 'B': case 'b':
                ENCODING1("BINARY", PM_ENCODING_ASCII_8BIT);
#ifndef PRISM_ENCODING_EXCLUDE_FULL
                ENCODING1("Big5", PM_ENCODING_BIG5);
                ENCODING2("Big5-HKSCS", "Big5-HKSCS:2008", PM_ENCODING_BIG5_HKSCS);
                ENCODING1("Big5-UAO", PM_ENCODING_BIG5_UAO);
#endif
                break;
            case 'C': case 'c':
                ENCODING1("CP65001", PM_ENCODING_UTF_8);
                ENCODING2("CP932", "csWindows31J", PM_ENCODING_WINDOWS_31J);
#ifndef PRISM_ENCODING_EXCLUDE_FULL
                ENCODING1("CESU-8", PM_ENCODING_CESU_8);
                ENCODING1("CP437", PM_ENCODING_IBM437);
                ENCODING1("CP720", PM_ENCODING_IBM720);
                ENCODING1("CP737", PM_ENCODING_IBM737);
                ENCODING1("CP775", PM_ENCODING_IBM775);
                ENCODING1("CP850", PM_ENCODING_CP850);
                ENCODING1("CP852", PM_ENCODING_CP852);
                ENCODING1("CP855", PM_ENCODING_CP855);
                ENCODING1("CP857", PM_ENCODING_IBM857);
                ENCODING1("CP860", PM_ENCODING_IBM860);
                ENCODING1("CP861", PM_ENCODING_IBM861);
                ENCODING1("CP862", PM_ENCODING_IBM862);
                ENCODING1("CP864", PM_ENCODING_IBM864);
                ENCODING1("CP865", PM_ENCODING_IBM865);
                ENCODING1("CP866", PM_ENCODING_IBM866);
                ENCODING1("CP869", PM_ENCODING_IBM869);
                ENCODING1("CP874", PM_ENCODING_WINDOWS_874);
                ENCODING1("CP878", PM_ENCODING_KOI8_R);
                ENCODING1("CP863", PM_ENCODING_IBM863);
                ENCODING1("CP936", PM_ENCODING_GBK);
                ENCODING1("CP949", PM_ENCODING_CP949);
                ENCODING1("CP950", PM_ENCODING_CP950);
                ENCODING1("CP951", PM_ENCODING_CP951);
                ENCODING1("CP1250", PM_ENCODING_WINDOWS_1250);
                ENCODING1("CP1251", PM_ENCODING_WINDOWS_1251);
                ENCODING1("CP1252", PM_ENCODING_WINDOWS_1252);
                ENCODING1("CP1253", PM_ENCODING_WINDOWS_1253);
                ENCODING1("CP1254", PM_ENCODING_WINDOWS_1254);
                ENCODING1("CP1255", PM_ENCODING_WINDOWS_1255);
                ENCODING1("CP1256", PM_ENCODING_WINDOWS_1256);
                ENCODING1("CP1257", PM_ENCODING_WINDOWS_1257);
                ENCODING1("CP1258", PM_ENCODING_WINDOWS_1258);
                ENCODING1("CP51932", PM_ENCODING_CP51932);
#endif
                break;
            case 'E': case 'e':
                ENCODING2("EUC-JP", "eucJP", PM_ENCODING_EUC_JP);
#ifndef PRISM_ENCODING_EXCLUDE_FULL
                ENCODING2("eucJP-ms", "euc-jp-ms", PM_ENCODING_EUC_JP_MS);
                ENCODING2("EUC-JIS-2004", "EUC-JISX0213", PM_ENCODING_EUC_JIS_2004);
                ENCODING2("EUC-KR", "eucKR", PM_ENCODING_EUC_KR);
                ENCODING2("EUC-CN", "eucCN", PM_ENCODING_GB2312);
                ENCODING2("EUC-TW", "eucTW", PM_ENCODING_EUC_TW);
                ENCODING1("Emacs-Mule", PM_ENCODING_EMACS_MULE);
#endif
                break;
            case 'G': case 'g':
#ifndef PRISM_ENCODING_EXCLUDE_FULL
                ENCODING1("GBK", PM_ENCODING_GBK);
                ENCODING1("GB12345", PM_ENCODING_GB12345);
                ENCODING1("GB18030", PM_ENCODING_GB18030);
                ENCODING1("GB1988", PM_ENCODING_GB1988);
                ENCODING1("GB2312", PM_ENCODING_GB2312);
#endif
                break;
            case 'I': case 'i':
#ifndef PRISM_ENCODING_EXCLUDE_FULL
                ENCODING1("IBM437", PM_ENCODING_IBM437);
                ENCODING1("IBM720", PM_ENCODING_IBM720);
                ENCODING1("IBM737", PM_ENCODING_IBM737);
                ENCODING1("IBM775", PM_ENCODING_IBM775);
                ENCODING1("IBM850", PM_ENCODING_CP850);
                ENCODING1("IBM852", PM_ENCODING_IBM852);
                ENCODING1("IBM855", PM_ENCODING_IBM855);
                ENCODING1("IBM857", PM_ENCODING_IBM857);
                ENCODING1("IBM860", PM_ENCODING_IBM860);
                ENCODING1("IBM861", PM_ENCODING_IBM861);
                ENCODING1("IBM862", PM_ENCODING_IBM862);
                ENCODING1("IBM863", PM_ENCODING_IBM863);
                ENCODING1("IBM864", PM_ENCODING_IBM864);
                ENCODING1("IBM865", PM_ENCODING_IBM865);
                ENCODING1("IBM866", PM_ENCODING_IBM866);
                ENCODING1("IBM869", PM_ENCODING_IBM869);
                ENCODING2("ISO-8859-1", "ISO8859-1", PM_ENCODING_ISO_8859_1);
                ENCODING2("ISO-8859-2", "ISO8859-2", PM_ENCODING_ISO_8859_2);
                ENCODING2("ISO-8859-3", "ISO8859-3", PM_ENCODING_ISO_8859_3);
                ENCODING2("ISO-8859-4", "ISO8859-4", PM_ENCODING_ISO_8859_4);
                ENCODING2("ISO-8859-5", "ISO8859-5", PM_ENCODING_ISO_8859_5);
                ENCODING2("ISO-8859-6", "ISO8859-6", PM_ENCODING_ISO_8859_6);
                ENCODING2("ISO-8859-7", "ISO8859-7", PM_ENCODING_ISO_8859_7);
                ENCODING2("ISO-8859-8", "ISO8859-8", PM_ENCODING_ISO_8859_8);
                ENCODING2("ISO-8859-9", "ISO8859-9", PM_ENCODING_ISO_8859_9);
                ENCODING2("ISO-8859-10", "ISO8859-10", PM_ENCODING_ISO_8859_10);
                ENCODING2("ISO-8859-11", "ISO8859-11", PM_ENCODING_ISO_8859_11);
                ENCODING2("ISO-8859-13", "ISO8859-13", PM_ENCODING_ISO_8859_13);
                ENCODING2("ISO-8859-14", "ISO8859-14", PM_ENCODING_ISO_8859_14);
                ENCODING2("ISO-8859-15", "ISO8859-15", PM_ENCODING_ISO_8859_15);
                ENCODING2("ISO-8859-16", "ISO8859-16", PM_ENCODING_ISO_8859_16);
#endif
                break;
            case 'K': case 'k':
#ifndef PRISM_ENCODING_EXCLUDE_FULL
                ENCODING1("KOI8-R", PM_ENCODING_KOI8_R);
                ENCODING1("KOI8-U", PM_ENCODING_KOI8_U);
#endif
                break;
            case 'M': case 'm':
#ifndef PRISM_ENCODING_EXCLUDE_FULL
                ENCODING1("macCentEuro", PM_ENCODING_MAC_CENT_EURO);
                ENCODING1("macCroatian", PM_ENCODING_MAC_CROATIAN);
                ENCODING1("macCyrillic", PM_ENCODING_MAC_CYRILLIC);
                ENCODING1("macGreek", PM_ENCODING_MAC_GREEK);
                ENCODING1("macIceland", PM_ENCODING_MAC_ICELAND);
                ENCODING1("MacJapanese", PM_ENCODING_MAC_JAPANESE);
                ENCODING1("MacJapan", PM_ENCODING_MAC_JAPANESE);
                ENCODING1("macRoman", PM_ENCODING_MAC_ROMAN);
                ENCODING1("macRomania", PM_ENCODING_MAC_ROMANIA);
                ENCODING1("macThai", PM_ENCODING_MAC_THAI);
                ENCODING1("macTurkish", PM_ENCODING_MAC_TURKISH);
                ENCODING1("macUkraine", PM_ENCODING_MAC_UKRAINE);
#endif
                break;
            case 'P': case 'p':
                ENCODING1("PCK", PM_ENCODING_WINDOWS_31J);
                break;
            case 'S': case 's':
                ENCODING1("SJIS", PM_ENCODING_WINDOWS_31J);
#ifndef PRISM_ENCODING_EXCLUDE_FULL
                ENCODING1("Shift_JIS", PM_ENCODING_SHIFT_JIS);
                ENCODING1("SJIS-DoCoMo", PM_ENCODING_SJIS_DOCOMO);
                ENCODING1("SJIS-KDDI", PM_ENCODING_SJIS_KDDI);
                ENCODING1("SJIS-SoftBank", PM_ENCODING_SJIS_SOFTBANK);
                ENCODING1("stateless-ISO-2022-JP", PM_ENCODING_STATELESS_ISO_2022_JP);
                ENCODING1("stateless-ISO-2022-JP-KDDI", PM_ENCODING_STATELESS_ISO_2022_JP_KDDI);
#endif
                break;
            case 'T': case 't':
#ifndef PRISM_ENCODING_EXCLUDE_FULL
                ENCODING1("TIS-620", PM_ENCODING_TIS_620);
#endif
                break;
            case 'U': case 'u':
                ENCODING1("US-ASCII", PM_ENCODING_US_ASCII);
#ifndef PRISM_ENCODING_EXCLUDE_FULL
                ENCODING2("UTF8-MAC", "UTF-8-HFS", PM_ENCODING_UTF8_MAC);
                ENCODING1("UTF-8-MAC", PM_ENCODING_UTF8_MAC);
                ENCODING1("UTF8-DoCoMo", PM_ENCODING_UTF8_DOCOMO);
                ENCODING1("UTF8-KDDI", PM_ENCODING_UTF8_KDDI);
                ENCODING1("UTF8-SoftBank", PM_ENCODING_UTF8_SOFTBANK);
#endif
                break;
            case 'W': case 'w':
                ENCODING1("Windows-31J", PM_ENCODING_WINDOWS_31J);
#ifndef PRISM_ENCODING_EXCLUDE_FULL
                ENCODING1("Windows-874", PM_ENCODING_WINDOWS_874);
                ENCODING1("Windows-1250", PM_ENCODING_WINDOWS_1250);
                ENCODING1("Windows-1251", PM_ENCODING_WINDOWS_1251);
                ENCODING1("Windows-1252", PM_ENCODING_WINDOWS_1252);
                ENCODING1("Windows-1253", PM_ENCODING_WINDOWS_1253);
                ENCODING1("Windows-1254", PM_ENCODING_WINDOWS_1254);
                ENCODING1("Windows-1255", PM_ENCODING_WINDOWS_1255);
                ENCODING1("Windows-1256", PM_ENCODING_WINDOWS_1256);
                ENCODING1("Windows-1257", PM_ENCODING_WINDOWS_1257);
                ENCODING1("Windows-1258", PM_ENCODING_WINDOWS_1258);
#endif
                break;
            case '6':
                ENCODING1("646", PM_ENCODING_US_ASCII);
                break;
        }
    }

#undef ENCODING2
#undef ENCODING1

    // If we didn't match any encodings, return NULL.
    return NULL;
}

#endif
