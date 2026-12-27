/*
 * Conservative modern CSS value compatibility for libcss 3.11.
 *
 * This is deliberately not a general CSS Values parser. It converts numeric
 * oklch() colours and calc() expressions that can be reduced without layout
 * context. Unsupported syntax is preserved byte-for-byte for libcss to reject
 * normally.
 *
 * C89 only.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pcore_css_values.h"

#define PCORE_VALUE_DEPTH 16

typedef struct pcore_value_buffer {
    char *data;
    unsigned int len;
    unsigned int cap;
    unsigned int limit;
} pcore_value_buffer;

typedef struct pcore_calc_value {
    double number;
    char unit[8];
    unsigned int unit_len;
} pcore_calc_value;

typedef struct pcore_calc_parser {
    const char *text;
    unsigned int pos;
    unsigned int end;
} pcore_calc_parser;

static int pcore_value_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

static int pcore_value_name_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_';
}

static char pcore_value_lower(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (char) (c + ('a' - 'A'));
    }
    return c;
}

static int pcore_value_append(pcore_value_buffer *out, const char *data,
        unsigned int len)
{
    unsigned int need;
    unsigned int cap;
    char *grown;

    if (out->len > out->limit || len > out->limit - out->len) {
        return 0;
    }
    need = out->len + len + 1U;
    if (need > out->cap) {
        cap = out->cap;
        while (cap < need) {
            unsigned int next = cap + cap / 2U + 64U;
            if (next <= cap || next > out->limit + 1U) {
                cap = out->limit + 1U;
                break;
            }
            cap = next;
        }
        if (cap < need) {
            return 0;
        }
        grown = (char *) realloc(out->data, cap);
        if (grown == NULL) {
            return 0;
        }
        out->data = grown;
        out->cap = cap;
    }
    if (len != 0) {
        memcpy(out->data + out->len, data, len);
        out->len += len;
    }
    out->data[out->len] = '\0';
    return 1;
}

static int pcore_value_function(const char *css, unsigned int len,
        unsigned int pos, const char *word, unsigned int word_len,
        unsigned int *open)
{
    unsigned int i;
    unsigned int p;

    if (pos + word_len > len ||
            (pos != 0 && pcore_value_name_char(css[pos - 1]))) {
        return 0;
    }
    for (i = 0; i < word_len; i++) {
        if (pcore_value_lower(css[pos + i]) != word[i]) {
            return 0;
        }
    }
    if (pos + word_len < len &&
            pcore_value_name_char(css[pos + word_len])) {
        return 0;
    }
    p = pos + word_len;
    while (p < len && pcore_value_space(css[p])) {
        p++;
    }
    if (p >= len || css[p] != '(') {
        return 0;
    }
    *open = p;
    return 1;
}

static int pcore_value_function_close(const char *css, unsigned int len,
        unsigned int open, unsigned int *close)
{
    unsigned int i = open + 1U;
    unsigned int depth = 1U;
    int quote = 0;
    int comment = 0;

    while (i < len) {
        if (comment) {
            if (css[i] == '*' && i + 1U < len && css[i + 1U] == '/') {
                i += 2U;
                comment = 0;
            } else {
                i++;
            }
            continue;
        }
        if (quote != 0) {
            if (css[i] == '\\' && i + 1U < len) {
                i += 2U;
            } else {
                if (css[i] == quote) {
                    quote = 0;
                }
                i++;
            }
            continue;
        }
        if (css[i] == '/' && i + 1U < len && css[i + 1U] == '*') {
            comment = 1;
            i += 2U;
        } else if (css[i] == '\'' || css[i] == '"') {
            quote = css[i++];
        } else if (css[i] == '(') {
            depth++;
            i++;
        } else if (css[i] == ')') {
            depth--;
            if (depth == 0) {
                *close = i;
                return 1;
            }
            i++;
        } else {
            i++;
        }
    }
    return 0;
}

static void pcore_value_skip(const char *text, unsigned int end,
        unsigned int *pos)
{
    while (*pos < end && pcore_value_space(text[*pos])) {
        (*pos)++;
    }
}

static int pcore_value_number(const char *text, unsigned int end,
        unsigned int *pos, double *out)
{
    unsigned int p = *pos;
    double value = 0.0;
    double scale = 0.1;
    int digits = 0;

    while (p < end && text[p] >= '0' && text[p] <= '9') {
        value = value * 10.0 + (double) (text[p] - '0');
        p++;
        digits = 1;
    }
    if (p < end && text[p] == '.') {
        p++;
        while (p < end && text[p] >= '0' && text[p] <= '9') {
            value += (double) (text[p] - '0') * scale;
            scale *= 0.1;
            p++;
            digits = 1;
        }
    }
    if (!digits) {
        return 0;
    }
    *pos = p;
    *out = value;
    return 1;
}

static int pcore_value_signed_number(const char *text, unsigned int end,
        unsigned int *pos, double *out)
{
    int negative = 0;

    if (*pos < end && (text[*pos] == '+' || text[*pos] == '-')) {
        negative = text[*pos] == '-';
        (*pos)++;
    }
    if (!pcore_value_number(text, end, pos, out)) {
        return 0;
    }
    if (negative) {
        *out = -*out;
    }
    return 1;
}

static double pcore_value_clamp(double value, double low, double high)
{
    if (value < low) { return low; }
    if (value > high) { return high; }
    return value;
}

static double pcore_value_srgb(double linear)
{
    linear = pcore_value_clamp(linear, 0.0, 1.0);
    if (linear <= 0.0031308) {
        return 12.92 * linear;
    }
    return 1.055 * pow(linear, 1.0 / 2.4) - 0.055;
}

/* Oklab matrices by Bjorn Ottosson, public domain / MIT:
 * https://bottosson.github.io/posts/oklab/ */
static int pcore_value_oklch(const char *text, unsigned int start,
        unsigned int end, char *replacement, unsigned int replacement_size,
        unsigned int *replacement_len)
{
    unsigned int p = start;
    double lightness;
    double chroma;
    double hue;
    double alpha = 1.0;
    double radians;
    double lab_a;
    double lab_b;
    double l1;
    double m1;
    double s1;
    double l;
    double m;
    double s;
    double red;
    double green;
    double blue;
    int r;
    int g;
    int b;
    int a;
    int wrote;

    pcore_value_skip(text, end, &p);
    if (!pcore_value_signed_number(text, end, &p, &lightness)) {
        return 0;
    }
    if (p < end && text[p] == '%') {
        lightness /= 100.0;
        p++;
    }
    pcore_value_skip(text, end, &p);
    if (!pcore_value_signed_number(text, end, &p, &chroma)) {
        return 0;
    }
    if (p < end && text[p] == '%') {
        return 0;
    }
    pcore_value_skip(text, end, &p);
    if (!pcore_value_signed_number(text, end, &p, &hue)) {
        return 0;
    }
    if (p + 3U <= end && pcore_value_lower(text[p]) == 'd' &&
            pcore_value_lower(text[p + 1U]) == 'e' &&
            pcore_value_lower(text[p + 2U]) == 'g') {
        p += 3U;
    }
    pcore_value_skip(text, end, &p);
    if (p < end && text[p] == '/') {
        p++;
        pcore_value_skip(text, end, &p);
        if (!pcore_value_signed_number(text, end, &p, &alpha)) {
            return 0;
        }
        if (p < end && text[p] == '%') {
            alpha /= 100.0;
            p++;
        }
        pcore_value_skip(text, end, &p);
    }
    if (p != end || lightness < 0.0 || lightness > 1.0 ||
            chroma < 0.0 || chroma > 1.0 ||
            alpha < 0.0 || alpha > 1.0) {
        return 0;
    }

    radians = hue * 3.14159265358979323846 / 180.0;
    lab_a = chroma * cos(radians);
    lab_b = chroma * sin(radians);
    l1 = lightness + 0.3963377774 * lab_a + 0.2158037573 * lab_b;
    m1 = lightness - 0.1055613458 * lab_a - 0.0638541728 * lab_b;
    s1 = lightness - 0.0894841775 * lab_a - 1.2914855480 * lab_b;
    l = l1 * l1 * l1;
    m = m1 * m1 * m1;
    s = s1 * s1 * s1;
    red = pcore_value_srgb(4.0767416621 * l - 3.3077115913 * m +
            0.2309699292 * s);
    green = pcore_value_srgb(-1.2684380046 * l + 2.6097574011 * m -
            0.3413193965 * s);
    blue = pcore_value_srgb(-0.0041960863 * l - 0.7034186147 * m +
            1.7076147010 * s);
    r = (int) floor(red * 255.0 + 0.5);
    g = (int) floor(green * 255.0 + 0.5);
    b = (int) floor(blue * 255.0 + 0.5);
    a = (int) floor(alpha * 255.0 + 0.5);
    if (alpha >= 0.999999) {
        wrote = _snprintf(replacement, replacement_size - 1U,
                "#%02X%02X%02X", r, g, b);
    } else {
        /* libcss truncates 22:10 fixed alpha after multiplying by 255. */
        unsigned int fixed_alpha =
                ((unsigned int) a * 1024U + 254U) / 255U;
        wrote = _snprintf(replacement, replacement_size - 1U,
                "rgba(%d,%d,%d,%.6f)", r, g, b,
                (double) fixed_alpha / 1024.0);
    }
    replacement[replacement_size - 1U] = '\0';
    if (wrote <= 0 || (unsigned int) wrote >= replacement_size) {
        return 0;
    }
    *replacement_len = (unsigned int) wrote;
    return 1;
}

static void pcore_calc_skip(pcore_calc_parser *parser)
{
    pcore_value_skip(parser->text, parser->end, &parser->pos);
}

static int pcore_calc_same_unit(const pcore_calc_value *left,
        const pcore_calc_value *right)
{
    return left->unit_len == right->unit_len &&
            memcmp(left->unit, right->unit, left->unit_len) == 0;
}

static int pcore_calc_unit_to_px(const pcore_calc_value *val, double *out_px)
{
    if (val == NULL || out_px == NULL) {
        return 0;
    }
    if (val->unit_len == 2U &&
            val->unit[0] == 'p' && val->unit[1] == 'x') {
        *out_px = val->number;
        return 1;
    }
    if (val->unit_len == 3U &&
            val->unit[0] == 'r' && val->unit[1] == 'e' &&
            val->unit[2] == 'm') {
        *out_px = val->number * 16.0;
        return 1;
    }
    if (val->unit_len == 2U &&
            val->unit[0] == 'p' && val->unit[1] == 't') {
        *out_px = val->number * (96.0 / 72.0);
        return 1;
    }
    return 0;
}

static int pcore_calc_add(pcore_calc_value *left,
        const pcore_calc_value *right, int subtract)
{
    double left_px;
    double right_px;

    if (!pcore_calc_same_unit(left, right)) {
        if (left->unit_len == 0 && fabs(left->number) < 0.0000001) {
            memcpy(left->unit, right->unit, right->unit_len);
            left->unit_len = right->unit_len;
        } else if (right->unit_len == 0 && fabs(right->number) < 0.0000001) {
            /* Adding/subtracting unitless zero keeps left's unit. */
        } else if (pcore_calc_unit_to_px(left, &left_px) &&
                pcore_calc_unit_to_px(right, &right_px)) {
            left->number = left_px + (subtract ? -right_px : right_px);
            left->unit[0] = 'p';
            left->unit[1] = 'x';
            left->unit_len = 2U;
            return 1;
        } else {
            return 0;
        }
    }
    left->number += subtract ? -right->number : right->number;
    return 1;
}

static int pcore_calc_multiply(pcore_calc_value *left,
        const pcore_calc_value *right, int divide)
{
    if (divide) {
        if (right->unit_len != 0 || fabs(right->number) < 0.0000001) {
            return 0;
        }
        left->number /= right->number;
        return 1;
    }
    if (left->unit_len != 0 && right->unit_len != 0) {
        return 0;
    }
    if (left->unit_len == 0 && right->unit_len != 0) {
        memcpy(left->unit, right->unit, right->unit_len);
        left->unit_len = right->unit_len;
    }
    left->number *= right->number;
    return 1;
}

static int pcore_calc_expression(pcore_calc_parser *parser,
        pcore_calc_value *out, unsigned int depth);

static int pcore_calc_compare(const pcore_calc_value *a,
        const pcore_calc_value *b, int *out_cmp, int *out_use_px)
{
    double a_px;
    double b_px;

    *out_use_px = 0;
    if (pcore_calc_same_unit(a, b)) {
        *out_cmp = (a->number < b->number) ? -1 :
                ((a->number > b->number) ? 1 : 0);
        return 1;
    }
    if (a->unit_len == 0 && fabs(a->number) < 0.0000001) {
        *out_cmp = (0.0 < b->number) ? -1 : ((0.0 > b->number) ? 1 : 0);
        return 1;
    }
    if (b->unit_len == 0 && fabs(b->number) < 0.0000001) {
        *out_cmp = (a->number < 0.0) ? -1 : ((a->number > 0.0) ? 1 : 0);
        return 1;
    }
    if (pcore_calc_unit_to_px(a, &a_px) && pcore_calc_unit_to_px(b, &b_px)) {
        *out_use_px = 1;
        *out_cmp = (a_px < b_px) ? -1 : ((a_px > b_px) ? 1 : 0);
        return 1;
    }
    return 0;
}

static int pcore_calc_eval_math_fn(pcore_calc_parser *parser, int fn_kind,
        pcore_calc_value *out, unsigned int depth)
{
    /* fn_kind: 1=min, 2=max, 3=clamp */
    pcore_calc_value args[8];
    unsigned int argc = 0;
    unsigned int i;

    if (depth >= PCORE_VALUE_DEPTH) {
        return 0;
    }
    for (;;) {
        if (argc >= 8U) {
            return 0;
        }
        if (!pcore_calc_expression(parser, &args[argc], depth + 1U)) {
            return 0;
        }
        argc++;
        pcore_calc_skip(parser);
        if (parser->pos < parser->end && parser->text[parser->pos] == ',') {
            parser->pos++;
            continue;
        }
        break;
    }
    if (parser->pos >= parser->end || parser->text[parser->pos] != ')') {
        return 0;
    }
    parser->pos++;
    if (fn_kind == 3) {
        int cmp_lo = 0;
        int cmp_hi = 0;
        int use_px = 0;
        pcore_calc_value chosen;

        if (argc != 3U) {
            return 0;
        }
        if (!pcore_calc_compare(&args[1], &args[0], &cmp_lo, &use_px) ||
                !pcore_calc_compare(&args[1], &args[2], &cmp_hi, &use_px)) {
            return 0;
        }
        if (cmp_lo < 0) {
            chosen = args[0];
        } else if (cmp_hi > 0) {
            chosen = args[2];
        } else {
            chosen = args[1];
        }
        *out = chosen;
        return 1;
    }
    if (argc == 0) {
        return 0;
    }
    *out = args[0];
    for (i = 1U; i < argc; i++) {
        int cmp = 0;
        int use_px = 0;
        if (!pcore_calc_compare(&args[i], out, &cmp, &use_px)) {
            return 0;
        }
        if ((fn_kind == 1 && cmp < 0) || (fn_kind == 2 && cmp > 0)) {
            *out = args[i];
        }
    }
    return 1;
}

static int pcore_calc_match_fn(const pcore_calc_parser *parser,
        const char *name, unsigned int nlen, unsigned int *out_after_paren)
{
    unsigned int k;
    if (parser->pos + nlen >= parser->end) {
        return 0;
    }
    for (k = 0; k < nlen; k++) {
        if (pcore_value_lower(parser->text[parser->pos + k]) != name[k]) {
            return 0;
        }
    }
    if (parser->text[parser->pos + nlen] != '(') {
        return 0;
    }
    *out_after_paren = parser->pos + nlen + 1U;
    return 1;
}

static int pcore_calc_factor(pcore_calc_parser *parser,
        pcore_calc_value *out, unsigned int depth)
{
    int negative = 0;
    unsigned int unit_start;
    unsigned int after_paren;

    if (depth >= PCORE_VALUE_DEPTH) {
        return 0;
    }
    pcore_calc_skip(parser);
    if (parser->pos < parser->end &&
            (parser->text[parser->pos] == '+' ||
             parser->text[parser->pos] == '-')) {
        negative = parser->text[parser->pos] == '-';
        parser->pos++;
        if (!pcore_calc_factor(parser, out, depth + 1U)) {
            return 0;
        }
        if (negative) {
            out->number = -out->number;
        }
        return 1;
    }
    if (pcore_calc_match_fn(parser, "min", 3U, &after_paren)) {
        parser->pos = after_paren;
        return pcore_calc_eval_math_fn(parser, 1, out, depth + 1U);
    }
    if (pcore_calc_match_fn(parser, "max", 3U, &after_paren)) {
        parser->pos = after_paren;
        return pcore_calc_eval_math_fn(parser, 2, out, depth + 1U);
    }
    if (pcore_calc_match_fn(parser, "clamp", 5U, &after_paren)) {
        parser->pos = after_paren;
        return pcore_calc_eval_math_fn(parser, 3, out, depth + 1U);
    }
    if (pcore_calc_match_fn(parser, "calc", 4U, &after_paren)) {
        parser->pos = after_paren;
        if (!pcore_calc_expression(parser, out, depth + 1U)) {
            return 0;
        }
        pcore_calc_skip(parser);
        if (parser->pos >= parser->end || parser->text[parser->pos] != ')') {
            return 0;
        }
        parser->pos++;
        return 1;
    }
    if (parser->pos < parser->end && parser->text[parser->pos] == '(') {
        parser->pos++;
        if (!pcore_calc_expression(parser, out, depth + 1U)) {
            return 0;
        }
        pcore_calc_skip(parser);
        if (parser->pos >= parser->end || parser->text[parser->pos] != ')') {
            return 0;
        }
        parser->pos++;
        return 1;
    }
    if (!pcore_value_number(parser->text, parser->end, &parser->pos,
            &out->number)) {
        return 0;
    }
    out->unit_len = 0;
    unit_start = parser->pos;
    if (parser->pos < parser->end && parser->text[parser->pos] == '%') {
        out->unit[out->unit_len++] = parser->text[parser->pos++];
    } else {
        while (parser->pos < parser->end &&
                ((parser->text[parser->pos] >= 'a' &&
                  parser->text[parser->pos] <= 'z') ||
                 (parser->text[parser->pos] >= 'A' &&
                  parser->text[parser->pos] <= 'Z'))) {
            if (out->unit_len + 1U >= sizeof(out->unit)) {
                return 0;
            }
            out->unit[out->unit_len++] =
                    pcore_value_lower(parser->text[parser->pos++]);
        }
    }
    if (parser->pos == unit_start) {
        out->unit_len = 0;
    }
    out->unit[out->unit_len] = '\0';
    return 1;
}

static int pcore_calc_term(pcore_calc_parser *parser,
        pcore_calc_value *out, unsigned int depth)
{
    pcore_calc_value right;

    if (!pcore_calc_factor(parser, out, depth)) {
        return 0;
    }
    for (;;) {
        char op;
        pcore_calc_skip(parser);
        if (parser->pos >= parser->end ||
                (parser->text[parser->pos] != '*' &&
                 parser->text[parser->pos] != '/')) {
            return 1;
        }
        op = parser->text[parser->pos++];
        if (!pcore_calc_factor(parser, &right, depth)) {
            return 0;
        }
        if (!pcore_calc_multiply(out, &right, op == '/')) {
            return 0;
        }
    }
}

static int pcore_calc_expression(pcore_calc_parser *parser,
        pcore_calc_value *out, unsigned int depth)
{
    pcore_calc_value right;

    if (!pcore_calc_term(parser, out, depth)) {
        return 0;
    }
    for (;;) {
        char op;
        pcore_calc_skip(parser);
        if (parser->pos >= parser->end ||
                (parser->text[parser->pos] != '+' &&
                 parser->text[parser->pos] != '-')) {
            return 1;
        }
        op = parser->text[parser->pos++];
        if (!pcore_calc_term(parser, &right, depth)) {
            return 0;
        }
        if (!pcore_calc_add(out, &right, op == '-')) {
            return 0;
        }
    }
}

static int pcore_calc_format_value(const pcore_calc_value *val,
        char *replacement, unsigned int replacement_size,
        unsigned int *replacement_len)
{
    double number;
    int wrote;
    unsigned int len;

    number = val->number;
    if (number != number || number < -1000000000.0 || number > 1000000000.0) {
        return 0;
    }
    if (fabs(number) < 0.0000005) {
        number = 0.0;
    }
    wrote = _snprintf(replacement, replacement_size - 1U, "%.6f", number);
    replacement[replacement_size - 1U] = '\0';
    if (wrote <= 0 || (unsigned int) wrote >= replacement_size) {
        return 0;
    }
    len = (unsigned int) wrote;
    while (len > 0 && replacement[len - 1U] == '0') {
        len--;
    }
    if (len > 0 && replacement[len - 1U] == '.') {
        len--;
    }
    if (len == 0 || (len == 1 && replacement[0] == '-')) {
        replacement[0] = '0';
        len = 1;
    }
    if (len + val->unit_len + 1U > replacement_size) {
        return 0;
    }
    memcpy(replacement + len, val->unit, val->unit_len);
    len += val->unit_len;
    replacement[len] = '\0';
    *replacement_len = len;
    return 1;
}

static int pcore_value_calc(const char *text, unsigned int start,
        unsigned int end, char *replacement, unsigned int replacement_size,
        unsigned int *replacement_len)
{
    pcore_calc_parser parser;
    pcore_calc_value value;

    parser.text = text;
    parser.pos = start;
    parser.end = end;
    if (!pcore_calc_expression(&parser, &value, 0)) {
        return 0;
    }
    pcore_calc_skip(&parser);
    if (parser.pos != end) {
        return 0;
    }
    return pcore_calc_format_value(&value, replacement, replacement_size,
            replacement_len);
}

static int pcore_value_math_fn(const char *text, unsigned int start,
        unsigned int end, int fn_kind, char *replacement,
        unsigned int replacement_size, unsigned int *replacement_len)
{
    pcore_calc_parser parser;
    pcore_calc_value value;

    parser.text = text;
    parser.pos = start;
    parser.end = end + 1U; /* include closing ')' for eval_math_fn */
    if (!pcore_calc_eval_math_fn(&parser, fn_kind, &value, 0)) {
        return 0;
    }
    if (parser.pos != end + 1U) {
        return 0;
    }
    return pcore_calc_format_value(&value, replacement, replacement_size,
            replacement_len);
}

/* Convert CSS Color 4 space-separated rgb(R G B [/ A]) or hsl(H S% L% [/ A])
 * to CSS3 comma-separated rgb()/rgba()/hsl()/hsla() accepted by libcss 3.11.
 * Returns 0 if already comma-separated or unconvertible. */
static int pcore_value_color4_rgb(const char *css, unsigned int start,
        unsigned int end, char *replacement, unsigned int replacement_size,
        unsigned int *replacement_len)
{
    unsigned int p = start;
    double ch[3];
    double alpha = 1.0;
    int has_alpha = 0;
    int k;
    int rgb_i[3];
    int wrote;

    for (k = 0; k < 3; k++) {
        pcore_value_skip(css, end, &p);
        if (!pcore_value_number(css, end, &p, &ch[k])) {
            return 0;
        }
        if (p < end && css[p] == '%') {
            ch[k] = ch[k] * 2.55;
            p++;
        }
        pcore_value_skip(css, end, &p);
        if (k < 2 && p < end && css[p] == ',') {
            return 0; /* legacy comma syntax: leave untouched */
        }
    }
    pcore_value_skip(css, end, &p);
    if (p < end) {
        if (css[p] != '/') {
            return 0;
        }
        p++;
        pcore_value_skip(css, end, &p);
        if (!pcore_value_number(css, end, &p, &alpha)) {
            return 0;
        }
        if (p < end && css[p] == '%') {
            alpha /= 100.0;
            p++;
        }
        has_alpha = 1;
        pcore_value_skip(css, end, &p);
        if (p != end) {
            return 0;
        }
    }
    for (k = 0; k < 3; k++) {
        if (ch[k] < 0.0) { ch[k] = 0.0; }
        if (ch[k] > 255.0) { ch[k] = 255.0; }
        rgb_i[k] = (int) floor(ch[k] + 0.5);
    }
    if (alpha < 0.0) { alpha = 0.0; }
    if (alpha > 1.0) { alpha = 1.0; }
    if (!has_alpha || alpha >= 0.999999) {
        wrote = _snprintf(replacement, replacement_size - 1U,
                "rgb(%d,%d,%d)", rgb_i[0], rgb_i[1], rgb_i[2]);
    } else {
        unsigned int a = (unsigned int) floor(alpha * 255.0 + 0.5);
        unsigned int fixed_alpha = (a * 1024U + 254U) / 255U;
        wrote = _snprintf(replacement, replacement_size - 1U,
                "rgba(%d,%d,%d,%.6f)", rgb_i[0], rgb_i[1], rgb_i[2],
                (double) fixed_alpha / 1024.0);
    }
    replacement[replacement_size - 1U] = '\0';
    if (wrote <= 0 || (unsigned int) wrote >= replacement_size) {
        return 0;
    }
    *replacement_len = (unsigned int) wrote;
    return 1;
}

static int pcore_value_color4_hsl(const char *css, unsigned int start,
        unsigned int end, char *replacement, unsigned int replacement_size,
        unsigned int *replacement_len)
{
    unsigned int p = start;
    double h;
    double s;
    double l;
    double alpha = 1.0;
    int has_alpha = 0;
    int wrote;

    pcore_value_skip(css, end, &p);
    if (!pcore_value_number(css, end, &p, &h)) {
        return 0;
    }
    if (p + 3U <= end && pcore_value_lower(css[p]) == 'd' &&
            pcore_value_lower(css[p + 1U]) == 'e' &&
            pcore_value_lower(css[p + 2U]) == 'g') {
        p += 3U;
    } else if (p + 4U <= end && pcore_value_lower(css[p]) == 't' &&
            pcore_value_lower(css[p + 1U]) == 'u' &&
            pcore_value_lower(css[p + 2U]) == 'r' &&
            pcore_value_lower(css[p + 3U]) == 'n') {
        h *= 360.0;
        p += 4U;
    }
    pcore_value_skip(css, end, &p);
    if (p < end && css[p] == ',') {
        return 0; /* legacy comma syntax */
    }
    if (!pcore_value_number(css, end, &p, &s)) {
        return 0;
    }
    if (p < end && css[p] == '%') { p++; }
    pcore_value_skip(css, end, &p);
    if (p < end && css[p] == ',') {
        return 0;
    }
    if (!pcore_value_number(css, end, &p, &l)) {
        return 0;
    }
    if (p < end && css[p] == '%') { p++; }
    pcore_value_skip(css, end, &p);
    if (p < end) {
        if (css[p] != '/') {
            return 0;
        }
        p++;
        pcore_value_skip(css, end, &p);
        if (!pcore_value_number(css, end, &p, &alpha)) {
            return 0;
        }
        if (p < end && css[p] == '%') {
            alpha /= 100.0;
            p++;
        }
        has_alpha = 1;
        pcore_value_skip(css, end, &p);
        if (p != end) {
            return 0;
        }
    }
    if (s < 0.0) { s = 0.0; }
    if (s > 100.0) { s = 100.0; }
    if (l < 0.0) { l = 0.0; }
    if (l > 100.0) { l = 100.0; }
    if (alpha < 0.0) { alpha = 0.0; }
    if (alpha > 1.0) { alpha = 1.0; }
    if (!has_alpha || alpha >= 0.999999) {
        wrote = _snprintf(replacement, replacement_size - 1U,
                "hsl(%.2f,%.2f%%,%.2f%%)", h, s, l);
    } else {
        wrote = _snprintf(replacement, replacement_size - 1U,
                "hsla(%.2f,%.2f%%,%.2f%%,%.4f)", h, s, l, alpha);
    }
    replacement[replacement_size - 1U] = '\0';
    if (wrote <= 0 || (unsigned int) wrote >= replacement_size) {
        return 0;
    }
    *replacement_len = (unsigned int) wrote;
    return 1;
}

/* Resolve CSS Color 5 light-dark(light, dark) to its light-scheme branch. */
static int pcore_value_light_dark(const char *css, unsigned int start,
        unsigned int end, char *replacement, unsigned int cap,
        unsigned int *replacement_len)
{
    unsigned int p = start;
    unsigned int depth = 0;
    unsigned int comma = end;
    unsigned int arg_start;
    unsigned int arg_end;
    unsigned int len;
    int quote = 0;

    while (p < end) {
        if (quote != 0) {
            if (css[p] == '\\' && p + 1U < end) {
                p += 2U;
                continue;
            }
            if (css[p] == quote) {
                quote = 0;
            }
            p++;
            continue;
        }
        if (css[p] == '\'' || css[p] == '"') {
            quote = css[p++];
            continue;
        }
        if (css[p] == '(') {
            depth++;
        } else if (css[p] == ')') {
            if (depth == 0) { return 0; }
            depth--;
        } else if (css[p] == ',' && depth == 0) {
            comma = p;
            break;
        }
        p++;
    }
    if (comma >= end) {
        return 0;
    }
    arg_start = start;
    arg_end = comma;
    while (arg_start < arg_end && pcore_value_space(css[arg_start])) {
        arg_start++;
    }
    while (arg_end > arg_start && pcore_value_space(css[arg_end - 1U])) {
        arg_end--;
    }
    len = arg_end - arg_start;
    if (len == 0 || len >= cap) {
        return 0;
    }
    memcpy(replacement, css + arg_start, len);
    replacement[len] = '\0';
    *replacement_len = len;
    return 1;
}

static int pcore_value_is_ident_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_';
}

static int pcore_value_ci_word(const char *css, unsigned int len,
        unsigned int pos, const char *word, unsigned int wlen)
{
    unsigned int k;
    if (pos + wlen > len) {
        return 0;
    }
    if (pos > 0 && pcore_value_is_ident_char(css[pos - 1U])) {
        return 0;
    }
    if (pos + wlen < len && pcore_value_is_ident_char(css[pos + wlen])) {
        return 0;
    }
    for (k = 0; k < wlen; k++) {
        char c = css[pos + k];
        if (c >= 'A' && c <= 'Z') {
            c = (char) (c + ('a' - 'A'));
        }
        if (c != word[k]) {
            return 0;
        }
    }
    return 1;
}

static int pcore_str_ci_contains(const char *s, unsigned int start,
        unsigned int end, const char *needle)
{
    unsigned int nlen = (unsigned int) strlen(needle);
    unsigned int i;
    unsigned int k;

    if (nlen == 0U || end < start || end - start < nlen) {
        return 0;
    }
    for (i = start; i + nlen <= end; i++) {
        int match = 1;
        for (k = 0; k < nlen; k++) {
            if (pcore_value_lower(s[i + k]) != needle[k]) {
                match = 0;
                break;
            }
        }
        if (match) {
            return 1;
        }
    }
    return 0;
}

static unsigned int pcore_skip_ws_comments(const char *css,
        unsigned int start, unsigned int end)
{
    unsigned int p = start;
    for (;;) {
        while (p < end && pcore_value_space(css[p])) {
            p++;
        }
        if (p + 1U < end && css[p] == '/' && css[p + 1U] == '*') {
            p += 2U;
            while (p + 1U < end &&
                    !(css[p] == '*' && css[p + 1U] == '/')) {
                p++;
            }
            p = (p + 1U < end) ? p + 2U : end;
            continue;
        }
        return p;
    }
}

static int pcore_supports_is_negated(const char *css, unsigned int start,
        unsigned int end)
{
    unsigned int p = pcore_skip_ws_comments(css, start, end);
    if (p + 3U <= end &&
            pcore_value_lower(css[p]) == 'n' &&
            pcore_value_lower(css[p + 1U]) == 'o' &&
            pcore_value_lower(css[p + 2U]) == 't' &&
            (p + 3U == end || pcore_value_space(css[p + 3U]) ||
             css[p + 3U] == '(')) {
        return 1;
    }
    return 0;
}

int pcore_css_supports_condition_is_supported(const char *css,
        unsigned int start, unsigned int end)
{
    if (css == NULL || start >= end) {
        return 0;
    }
    if (pcore_supports_is_negated(css, start, end)) {
        return 0;
    }
    /* Reject feature queries testing unsupported layout/selector engines. */
    if (pcore_str_ci_contains(css, start, end, "selector(") ||
            pcore_str_ci_contains(css, start, end, "grid") ||
            pcore_str_ci_contains(css, start, end, "container") ||
            pcore_str_ci_contains(css, start, end, "backdrop-filter") ||
            pcore_str_ci_contains(css, start, end, "color-mix") ||
            pcore_str_ci_contains(css, start, end, "anchor(") ||
            pcore_str_ci_contains(css, start, end, "sticky") ||
            pcore_str_ci_contains(css, start, end, "contents")) {
        return 0;
    }
    if (pcore_str_ci_contains(css, start, end, "light-dark(") ||
            pcore_str_ci_contains(css, start, end, "oklch(") ||
            pcore_str_ci_contains(css, start, end, "rgb(") ||
            pcore_str_ci_contains(css, start, end, "hsl(") ||
            pcore_str_ci_contains(css, start, end, "calc(") ||
            pcore_str_ci_contains(css, start, end, "min(") ||
            pcore_str_ci_contains(css, start, end, "max(") ||
            pcore_str_ci_contains(css, start, end, "clamp(") ||
            pcore_str_ci_contains(css, start, end, "flex") ||
            pcore_str_ci_contains(css, start, end, "gap:") ||
            pcore_str_ci_contains(css, start, end, "margin-inline") ||
            pcore_str_ci_contains(css, start, end, "padding-inline") ||
            pcore_str_ci_contains(css, start, end, "inset:") ||
            pcore_str_ci_contains(css, start, end, "--") ||
            pcore_str_ci_contains(css, start, end, "color:")) {
        return 1;
    }
    return 0;
}

/* Split a selector string on top-level commas (outside (), [], quotes, comments).
 * Writes up to max_items (start, len) spans. Returns item count or -1 on overflow. */
typedef struct pcore_sel_span {
    unsigned int start;
    unsigned int len;
} pcore_sel_span;

static int pcore_split_top_commas(const char *s, unsigned int len,
        pcore_sel_span *items, int max_items)
{
    unsigned int i = 0;
    unsigned int seg = 0;
    unsigned int pdepth = 0;
    unsigned int bdepth = 0;
    int quote = 0;
    int comment = 0;
    int count = 0;

    while (i <= len) {
        int at_sep = 0;
        if (i == len) {
            at_sep = 1;
        } else if (comment) {
            if (s[i] == '*' && i + 1U < len && s[i + 1U] == '/') {
                i += 2U;
                comment = 0;
            } else {
                i++;
            }
            continue;
        } else if (quote != 0) {
            if (s[i] == '\\' && i + 1U < len) {
                i += 2U;
            } else {
                if (s[i] == quote) { quote = 0; }
                i++;
            }
            continue;
        } else if (s[i] == '/' && i + 1U < len && s[i + 1U] == '*') {
            comment = 1;
            i += 2U;
            continue;
        } else if (s[i] == '\'' || s[i] == '"') {
            quote = s[i++];
            continue;
        } else if (s[i] == '(') {
            pdepth++;
            i++;
            continue;
        } else if (s[i] == ')' && pdepth > 0U) {
            pdepth--;
            i++;
            continue;
        } else if (s[i] == '[') {
            bdepth++;
            i++;
            continue;
        } else if (s[i] == ']' && bdepth > 0U) {
            bdepth--;
            i++;
            continue;
        } else if (s[i] == ',' && pdepth == 0U && bdepth == 0U) {
            at_sep = 1;
        } else {
            i++;
            continue;
        }

        if (at_sep) {
            unsigned int a = seg;
            unsigned int b = i;
            while (a < b && pcore_value_space(s[a])) { a++; }
            while (b > a && pcore_value_space(s[b - 1U])) { b--; }
            if (b > a) {
                if (count >= max_items) {
                    return -1;
                }
                items[count].start = a;
                items[count].len = b - a;
                count++;
            }
            i++;
            seg = i;
        }
    }
    return count;
}

/* Find the innermost :is(...) or :where(...) call inside selector s[0..len).
 * Returns 1 if found, setting fn_start (at ':'), open (at '('), close (at ')'). */
static int pcore_find_innermost_is_where(const char *s, unsigned int len,
        unsigned int *out_fn, unsigned int *out_open, unsigned int *out_close)
{
    unsigned int i = 0;
    int quote = 0;
    int comment = 0;
    int found = 0;
    unsigned int best_fn = 0;
    unsigned int best_open = 0;
    unsigned int best_close = 0;

    while (i < len) {
        if (comment) {
            if (s[i] == '*' && i + 1U < len && s[i + 1U] == '/') {
                i += 2U;
                comment = 0;
            } else {
                i++;
            }
            continue;
        }
        if (quote != 0) {
            if (s[i] == '\\' && i + 1U < len) {
                i += 2U;
            } else {
                if (s[i] == quote) { quote = 0; }
                i++;
            }
            continue;
        }
        if (s[i] == '/' && i + 1U < len && s[i + 1U] == '*') {
            comment = 1;
            i += 2U;
            continue;
        }
        if (s[i] == '\'' || s[i] == '"') {
            quote = s[i++];
            continue;
        }
        if (s[i] == ':') {
            unsigned int open = 0;
            unsigned int close = 0;
            int matched = 0;
            if (i + 4U <= len &&
                    pcore_value_lower(s[i + 1U]) == 'i' &&
                    pcore_value_lower(s[i + 2U]) == 's' &&
                    s[i + 3U] == '(') {
                open = i + 3U;
                matched = 1;
            } else if (i + 7U <= len &&
                    pcore_value_lower(s[i + 1U]) == 'w' &&
                    pcore_value_lower(s[i + 2U]) == 'h' &&
                    pcore_value_lower(s[i + 3U]) == 'e' &&
                    pcore_value_lower(s[i + 4U]) == 'r' &&
                    pcore_value_lower(s[i + 5U]) == 'e' &&
                    s[i + 6U] == '(') {
                open = i + 6U;
                matched = 1;
            }
            if (matched && pcore_value_function_close(s, len, open, &close)) {
                /* Prefer the deepest (latest-starting, smallest-span) match. */
                if (!found || (close - i) < (best_close - best_fn)) {
                    found = 1;
                    best_fn = i;
                    best_open = open;
                    best_close = close;
                }
            }
        }
        i++;
    }
    if (found) {
        *out_fn = best_fn;
        *out_open = best_open;
        *out_close = best_close;
    }
    return found;
}

#define PCORE_IS_MAX_SELECTORS 24
#define PCORE_IS_MAX_BYTES     4096U

/* Flatten :is(...) and :where(...) inside one rule selector prelude.
 * Appends flattened result into `out` and returns 1 if transformed, 0 otherwise. */
static int pcore_flatten_is_where_prelude(const char *src, unsigned int len,
        pcore_value_buffer *out)
{
    char *cur;
    unsigned int cur_len;
    unsigned int iter;
    int changed = 0;

    if (len == 0U || len > PCORE_IS_MAX_BYTES) {
        return 0;
    }
    if (!pcore_str_ci_contains(src, 0U, len, ":is(") &&
            !pcore_str_ci_contains(src, 0U, len, ":where(")) {
        return 0;
    }
    cur = (char *) malloc(len + 1U);
    if (cur == NULL) {
        return 0;
    }
    memcpy(cur, src, len);
    cur[len] = '\0';
    cur_len = len;

    for (iter = 0; iter < 12U; iter++) {
        pcore_sel_span sels[PCORE_IS_MAX_SELECTORS];
        int sel_count;
        int sidx;
        int iter_changed = 0;
        pcore_value_buffer next;
        int total_emitted = 0;

        if (!pcore_str_ci_contains(cur, 0U, cur_len, ":is(") &&
                !pcore_str_ci_contains(cur, 0U, cur_len, ":where(")) {
            break;
        }
        sel_count = pcore_split_top_commas(cur, cur_len, sels,
                PCORE_IS_MAX_SELECTORS);
        if (sel_count <= 0) {
            break;
        }
        next.data = (char *) malloc(cur_len + 128U);
        if (next.data == NULL) {
            free(cur);
            return 0;
        }
        next.len = 0;
        next.cap = cur_len + 128U;
        next.limit = PCORE_IS_MAX_BYTES;
        next.data[0] = '\0';

        for (sidx = 0; sidx < sel_count; sidx++) {
            const char *sel = cur + sels[sidx].start;
            unsigned int slen = sels[sidx].len;
            unsigned int fn_pos = 0;
            unsigned int open_pos = 0;
            unsigned int close_pos = 0;

            if (pcore_find_innermost_is_where(sel, slen, &fn_pos, &open_pos,
                    &close_pos)) {
                pcore_sel_span args[PCORE_IS_MAX_SELECTORS];
                int arg_count = pcore_split_top_commas(sel + open_pos + 1U,
                        close_pos - (open_pos + 1U), args,
                        PCORE_IS_MAX_SELECTORS);
                int aidx;
                if (arg_count > 0) {
                    iter_changed = 1;
                    for (aidx = 0; aidx < arg_count; aidx++) {
                        if (total_emitted >= PCORE_IS_MAX_SELECTORS) {
                            break;
                        }
                        if (total_emitted > 0 &&
                                !pcore_value_append(&next, ",", 1U)) {
                            free(next.data);
                            free(cur);
                            return 0;
                        }
                        if (!pcore_value_append(&next, sel, fn_pos) ||
                                !pcore_value_append(&next,
                                        sel + open_pos + 1U + args[aidx].start,
                                        args[aidx].len) ||
                                !pcore_value_append(&next, sel + close_pos + 1U,
                                        slen - (close_pos + 1U))) {
                            free(next.data);
                            free(cur);
                            return 0;
                        }
                        total_emitted++;
                    }
                    continue;
                }
            }
            if (total_emitted < PCORE_IS_MAX_SELECTORS) {
                if (total_emitted > 0 && !pcore_value_append(&next, ",", 1U)) {
                    free(next.data);
                    free(cur);
                    return 0;
                }
                if (!pcore_value_append(&next, sel, slen)) {
                    free(next.data);
                    free(cur);
                    return 0;
                }
                total_emitted++;
            }
        }
        if (!iter_changed) {
            free(next.data);
            break;
        }
        free(cur);
        cur = next.data;
        cur_len = next.len;
        changed = 1;
    }

    if (changed) {
        int ok = pcore_value_append(out, cur, cur_len);
        free(cur);
        return ok;
    }
    free(cur);
    return 0;
}

static int pcore_prelude_starts_at_word(const char *css, unsigned int start,
        unsigned int end, const char *word, unsigned int wlen,
        unsigned int *out_after)
{
    unsigned int p = pcore_skip_ws_comments(css, start, end);
    unsigned int k;

    if (p + 1U + wlen > end || css[p] != '@') {
        return 0;
    }
    p++;
    for (k = 0; k < wlen; k++) {
        if (pcore_value_lower(css[p + k]) != word[k]) {
            return 0;
        }
    }
    p += wlen;
    if (p < end && pcore_value_name_char(css[p])) {
        return 0;
    }
    if (out_after != NULL) {
        *out_after = p;
    }
    return 1;
}

static int pcore_split_decl_tokens(const char *s, unsigned int len,
        pcore_sel_span *out, int max_out, int *out_important);

/* Rewrite `X::-webkit-scrollbar { display:none / width:0 / height:0 }` rules
 * into `X { column-span:all }` so LibCSS preserves scrollbar-hiding intent on
 * the parent scroll container without breaking sibling rules. */
static int pcore_rewrite_webkit_scrollbar_rule(const char *css,
        unsigned int len, unsigned int seg, unsigned int brace_pos,
        pcore_value_buffer *out, unsigned int *out_after_close)
{
    unsigned int close_pos;
    unsigned int depth = 1U;
    int quote = 0;
    int comment = 0;
    unsigned int p;
    int hides_sb = 0;
    int important = 0;
    pcore_sel_span sels[32];
    int nsels;
    int sidx;
    int emitted = 0;

    if (!pcore_str_ci_contains(css, seg, brace_pos, "-webkit-scrollbar")) {
        return 0;
    }
    close_pos = brace_pos + 1U;
    while (close_pos < len && depth > 0U) {
        char c = css[close_pos];
        if (comment) {
            if (c == '*' && close_pos + 1U < len && css[close_pos + 1U] == '/') {
                comment = 0;
                close_pos += 2U;
                continue;
            }
            close_pos++;
            continue;
        }
        if (quote != 0) {
            if (c == '\\' && close_pos + 1U < len) {
                close_pos += 2U;
                continue;
            }
            if (c == quote) { quote = 0; }
            close_pos++;
            continue;
        }
        if (c == '/' && close_pos + 1U < len && css[close_pos + 1U] == '*') {
            comment = 1;
            close_pos += 2U;
            continue;
        }
        if (c == '\'' || c == '"') { quote = c; close_pos++; continue; }
        if (c == '{') { depth++; }
        else if (c == '}') {
            depth--;
            if (depth == 0U) { break; }
        }
        close_pos++;
    }
    if (depth != 0U || close_pos >= len) {
        return 0;
    }

    /* Check if the declaration block hides the scrollbar. */
    p = brace_pos + 1U;
    while (p < close_pos) {
        unsigned int dstart;
        unsigned int dend;
        unsigned int colon;
        unsigned int vstart;
        unsigned int vend;
        pcore_sel_span tok[2];
        int ntok;
        int dimp = 0;

        while (p < close_pos && (pcore_value_space(css[p]) || css[p] == ';')) {
            p++;
        }
        if (p >= close_pos) { break; }
        dstart = p;
        dend = dstart;
        while (dend < close_pos && css[dend] != ';') { dend++; }
        colon = dstart;
        while (colon < dend && css[colon] != ':') { colon++; }
        if (colon < dend) {
            unsigned int nend = colon;
            while (nend > dstart && pcore_value_space(css[nend - 1U])) {
                nend--;
            }
            vstart = colon + 1U;
            vend = dend;
            ntok = pcore_split_decl_tokens(css + vstart, vend - vstart,
                    tok, 2, &dimp);
            if (ntok == 1) {
                const char *tv = css + vstart + tok[0].start;
                unsigned int tl = tok[0].len;
                if (nend - dstart == 7U &&
                        pcore_value_ci_word(css, nend, dstart, "display", 7U) &&
                        tl == 4U &&
                        pcore_value_ci_word(tv, tl, 0U, "none", 4U)) {
                    hides_sb = 1;
                    if (dimp) { important = 1; }
                } else if (((nend - dstart == 5U &&
                             pcore_value_ci_word(css, nend, dstart, "width", 5U)) ||
                            (nend - dstart == 6U &&
                             pcore_value_ci_word(css, nend, dstart, "height", 6U)))) {
                    unsigned int np = 0;
                    double v = 1.0;
                    if (pcore_value_number(tv, tl, &np, &v) && v == 0.0) {
                        hides_sb = 1;
                        if (dimp) { important = 1; }
                    }
                }
            }
        }
        p = dend + 1U;
    }
    if (!hides_sb) {
        return 0;
    }

    nsels = pcore_split_top_commas(css + seg, brace_pos - seg, sels, 32);
    if (nsels <= 0) {
        return 0;
    }
    for (sidx = 0; sidx < nsels; sidx++) {
        const char *sel = css + seg + sels[sidx].start;
        unsigned int slen = sels[sidx].len;
        unsigned int strip_end = 0U;

        if (slen > 19U && sel[slen - 19U] == ':' && sel[slen - 18U] == ':' &&
                pcore_value_ci_word(sel, slen, slen - 17U,
                        "-webkit-scrollbar", 17U)) {
            strip_end = slen - 19U;
        } else if (slen > 18U && sel[slen - 18U] == ':' &&
                pcore_value_ci_word(sel, slen, slen - 17U,
                        "-webkit-scrollbar", 17U)) {
            strip_end = slen - 18U;
        } else {
            continue;
        }
        while (strip_end > 0U && pcore_value_space(sel[strip_end - 1U])) {
            strip_end--;
        }
        if (strip_end == 0U) {
            continue;
        }
        if (emitted > 0 && !pcore_value_append(out, ",", 1U)) {
            return -1;
        }
        if (!pcore_value_append(out, sel, strip_end)) {
            return -1;
        }
        emitted++;
    }
    if (emitted == 0) {
        return 0;
    }
    if (important) {
        if (!pcore_value_append(out, "{column-span:all !important}", 28U)) {
            return -1;
        }
    } else {
        if (!pcore_value_append(out, "{column-span:all}", 17U)) {
            return -1;
        }
    }
    *out_after_close = close_pos + 1U;
    return 1;
}

char *pcore_css_compat_structure(const char *css, unsigned int len,
        unsigned int *out_len)
{
    pcore_value_buffer out;
    unsigned long limit;
    unsigned int i = 0;
    unsigned int seg = 0;
    unsigned int conversions = 0;
    int quote = 0;
    int comment = 0;
    int pending_keyframes = 0;
    unsigned int keyframes_depth = 0;
    /* brace_mode[d]: 0=decl/leaf, 1=keep-group, 2=unwrap-group, 3=skip-block */
    unsigned char brace_mode[64];
    unsigned int bdepth = 0;
    unsigned int skip_depth = 0;

    if (css == NULL || out_len == NULL || len < 6U) {
        return NULL;
    }
    if (!pcore_str_ci_contains(css, 0U, len, "@layer") &&
            !pcore_str_ci_contains(css, 0U, len, "@supports") &&
            !pcore_str_ci_contains(css, 0U, len, "@property") &&
            !pcore_str_ci_contains(css, 0U, len, ":is(") &&
            !pcore_str_ci_contains(css, 0U, len, ":where(") &&
            !pcore_str_ci_contains(css, 0U, len, "-webkit-scrollbar")) {
        return NULL;
    }
    limit = (unsigned long) len * 4UL + 8192UL;
    if (limit > 0x7ffffffeUL) {
        return NULL;
    }
    out.cap = len + 128U;
    if (out.cap < len || out.cap > (unsigned int) limit + 1U) {
        out.cap = (unsigned int) limit + 1U;
    }
    out.data = (char *) malloc(out.cap);
    if (out.data == NULL) {
        return NULL;
    }
    out.len = 0;
    out.limit = (unsigned int) limit;
    out.data[0] = '\0';

    while (i < len) {
        if (comment) {
            if (css[i] == '*' && i + 1U < len && css[i + 1U] == '/') {
                i += 2U;
                comment = 0;
            } else {
                i++;
            }
            continue;
        }
        if (quote != 0) {
            if (css[i] == '\\' && i + 1U < len) {
                i += 2U;
            } else {
                if (css[i] == quote) { quote = 0; }
                i++;
            }
            continue;
        }
        if (css[i] == '/' && i + 1U < len && css[i + 1U] == '*') {
            comment = 1;
            i += 2U;
            continue;
        }
        if (css[i] == '\'' || css[i] == '"') {
            quote = css[i++];
            continue;
        }
        if (css[i] == ';') {
            int in_rule_list = (skip_depth == 0U &&
                    (bdepth == 0U || brace_mode[bdepth - 1U] == 1U ||
                     brace_mode[bdepth - 1U] == 2U));
            if (skip_depth == 0U) {
                if (in_rule_list && pcore_prelude_starts_at_word(css, seg, i,
                        "layer", 5U, NULL)) {
                    if (!pcore_value_append(&out, " ", 1U)) {
                        free(out.data);
                        return NULL;
                    }
                    conversions++;
                } else {
                    if (!pcore_value_append(&out, css + seg, i - seg + 1U)) {
                        free(out.data);
                        return NULL;
                    }
                }
            }
            i++;
            seg = i;
            continue;
        }
        if (css[i] == '{') {
            unsigned char mode = 0;
            int in_rule_list = (skip_depth == 0U &&
                    (bdepth == 0U || brace_mode[bdepth - 1U] == 1U ||
                     brace_mode[bdepth - 1U] == 2U));

            if (skip_depth > 0U) {
                mode = 3U;
                skip_depth++;
            } else if (in_rule_list) {
                unsigned int after_at = 0;
                if (pcore_prelude_starts_at_word(css, seg, i, "layer", 5U,
                        &after_at)) {
                    mode = 2U;
                    conversions++;
                    if (!pcore_value_append(&out, " ", 1U)) {
                        free(out.data);
                        return NULL;
                    }
                } else if (pcore_prelude_starts_at_word(css, seg, i,
                        "supports", 8U, &after_at)) {
                    if (pcore_css_supports_condition_is_supported(css,
                            after_at, i)) {
                        mode = 2U;
                        conversions++;
                        if (!pcore_value_append(&out, " ", 1U)) {
                            free(out.data);
                            return NULL;
                        }
                    } else if (pcore_supports_is_negated(css, after_at, i)) {
                        mode = 3U;
                        skip_depth = 1U;
                        conversions++;
                    } else {
                        mode = 1U;
                        if (!pcore_value_append(&out, css + seg,
                                i - seg + 1U)) {
                            free(out.data);
                            return NULL;
                        }
                    }
                } else if (pcore_prelude_starts_at_word(css, seg, i,
                        "property", 8U, NULL)) {
                    mode = 3U;
                    skip_depth = 1U;
                    conversions++;
                } else if (pcore_prelude_starts_at_word(css, seg, i,
                        "media", 5U, NULL) ||
                        pcore_prelude_starts_at_word(css, seg, i,
                        "document", 8U, NULL) ||
                        pcore_prelude_starts_at_word(css, seg, i,
                        "container", 9U, NULL) ||
                        pcore_prelude_starts_at_word(css, seg, i,
                        "scope", 5U, NULL)) {
                    mode = 1U;
                    if (!pcore_value_append(&out, css + seg, i - seg + 1U)) {
                        free(out.data);
                        return NULL;
                    }
                } else if (pcore_prelude_starts_at_word(css, seg, i,
                        "keyframes", 9U, NULL) ||
                        pcore_prelude_starts_at_word(css, seg, i,
                        "-webkit-keyframes", 17U, NULL) ||
                        pcore_prelude_starts_at_word(css, seg, i,
                        "font-face", 9U, NULL) ||
                        pcore_prelude_starts_at_word(css, seg, i,
                        "page", 4U, NULL)) {
                    mode = 0U;
                    if (!pcore_value_append(&out, css + seg, i - seg + 1U)) {
                        free(out.data);
                        return NULL;
                    }
                } else {
                    unsigned int sb_next = 0;
                    int sb_rc = pcore_rewrite_webkit_scrollbar_rule(css, len,
                            seg, i, &out, &sb_next);
                    if (sb_rc < 0) {
                        free(out.data);
                        return NULL;
                    }
                    if (sb_rc > 0) {
                        conversions++;
                        i = sb_next;
                        seg = sb_next;
                        continue;
                    }
                    mode = 0U;
                    if (pcore_flatten_is_where_prelude(css + seg, i - seg,
                            &out)) {
                        conversions++;
                        if (!pcore_value_append(&out, "{", 1U)) {
                            free(out.data);
                            return NULL;
                        }
                    } else {
                        if (!pcore_value_append(&out, css + seg,
                                i - seg + 1U)) {
                            free(out.data);
                            return NULL;
                        }
                    }
                }
            } else {
                mode = 0U;
                if (!pcore_value_append(&out, css + seg, i - seg + 1U)) {
                    free(out.data);
                    return NULL;
                }
            }
            if (bdepth < 64U) {
                brace_mode[bdepth++] = mode;
            }
            i++;
            seg = i;
            continue;
        }
        if (css[i] == '}') {
            unsigned char popped = 0U;
            if (bdepth > 0U) {
                popped = brace_mode[--bdepth];
            }
            if (skip_depth > 0U) {
                skip_depth--;
            } else if (popped == 2U) {
                if (i > seg && !pcore_value_append(&out, css + seg, i - seg)) {
                    free(out.data);
                    return NULL;
                }
                if (!pcore_value_append(&out, " ", 1U)) {
                    free(out.data);
                    return NULL;
                }
            } else {
                if (!pcore_value_append(&out, css + seg, i - seg + 1U)) {
                    free(out.data);
                    return NULL;
                }
            }
            i++;
            seg = i;
            continue;
        }
        i++;
    }
    if (skip_depth == 0U && i > seg) {
        if (!pcore_value_append(&out, css + seg, i - seg)) {
            free(out.data);
            return NULL;
        }
    }
    if (conversions == 0U) {
        free(out.data);
        return NULL;
    }
    *out_len = out.len;
    return out.data;
}

/* Return 1 when `pos` sits at the start of a CSS property declaration
 * (beginning of string, or preceded only by whitespace/comments after '{' or ';'). */
static int pcore_value_at_decl_start(const char *css, unsigned int pos)
{
    unsigned int p = pos;
    for (;;) {
        while (p > 0U && pcore_value_space(css[p - 1U])) {
            p--;
        }
        if (p >= 2U && css[p - 1U] == '/' && css[p - 2U] == '*') {
            p -= 2U;
            while (p >= 2U && !(css[p - 1U] == '*' && css[p - 2U] == '/')) {
                p--;
            }
            p = (p >= 2U) ? p - 2U : 0U;
            continue;
        }
        return p == 0U || css[p - 1U] == '{' || css[p - 1U] == ';';
    }
}

/* Split a declaration value into up to 4 top-level whitespace-separated tokens
 * (respecting balanced parentheses and quotes). Extracts trailing !important. */
static int pcore_split_decl_tokens(const char *val, unsigned int vlen,
        pcore_sel_span *toks, int max_toks, int *out_important)
{
    unsigned int end = vlen;
    unsigned int i = 0;
    int count = 0;

    *out_important = 0;
    while (end > 0U && pcore_value_space(val[end - 1U])) { end--; }
    if (end >= 10U) {
        unsigned int imp = end - 9U;
        if (pcore_value_lower(val[imp]) == 'i' &&
                pcore_value_lower(val[imp + 1U]) == 'm' &&
                pcore_value_lower(val[imp + 2U]) == 'p' &&
                pcore_value_lower(val[imp + 3U]) == 'o' &&
                pcore_value_lower(val[imp + 4U]) == 'r' &&
                pcore_value_lower(val[imp + 5U]) == 't' &&
                pcore_value_lower(val[imp + 6U]) == 'a' &&
                pcore_value_lower(val[imp + 7U]) == 'n' &&
                pcore_value_lower(val[imp + 8U]) == 't') {
            unsigned int bang = imp;
            while (bang > 0U && pcore_value_space(val[bang - 1U])) { bang--; }
            if (bang > 0U && val[bang - 1U] == '!') {
                *out_important = 1;
                end = bang - 1U;
                while (end > 0U && pcore_value_space(val[end - 1U])) { end--; }
            }
        }
    }
    while (i < end) {
        unsigned int tstart;
        unsigned int pdepth = 0;
        int quote = 0;
        while (i < end && pcore_value_space(val[i])) { i++; }
        if (i >= end) { break; }
        tstart = i;
        while (i < end) {
            if (quote != 0) {
                if (val[i] == '\\' && i + 1U < end) { i += 2U; }
                else { if (val[i] == quote) { quote = 0; } i++; }
                continue;
            }
            if (val[i] == '\'' || val[i] == '"') {
                quote = val[i++];
                continue;
            }
            if (val[i] == '(') { pdepth++; i++; continue; }
            if (val[i] == ')' && pdepth > 0U) { pdepth--; i++; continue; }
            if (pdepth == 0U && pcore_value_space(val[i])) { break; }
            i++;
        }
        if (count >= max_toks) {
            return -1;
        }
        toks[count].start = tstart;
        toks[count].len = i - tstart;
        count++;
    }
    return count;
}

static int pcore_format_phys_decl(char *dst, unsigned int cap,
        unsigned int *pos, const char *prop, const char *val,
        unsigned int vlen, int important, int need_semi)
{
    unsigned int plen = (unsigned int) strlen(prop);
    unsigned int imp_len = important ? 10U : 0U;
    unsigned int extra = (need_semi ? 1U : 0U) + plen + 1U + vlen + imp_len;

    if (*pos + extra + 1U > cap) {
        return 0;
    }
    if (need_semi) {
        dst[(*pos)++] = ';';
    }
    memcpy(dst + *pos, prop, plen);
    *pos += plen;
    dst[(*pos)++] = ':';
    memcpy(dst + *pos, val, vlen);
    *pos += vlen;
    if (important) {
        memcpy(dst + *pos, "!important", 10U);
        *pos += 10U;
    }
    dst[*pos] = '\0';
    return 1;
}

/* Rewrite CSS Logical Properties Level 1 (LTR horizontal-tb) to physical
 * properties understood by libcss 3.11. Returns 1 on match. */
static int pcore_value_rewrite_logical(const char *css, unsigned int len,
        unsigned int pos, char *rep, unsigned int rep_cap,
        unsigned int *rep_len, unsigned int *out_close)
{
    typedef struct pcore_prop_rename {
        const char *from;
        unsigned int from_len;
        const char *to;
    } pcore_prop_rename;

    static const pcore_prop_rename k_renames[] = {
        { "inline-size", 11U, "width" },
        { "min-inline-size", 15U, "min-width" },
        { "max-inline-size", 15U, "max-width" },
        { "block-size", 10U, "height" },
        { "min-block-size", 14U, "min-height" },
        { "max-block-size", 14U, "max-height" },
        { "inset-inline-start", 18U, "left" },
        { "inset-inline-end", 16U, "right" },
        { "inset-block-start", 17U, "top" },
        { "inset-block-end", 15U, "bottom" },
        { "padding-inline-start", 20U, "padding-left" },
        { "padding-inline-end", 18U, "padding-right" },
        { "padding-block-start", 19U, "padding-top" },
        { "padding-block-end", 17U, "padding-bottom" },
        { "margin-inline-start", 19U, "margin-left" },
        { "margin-inline-end", 17U, "margin-right" },
        { "margin-block-start", 18U, "margin-top" },
        { "margin-block-end", 16U, "margin-bottom" },
        { "border-inline-start", 19U, "border-left" },
        { "border-inline-end", 17U, "border-right" },
        { "border-block-start", 18U, "border-top" },
        { "border-block-end", 16U, "border-bottom" },
        { "border-inline-start-width", 25U, "border-left-width" },
        { "border-inline-end-width", 23U, "border-right-width" },
        { "border-block-start-width", 24U, "border-top-width" },
        { "border-block-end-width", 22U, "border-bottom-width" },
        { "border-inline-start-style", 25U, "border-left-style" },
        { "border-inline-end-style", 23U, "border-right-style" },
        { "border-block-start-style", 24U, "border-top-style" },
        { "border-block-end-style", 22U, "border-bottom-style" },
        { "border-inline-start-color", 25U, "border-left-color" },
        { "border-inline-end-color", 23U, "border-right-color" },
        { "border-block-start-color", 24U, "border-top-color" },
        { "border-block-end-color", 22U, "border-bottom-color" }
    };
    unsigned int k;
    unsigned int p;
    const char *sh_p1 = NULL;
    const char *sh_p2 = NULL;
    int is_inset_4 = 0;
    int is_border_2 = 0;
    unsigned int prop_len = 0;

    /* 1. Single-property 1:1 renames (leave value in stream for calc/rgb!) */
    for (k = 0; k < sizeof(k_renames) / sizeof(k_renames[0]); k++) {
        if (pcore_value_ci_word(css, len, pos, k_renames[k].from,
                k_renames[k].from_len)) {
            p = pos + k_renames[k].from_len;
            while (p < len && pcore_value_space(css[p])) { p++; }
            if (p < len && css[p] == ':') {
                unsigned int tlen = (unsigned int) strlen(k_renames[k].to);
                if (tlen + 2U <= rep_cap) {
                    memcpy(rep, k_renames[k].to, tlen);
                    rep[tlen] = ':';
                    rep[tlen + 1U] = '\0';
                    *rep_len = tlen + 1U;
                    *out_close = p;
                    return 1;
                }
            }
            return 0;
        }
    }

    /* 2. Multi-property shorthands */
    if (pcore_value_ci_word(css, len, pos, "padding-inline", 14U)) {
        prop_len = 14U; sh_p1 = "padding-left"; sh_p2 = "padding-right";
    } else if (pcore_value_ci_word(css, len, pos, "padding-block", 13U)) {
        prop_len = 13U; sh_p1 = "padding-top"; sh_p2 = "padding-bottom";
    } else if (pcore_value_ci_word(css, len, pos, "margin-inline", 13U)) {
        prop_len = 13U; sh_p1 = "margin-left"; sh_p2 = "margin-right";
    } else if (pcore_value_ci_word(css, len, pos, "margin-block", 12U)) {
        prop_len = 12U; sh_p1 = "margin-top"; sh_p2 = "margin-bottom";
    } else if (pcore_value_ci_word(css, len, pos, "inset-inline", 12U)) {
        prop_len = 12U; sh_p1 = "left"; sh_p2 = "right";
    } else if (pcore_value_ci_word(css, len, pos, "inset-block", 11U)) {
        prop_len = 11U; sh_p1 = "top"; sh_p2 = "bottom";
    } else if (pcore_value_ci_word(css, len, pos, "inset", 5U)) {
        prop_len = 5U; is_inset_4 = 1;
    } else if (pcore_value_ci_word(css, len, pos, "border-inline", 13U)) {
        prop_len = 13U; sh_p1 = "border-left"; sh_p2 = "border-right";
        is_border_2 = 1;
    } else if (pcore_value_ci_word(css, len, pos, "border-block", 12U)) {
        prop_len = 12U; sh_p1 = "border-top"; sh_p2 = "border-bottom";
        is_border_2 = 1;
    } else {
        return 0;
    }

    p = pos + prop_len;
    while (p < len && pcore_value_space(css[p])) { p++; }
    if (p >= len || css[p] != ':') {
        return 0;
    }
    {
        unsigned int vstart = p + 1U;
        unsigned int vend = vstart;
        unsigned int pdepth = 0;
        int quote = 0;
        const char *val_ptr;
        unsigned int val_len;
        char *conv_val = NULL;
        unsigned int conv_len = 0;
        unsigned int out_pos = 0;
        int important = 0;
        int ok = 0;

        while (vend < len) {
            if (quote != 0) {
                if (css[vend] == '\\' && vend + 1U < len) { vend += 2U; }
                else { if (css[vend] == quote) { quote = 0; } vend++; }
                continue;
            }
            if (css[vend] == '\'' || css[vend] == '"') {
                quote = css[vend++];
                continue;
            }
            if (css[vend] == '(') { pdepth++; vend++; continue; }
            if (css[vend] == ')' && pdepth > 0U) { pdepth--; vend++; continue; }
            if (pdepth == 0U && (css[vend] == ';' || css[vend] == '}')) {
                break;
            }
            vend++;
        }
        if (vend <= vstart) {
            return 0;
        }
        val_ptr = css + vstart;
        val_len = vend - vstart;
        /* Convert calc/min/max/clamp/Color4/light-dark inside the value slice. */
        if (memchr(val_ptr, '(', val_len) != NULL) {
            conv_val = pcore_css_compat_values(val_ptr, val_len, &conv_len);
            if (conv_val != NULL) {
                val_ptr = conv_val;
                val_len = conv_len;
            }
        }
        if (is_border_2) {
            unsigned int a = 0;
            unsigned int b = val_len;
            while (a < b && pcore_value_space(val_ptr[a])) { a++; }
            while (b > a && pcore_value_space(val_ptr[b - 1U])) { b--; }
            if (b > a) {
                ok = pcore_format_phys_decl(rep, rep_cap, &out_pos, sh_p1,
                        val_ptr + a, b - a, 0, 0) &&
                     pcore_format_phys_decl(rep, rep_cap, &out_pos, sh_p2,
                        val_ptr + a, b - a, 0, 1);
            }
        } else if (is_inset_4) {
            pcore_sel_span t[4];
            int n = pcore_split_decl_tokens(val_ptr, val_len, t, 4, &important);
            if (n >= 1 && n <= 4) {
                pcore_sel_span top_t = t[0];
                pcore_sel_span right_t = (n >= 2) ? t[1] : t[0];
                pcore_sel_span bot_t = (n >= 3) ? t[2] : t[0];
                pcore_sel_span left_t = (n == 4) ? t[3] :
                        ((n >= 2) ? t[1] : t[0]);
                ok = pcore_format_phys_decl(rep, rep_cap, &out_pos, "top",
                        val_ptr + top_t.start, top_t.len, important, 0) &&
                     pcore_format_phys_decl(rep, rep_cap, &out_pos, "right",
                        val_ptr + right_t.start, right_t.len, important, 1) &&
                     pcore_format_phys_decl(rep, rep_cap, &out_pos, "bottom",
                        val_ptr + bot_t.start, bot_t.len, important, 1) &&
                     pcore_format_phys_decl(rep, rep_cap, &out_pos, "left",
                        val_ptr + left_t.start, left_t.len, important, 1);
            }
        } else {
            pcore_sel_span t[2];
            int n = pcore_split_decl_tokens(val_ptr, val_len, t, 2, &important);
            if (n == 1 || n == 2) {
                pcore_sel_span v1 = t[0];
                pcore_sel_span v2 = (n == 2) ? t[1] : t[0];
                ok = pcore_format_phys_decl(rep, rep_cap, &out_pos, sh_p1,
                        val_ptr + v1.start, v1.len, important, 0) &&
                     pcore_format_phys_decl(rep, rep_cap, &out_pos, sh_p2,
                        val_ptr + v2.start, v2.len, important, 1);
            }
        }
        free(conv_val);
        if (ok) {
            *rep_len = out_pos;
            *out_close = vend - 1U;
            return 1;
        }
    }
    return 0;
}

/* Map -webkit-line-clamp / line-clamp: N (1..10) to a bounded em max-height
 * + overflow:hidden so clamped headlines do not spill over card footers. */
static int pcore_value_rewrite_line_clamp(const char *css, unsigned int len,
        unsigned int pos, char *rep, unsigned int rep_cap,
        unsigned int *rep_len, unsigned int *out_close)
{
    unsigned int prop_len = 0;
    unsigned int p;
    unsigned int vstart;
    unsigned int vend;
    unsigned int lines = 0;
    int important = 0;
    pcore_sel_span tok[2];
    int ntok;
    int wrote;

    if (pcore_value_ci_word(css, len, pos, "-webkit-line-clamp", 18U)) {
        prop_len = 18U;
    } else if (pcore_value_ci_word(css, len, pos, "line-clamp", 10U)) {
        prop_len = 10U;
    } else {
        return 0;
    }
    p = pos + prop_len;
    while (p < len && pcore_value_space(css[p])) { p++; }
    if (p >= len || css[p] != ':') {
        return 0;
    }
    vstart = p + 1U;
    vend = vstart;
    while (vend < len && css[vend] != ';' && css[vend] != '}') {
        vend++;
    }
    if (vend <= vstart) {
        return 0;
    }
    ntok = pcore_split_decl_tokens(css + vstart, vend - vstart, tok, 2,
            &important);
    if (ntok != 1 || tok[0].len == 0U || tok[0].len > 2U) {
        return 0;
    }
    for (p = 0; p < tok[0].len; p++) {
        char c = css[vstart + tok[0].start + p];
        if (c < '0' || c > '9') {
            return 0;
        }
        lines = lines * 10U + (unsigned int) (c - '0');
    }
    if (lines < 1U || lines > 10U) {
        return 0;
    }
    wrote = _snprintf(rep, rep_cap - 1U,
            important ? "max-height:%.2fem!important;overflow:hidden!important"
                      : "max-height:%.2fem;overflow:hidden",
            (double) lines * 1.35);
    rep[rep_cap - 1U] = '\0';
    if (wrote <= 0 || (unsigned int) wrote >= rep_cap) {
        return 0;
    }
    *rep_len = (unsigned int) wrote;
    *out_close = vend - 1U;
    return 1;
}

/* Parse a single translate component (<number>[%|px|rem|em] or 0) into a
 * 1-char unit tag ('p','l','r','e') and centi-units (fits LibCSS 22.10 fixed). */
static int pcore_parse_translate_arg(const char *s, unsigned int len,
        char *out_unit, long *out_centi)
{
    unsigned int p = 0;
    double v = 0.0;
    long m;

    if (len == 0U) {
        return 0;
    }
    if (!pcore_value_signed_number(s, len, &p, &v)) {
        return 0;
    }
    if (p == len) {
        if (v != 0.0) {
            return 0;
        }
        *out_unit = 'l';
        *out_centi = 0L;
        return 1;
    }
    if (len - p == 1U && s[p] == '%') {
        *out_unit = 'p';
    } else if (len - p == 2U && s[p] == 'p' && s[p + 1U] == 'x') {
        *out_unit = 'l';
    } else if (len - p == 3U && s[p] == 'r' && s[p + 1U] == 'e' &&
            s[p + 2U] == 'm') {
        *out_unit = 'r';
    } else if (len - p == 2U && s[p] == 'e' && s[p + 1U] == 'm') {
        *out_unit = 'e';
    } else {
        return 0;
    }
    if (v > 10000.0) { v = 10000.0; }
    if (v < -10000.0) { v = -10000.0; }
    m = (long) (v >= 0.0 ? (v * 100.0 + 0.5) : (v * 100.0 - 0.5));
    *out_centi = m;
    return 1;
}

/* Map exact off-screen hide transforms (closed mobile navigation drawers such
 * as transform:translateX(100%)/translateX(-100%)/scale(0)) to
 * visibility:hidden, drawer-open translateX(0)/translateY(0) back to
 * visibility:visible, and static translate/translateX/translateY/translate3d
 * offsets to counter-increment:__ptx<u1> <m1> __pty<u2> <m2>.
 * Never called inside @keyframes. */
static int pcore_value_rewrite_transform(const char *css, unsigned int len,
        unsigned int pos, char *rep, unsigned int rep_cap,
        unsigned int *rep_len, unsigned int *out_close)
{
    unsigned int prop_len = 0;
    unsigned int p;
    unsigned int vstart;
    unsigned int vend;
    unsigned int pdepth = 0;
    int quote = 0;
    pcore_sel_span tok[2];
    int ntok;
    int important = 0;
    char norm[96];
    unsigned int nlen = 0;
    const char *vis = NULL;
    int wrote;

    if (pcore_value_ci_word(css, len, pos, "transform", 9U)) {
        prop_len = 9U;
    } else if (pcore_value_ci_word(css, len, pos, "-webkit-transform", 17U)) {
        prop_len = 17U;
    } else {
        return 0;
    }
    p = pos + prop_len;
    while (p < len && pcore_value_space(css[p])) { p++; }
    if (p >= len || css[p] != ':') {
        return 0;
    }
    vstart = p + 1U;
    vend = vstart;
    while (vend < len) {
        if (quote != 0) {
            if (css[vend] == '\\' && vend + 1U < len) { vend += 2U; }
            else { if (css[vend] == quote) { quote = 0; } vend++; }
            continue;
        }
        if (css[vend] == '\'' || css[vend] == '"') {
            quote = css[vend++];
            continue;
        }
        if (css[vend] == '(') { pdepth++; vend++; continue; }
        if (css[vend] == ')' && pdepth > 0U) { pdepth--; vend++; continue; }
        if (pdepth == 0U && (css[vend] == ';' || css[vend] == '}')) {
            break;
        }
        vend++;
    }
    if (vend <= vstart) {
        return 0;
    }
    ntok = pcore_split_decl_tokens(css + vstart, vend - vstart, tok, 2,
            &important);
    if (ntok != 1 || tok[0].len == 0U || tok[0].len >= sizeof(norm)) {
        return 0;
    }
    for (p = 0; p < tok[0].len && nlen + 1U < sizeof(norm); p++) {
        char c = css[vstart + tok[0].start + p];
        if (!pcore_value_space(c)) {
            norm[nlen++] = pcore_value_lower(c);
        }
    }
    norm[nlen] = '\0';
    if (strcmp(norm, "translatex(100%)") == 0 ||
            strcmp(norm, "translatex(-100%)") == 0 ||
            strcmp(norm, "translatey(-100%)") == 0 ||
            strcmp(norm, "translate3d(100%,0,0)") == 0 ||
            strcmp(norm, "translate3d(-100%,0,0)") == 0 ||
            strcmp(norm, "translate3d(100%,0px,0px)") == 0 ||
            strcmp(norm, "translate3d(-100%,0px,0px)") == 0 ||
            strcmp(norm, "translate3d(0,-100%,0)") == 0 ||
            strcmp(norm, "translate3d(0px,-100%,0px)") == 0 ||
            strcmp(norm, "scale(0)") == 0 ||
            strcmp(norm, "scalex(0)") == 0 ||
            strcmp(norm, "scaley(0)") == 0) {
        vis = "hidden";
    } else if (strcmp(norm, "translatex(0)") == 0 ||
            strcmp(norm, "translatex(0px)") == 0 ||
            strcmp(norm, "translatex(0%)") == 0 ||
            strcmp(norm, "translatey(0)") == 0 ||
            strcmp(norm, "translatey(0px)") == 0 ||
            strcmp(norm, "translatey(0%)") == 0) {
        vis = "visible";
    } else if (strcmp(norm, "none") == 0) {
        wrote = _snprintf(rep, rep_cap - 1U,
                important ? "counter-increment:none!important"
                          : "counter-increment:none");
        rep[rep_cap - 1U] = '\0';
        if (wrote <= 0 || (unsigned int) wrote >= rep_cap) {
            return 0;
        }
        *rep_len = (unsigned int) wrote;
        *out_close = vend - 1U;
        return 1;
    } else if (nlen > 10U && norm[nlen - 1U] == ')') {
        const char *args = NULL;
        unsigned int alen = 0;
        int kind = 0; /* 1=translate, 2=translatex, 3=translatey, 4=translate3d */
        char ux = 'l';
        char uy = 'l';
        long mx = 0L;
        long my = 0L;

        if (nlen > 12U && memcmp(norm, "translate3d(", 12) == 0) {
            kind = 4; args = norm + 12; alen = nlen - 13U;
        } else if (nlen > 11U && memcmp(norm, "translatex(", 11) == 0) {
            kind = 2; args = norm + 11; alen = nlen - 12U;
        } else if (nlen > 11U && memcmp(norm, "translatey(", 11) == 0) {
            kind = 3; args = norm + 11; alen = nlen - 12U;
        } else if (nlen > 10U && memcmp(norm, "translate(", 10) == 0) {
            kind = 1; args = norm + 10; alen = nlen - 11U;
        }
        if (kind != 0 && alen > 0U) {
            const char *c1 = (const char *) memchr(args, ',', alen);
            int ok = 0;
            if (kind == 2 && c1 == NULL) {
                ok = pcore_parse_translate_arg(args, alen, &ux, &mx);
            } else if (kind == 3 && c1 == NULL) {
                ok = pcore_parse_translate_arg(args, alen, &uy, &my);
            } else if (kind == 1) {
                if (c1 == NULL) {
                    ok = pcore_parse_translate_arg(args, alen, &ux, &mx);
                } else {
                    unsigned int l1 = (unsigned int) (c1 - args);
                    unsigned int rlen = alen - l1 - 1U;
                    if (memchr(c1 + 1, ',', rlen) == NULL) {
                        ok = pcore_parse_translate_arg(args, l1, &ux, &mx) &&
                             pcore_parse_translate_arg(c1 + 1, rlen, &uy, &my);
                    }
                }
            } else if (kind == 4 && c1 != NULL) {
                unsigned int l1 = (unsigned int) (c1 - args);
                unsigned int rlen = alen - l1 - 1U;
                const char *c2 = (const char *) memchr(c1 + 1, ',', rlen);
                if (c2 != NULL) {
                    unsigned int l2 = (unsigned int) (c2 - (c1 + 1));
                    ok = pcore_parse_translate_arg(args, l1, &ux, &mx) &&
                         pcore_parse_translate_arg(c1 + 1, l2, &uy, &my);
                }
            }
            if (ok) {
                if (mx == 0L && my == 0L) {
                    wrote = _snprintf(rep, rep_cap - 1U,
                            important ? "counter-increment:none!important"
                                      : "counter-increment:none");
                } else if (mx != 0L && my != 0L) {
                    wrote = _snprintf(rep, rep_cap - 1U,
                            important ? "counter-increment:__ptx%c %ld __pty%c %ld!important"
                                      : "counter-increment:__ptx%c %ld __pty%c %ld",
                            ux, mx, uy, my);
                } else if (mx != 0L) {
                    wrote = _snprintf(rep, rep_cap - 1U,
                            important ? "counter-increment:__ptx%c %ld!important"
                                      : "counter-increment:__ptx%c %ld",
                            ux, mx);
                } else {
                    wrote = _snprintf(rep, rep_cap - 1U,
                            important ? "counter-increment:__pty%c %ld!important"
                                      : "counter-increment:__pty%c %ld",
                            uy, my);
                }
                rep[rep_cap - 1U] = '\0';
                if (wrote > 0 && (unsigned int) wrote < rep_cap) {
                    *rep_len = (unsigned int) wrote;
                    *out_close = vend - 1U;
                    return 1;
                }
            }
        }
        return 0;
    } else {
        return 0;
    }
    if (strcmp(vis, "visible") == 0) {
        wrote = _snprintf(rep, rep_cap - 1U,
                important ? "visibility:visible!important;counter-increment:none!important"
                          : "visibility:visible;counter-increment:none");
    } else {
        wrote = _snprintf(rep, rep_cap - 1U,
                important ? "visibility:%s!important" : "visibility:%s", vis);
    }
    rep[rep_cap - 1U] = '\0';
    if (wrote <= 0 || (unsigned int) wrote >= rep_cap) {
        return 0;
    }
    *rep_len = (unsigned int) wrote;
    *out_close = vend - 1U;
    return 1;
}

static int pcore_value_hex_digit(char c)
{
    if (c >= '0' && c <= '9') { return c - '0'; }
    if (c >= 'a' && c <= 'f') { return 10 + (c - 'a'); }
    if (c >= 'A' && c <= 'F') { return 10 + (c - 'A'); }
    return -1;
}

static int pcore_value_in_decl_val(const char *css, unsigned int len,
        unsigned int pos)
{
    unsigned int p = pos;
    int quote = 0;

    while (p < len) {
        char c = css[p];
        if (quote != 0) {
            if (c == '\\' && p + 1U < len) { p += 2U; continue; }
            if (c == quote) { quote = 0; }
            p++;
            continue;
        }
        if (c == '\'' || c == '"') { quote = c; p++; continue; }
        if (c == ';' || c == '}') { return 1; }
        if (c == '{') { return 0; }
        p++;
    }
    return 1;
}

static int pcore_value_parse_rgba_atom(const char *s, unsigned int start,
        unsigned int end, double *out_r, double *out_g, double *out_b,
        double *out_a)
{
    unsigned int p = start;

    while (p < end && pcore_value_space(s[p])) { p++; }
    while (end > p && pcore_value_space(s[end - 1U])) { end--; }
    if (p >= end) {
        return 0;
    }
    if (end - p == 11U && pcore_value_ci_word(s, end, p, "transparent", 11U)) {
        *out_r = 0.0; *out_g = 0.0; *out_b = 0.0; *out_a = 0.0;
        return 1;
    }
    if (end - p == 5U && pcore_value_ci_word(s, end, p, "white", 5U)) {
        *out_r = 255.0; *out_g = 255.0; *out_b = 255.0; *out_a = 1.0;
        return 1;
    }
    if (end - p == 5U && pcore_value_ci_word(s, end, p, "black", 5U)) {
        *out_r = 0.0; *out_g = 0.0; *out_b = 0.0; *out_a = 1.0;
        return 1;
    }
    if (s[p] == '#') {
        unsigned int hlen = end - (p + 1U);
        int h[8];
        unsigned int k;
        if (hlen != 3U && hlen != 4U && hlen != 6U && hlen != 8U) {
            return 0;
        }
        for (k = 0; k < hlen; k++) {
            h[k] = pcore_value_hex_digit(s[p + 1U + k]);
            if (h[k] < 0) { return 0; }
        }
        if (hlen == 3U || hlen == 4U) {
            *out_r = (double) (h[0] * 17);
            *out_g = (double) (h[1] * 17);
            *out_b = (double) (h[2] * 17);
            *out_a = (hlen == 4U) ? ((double) (h[3] * 17) / 255.0) : 1.0;
            return 1;
        }
        *out_r = (double) ((h[0] << 4) | h[1]);
        *out_g = (double) ((h[2] << 4) | h[3]);
        *out_b = (double) ((h[4] << 4) | h[5]);
        *out_a = (hlen == 8U) ? ((double) ((h[6] << 4) | h[7]) / 255.0) : 1.0;
        return 1;
    }
    if ((pcore_value_ci_word(s, end, p, "rgb", 3U) ||
            pcore_value_ci_word(s, end, p, "rgba", 4U))) {
        unsigned int open = p + (pcore_value_ci_word(s, end, p, "rgba", 4U) ?
                4U : 3U);
        double r, g, b, a = 1.0;
        if (open >= end || s[open] != '(' || s[end - 1U] != ')') {
            return 0;
        }
        p = open + 1U;
        pcore_value_skip(s, end - 1U, &p);
        if (!pcore_value_number(s, end - 1U, &p, &r)) { return 0; }
        pcore_value_skip(s, end - 1U, &p);
        if (p < end - 1U && s[p] == ',') { p++; }
        pcore_value_skip(s, end - 1U, &p);
        if (!pcore_value_number(s, end - 1U, &p, &g)) { return 0; }
        pcore_value_skip(s, end - 1U, &p);
        if (p < end - 1U && s[p] == ',') { p++; }
        pcore_value_skip(s, end - 1U, &p);
        if (!pcore_value_number(s, end - 1U, &p, &b)) { return 0; }
        pcore_value_skip(s, end - 1U, &p);
        if (p < end - 1U && (s[p] == ',' || s[p] == '/')) {
            p++;
            pcore_value_skip(s, end - 1U, &p);
            if (!pcore_value_number(s, end - 1U, &p, &a)) { return 0; }
            if (p < end - 1U && s[p] == '%') { a /= 100.0; p++; }
        }
        *out_r = pcore_value_clamp(r, 0.0, 255.0);
        *out_g = pcore_value_clamp(g, 0.0, 255.0);
        *out_b = pcore_value_clamp(b, 0.0, 255.0);
        *out_a = pcore_value_clamp(a, 0.0, 1.0);
        return 1;
    }
    return 0;
}

static int pcore_value_parse_mix_stop(const char *s, unsigned int start,
        unsigned int end, double *out_r, double *out_g, double *out_b,
        double *out_a, int *out_has_pct, double *out_pct)
{
    unsigned int p = start;
    unsigned int c_start;
    unsigned int c_end;
    int depth = 0;

    *out_has_pct = 0;
    *out_pct = 0.0;
    while (p < end && pcore_value_space(s[p])) { p++; }
    while (end > p && pcore_value_space(s[end - 1U])) { end--; }
    if (p >= end) { return 0; }

    if ((s[p] >= '0' && s[p] <= '9') || s[p] == '.') {
        unsigned int np = p;
        double pv = 0.0;
        if (pcore_value_number(s, end, &np, &pv) && np < end && s[np] == '%') {
            np++;
            while (np < end && pcore_value_space(s[np])) { np++; }
            if (pcore_value_parse_rgba_atom(s, np, end, out_r, out_g, out_b,
                    out_a)) {
                *out_has_pct = 1;
                *out_pct = pcore_value_clamp(pv, 0.0, 100.0);
                return 1;
            }
        }
    }

    c_start = p;
    c_end = p;
    while (c_end < end) {
        if (s[c_end] == '(') { depth++; }
        else if (s[c_end] == ')' && depth > 0) { depth--; }
        else if (depth == 0 && pcore_value_space(s[c_end])) { break; }
        c_end++;
    }
    if (!pcore_value_parse_rgba_atom(s, c_start, c_end, out_r, out_g, out_b,
            out_a)) {
        return 0;
    }
    p = c_end;
    while (p < end && pcore_value_space(s[p])) { p++; }
    if (p < end) {
        double pv = 0.0;
        if (!pcore_value_number(s, end, &p, &pv) || p >= end || s[p] != '%') {
            return 0;
        }
        p++;
        while (p < end && pcore_value_space(s[p])) { p++; }
        if (p != end) { return 0; }
        *out_has_pct = 1;
        *out_pct = pcore_value_clamp(pv, 0.0, 100.0);
    }
    return 1;
}

static int pcore_value_color_mix(const char *css, unsigned int start,
        unsigned int end, char *out, unsigned int out_cap,
        unsigned int *out_len)
{
    unsigned int commas[2];
    unsigned int ncommas = 0;
    unsigned int p = start;
    int depth = 0;
    double r1, g1, b1, a1, r2, g2, b2, a2;
    int has_p1 = 0, has_p2 = 0;
    double p1 = 50.0, p2 = 50.0;
    double sum, w1, w2, am, a_pre, a_out, r_out, g_out, b_out;
    int n;

    while (p < end) {
        if (css[p] == '(') { depth++; }
        else if (css[p] == ')' && depth > 0) { depth--; }
        else if (depth == 0 && css[p] == ',') {
            if (ncommas >= 2U) { return 0; }
            commas[ncommas++] = p;
        }
        p++;
    }
    if (ncommas != 2U) {
        return 0;
    }
    if (!pcore_value_parse_mix_stop(css, commas[0] + 1U, commas[1],
            &r1, &g1, &b1, &a1, &has_p1, &p1) ||
            !pcore_value_parse_mix_stop(css, commas[1] + 1U, end,
            &r2, &g2, &b2, &a2, &has_p2, &p2)) {
        return 0;
    }
    if (!has_p1 && !has_p2) {
        p1 = 50.0; p2 = 50.0;
    } else if (has_p1 && !has_p2) {
        p2 = 100.0 - p1;
    } else if (!has_p1 && has_p2) {
        p1 = 100.0 - p2;
    }
    sum = p1 + p2;
    if (sum <= 0.0001) {
        return 0;
    }
    am = (sum < 100.0) ? (sum / 100.0) : 1.0;
    w1 = p1 / sum;
    w2 = p2 / sum;
    a_pre = a1 * w1 + a2 * w2;
    a_out = pcore_value_clamp(a_pre * am, 0.0, 1.0);
    if (a_pre <= 0.0001 || a_out <= 0.0001) {
        if (out_cap < 12U) { return 0; }
        memcpy(out, "transparent", 12U);
        *out_len = 11U;
        return 1;
    }
    r_out = pcore_value_clamp((r1 * a1 * w1 + r2 * a2 * w2) / a_pre, 0.0, 255.0);
    g_out = pcore_value_clamp((g1 * a1 * w1 + g2 * a2 * w2) / a_pre, 0.0, 255.0);
    b_out = pcore_value_clamp((b1 * a1 * w1 + b2 * a2 * w2) / a_pre, 0.0, 255.0);
    if (a_out >= 0.996) {
        n = _snprintf(out, out_cap - 1U, "rgb(%d,%d,%d)",
                (int) (r_out + 0.5), (int) (g_out + 0.5), (int) (b_out + 0.5));
    } else {
        n = _snprintf(out, out_cap - 1U, "rgba(%d,%d,%d,%.3f)",
                (int) (r_out + 0.5), (int) (g_out + 0.5), (int) (b_out + 0.5),
                a_out);
    }
    if (n <= 0 || (unsigned int) n >= out_cap) {
        return 0;
    }
    out[n] = '\0';
    *out_len = (unsigned int) n;
    return 1;
}

static int pcore_value_rewrite_hex_alpha(const char *css, unsigned int len,
        unsigned int pos, char *out, unsigned int out_cap,
        unsigned int *out_len, unsigned int *out_close)
{
    unsigned int hlen = 0;
    int h[8];
    int r, g, b, a;
    int n;

    if (pos >= len || css[pos] != '#') {
        return 0;
    }
    if (pos > 0U && (pcore_value_is_ident_char(css[pos - 1U]) ||
            css[pos - 1U] == '/' || css[pos - 1U] == '=')) {
        return 0;
    }
    while (pos + 1U + hlen < len && hlen < 9U) {
        int d = pcore_value_hex_digit(css[pos + 1U + hlen]);
        if (d < 0) { break; }
        if (hlen < 8U) { h[hlen] = d; }
        hlen++;
    }
    if (hlen != 4U && hlen != 8U) {
        return 0;
    }
    if (pos + 1U + hlen < len &&
            pcore_value_is_ident_char(css[pos + 1U + hlen])) {
        return 0;
    }
    if (!pcore_value_in_decl_val(css, len, pos + 1U + hlen)) {
        return 0;
    }
    if (hlen == 4U) {
        r = h[0] * 17; g = h[1] * 17; b = h[2] * 17; a = h[3] * 17;
    } else {
        r = (h[0] << 4) | h[1];
        g = (h[2] << 4) | h[3];
        b = (h[4] << 4) | h[5];
        a = (h[6] << 4) | h[7];
    }
    if (a == 0) {
        if (out_cap < 12U) { return 0; }
        memcpy(out, "transparent", 12U);
        *out_len = 11U;
    } else if (a == 255) {
        n = _snprintf(out, out_cap - 1U, "rgb(%d,%d,%d)", r, g, b);
        if (n <= 0 || (unsigned int) n >= out_cap) { return 0; }
        out[n] = '\0';
        *out_len = (unsigned int) n;
    } else {
        n = _snprintf(out, out_cap - 1U, "rgba(%d,%d,%d,%.3f)",
                r, g, b, (double) a / 255.0);
        if (n <= 0 || (unsigned int) n >= out_cap) { return 0; }
        out[n] = '\0';
        *out_len = (unsigned int) n;
    }
    *out_close = pos + hlen;
    return 1;
}

static int pcore_value_rewrite_clip_path(const char *css, unsigned int len,
        unsigned int pos, char *out, unsigned int out_cap,
        unsigned int *out_len, unsigned int *out_close)
{
    unsigned int p;
    unsigned int vend;
    static const char k_hide[] = "visibility:hidden;opacity:0";

    if (pcore_value_ci_word(css, len, pos, "clip-path", 9U)) {
        p = pos + 9U;
        while (p < len && pcore_value_space(css[p])) { p++; }
        if (p >= len || css[p] != ':') {
            return 0;
        }
        p++;
        vend = p;
        while (vend < len && css[vend] != ';' && css[vend] != '}') {
            vend++;
        }
        if (!pcore_str_ci_contains(css, p, vend, "inset(50%)") &&
                !pcore_str_ci_contains(css, p, vend, "inset(100%)")) {
            return 0;
        }
    } else if (pcore_value_ci_word(css, len, pos, "clip", 4U)) {
        unsigned int open;
        unsigned int close;
        unsigned int q;
        int zeros = 0;
        int ok_rect = 1;

        p = pos + 4U;
        while (p < len && pcore_value_space(css[p])) { p++; }
        if (p >= len || css[p] != ':') {
            return 0;
        }
        p++;
        vend = p;
        while (vend < len && css[vend] != ';' && css[vend] != '}') {
            vend++;
        }
        while (p < vend && pcore_value_space(css[p])) { p++; }
        if (!pcore_value_function(css, vend, p, "rect", 4U, &open) ||
                !pcore_value_function_close(css, vend, open, &close)) {
            return 0;
        }
        q = open + 1U;
        while (q < close) {
            double v = 0.0;
            while (q < close && (pcore_value_space(css[q]) || css[q] == ',')) {
                q++;
            }
            if (q >= close) { break; }
            if (!pcore_value_number(css, close, &q, &v) || v > 1.0) {
                ok_rect = 0;
                break;
            }
            if (q + 2U <= close && (css[q] == 'p' || css[q] == 'P') &&
                    (css[q + 1U] == 'x' || css[q + 1U] == 'X')) {
                q += 2U;
            }
            zeros++;
        }
        if (!ok_rect || zeros != 4) {
            return 0;
        }
    } else if (pcore_value_ci_word(css, len, pos, "filter", 6U)) {
        unsigned int q;
        int heavy_blur = 0;

        p = pos + 6U;
        while (p < len && pcore_value_space(css[p])) { p++; }
        if (p >= len || css[p] != ':') {
            return 0;
        }
        p++;
        vend = p;
        while (vend < len && css[vend] != ';' && css[vend] != '}') {
            vend++;
        }
        for (q = p; q + 5U < vend; q++) {
            unsigned int open;
            unsigned int close;
            if (pcore_value_function(css, vend, q, "blur", 4U, &open) &&
                    pcore_value_function_close(css, vend, open, &close)) {
                unsigned int np = open + 1U;
                double bv = 0.0;
                pcore_value_skip(css, close, &np);
                if (pcore_value_number(css, close, &np, &bv)) {
                    if (np + 3U <= close &&
                            (css[np] == 'r' || css[np] == 'R') &&
                            (css[np + 1U] == 'e' || css[np + 1U] == 'E') &&
                            (css[np + 2U] == 'm' || css[np + 2U] == 'M')) {
                        bv *= 16.0;
                    }
                    if (bv >= 24.0) {
                        heavy_blur = 1;
                        break;
                    }
                }
            }
        }
        if (!heavy_blur) {
            return 0;
        }
    } else {
        return 0;
    }
    if (sizeof(k_hide) > out_cap) {
        return 0;
    }
    memcpy(out, k_hide, sizeof(k_hide));
    *out_len = (unsigned int) (sizeof(k_hide) - 1U);
    *out_close = vend - 1U;
    return 1;
}

static int pcore_grid_append_str(char *out, unsigned int out_cap,
        unsigned int *pos, const char *s)
{
    unsigned int n = (unsigned int) strlen(s);
    if (*pos + n >= out_cap) {
        return 0;
    }
    memcpy(out + *pos, s, n);
    *pos += n;
    out[*pos] = '\0';
    return 1;
}

/* Parse a single grid track size atom (optional calc(), length, %, fr, auto,
 * min-content, max-content). Emits `<prefix>_<unit> <int_val_x100>` into out. */
static int pcore_grid_emit_atom(const char *css, unsigned int end,
        unsigned int *p_io, const char *prefix,
        char *out, unsigned int out_cap, unsigned int *opos)
{
    unsigned int p = *p_io;
    unsigned int open;
    unsigned int close;
    char calc_buf[64];
    unsigned int calc_len = 0;
    const char *src = css;
    unsigned int s_pos;
    unsigned int s_end;
    double val = 0.0;
    long scaled;
    char tok[64];
    const char *unit_tag = NULL;

    pcore_value_skip(css, end, &p);
    if (p >= end) {
        return 0;
    }
    /* Skip optional [line-name] brackets before track sizes. */
    while (p < end && css[p] == '[') {
        p++;
        while (p < end && css[p] != ']') { p++; }
        if (p < end && css[p] == ']') { p++; }
        pcore_value_skip(css, end, &p);
    }
    if (p >= end) {
        return 0;
    }
    if (pcore_value_ci_word(css, end, p, "auto", 4U)) {
        *p_io = p + 4U;
        _snprintf(tok, sizeof(tok) - 1, " %sauto 1", prefix);
        tok[sizeof(tok) - 1] = '\0';
        return pcore_grid_append_str(out, out_cap, opos, tok);
    }
    if (pcore_value_ci_word(css, end, p, "min-content", 11U)) {
        *p_io = p + 11U;
        _snprintf(tok, sizeof(tok) - 1, " %sauto 1", prefix);
        tok[sizeof(tok) - 1] = '\0';
        return pcore_grid_append_str(out, out_cap, opos, tok);
    }
    if (pcore_value_ci_word(css, end, p, "max-content", 11U)) {
        *p_io = p + 11U;
        _snprintf(tok, sizeof(tok) - 1, " %sauto 1", prefix);
        tok[sizeof(tok) - 1] = '\0';
        return pcore_grid_append_str(out, out_cap, opos, tok);
    }
    if (pcore_value_function(css, end, p, "calc", 4U, &open) &&
            pcore_value_function_close(css, end, open, &close)) {
        if (!pcore_value_calc(css, open + 1U, close, calc_buf,
                sizeof(calc_buf), &calc_len) || calc_len == 0U) {
            return 0;
        }
        src = calc_buf;
        s_pos = 0U;
        s_end = calc_len;
        *p_io = close + 1U;
    } else {
        s_pos = p;
        s_end = end;
    }
    if (!pcore_value_number(src, s_end, &s_pos, &val)) {
        return 0;
    }
    if (val < 0.0) {
        val = 0.0;
    }
    if (val > 20000.0) {
        val = 20000.0;
    }
    scaled = (long) (val * 100.0 + 0.5);
    if (s_pos + 2U <= s_end &&
            pcore_value_lower(src[s_pos]) == 'f' &&
            pcore_value_lower(src[s_pos + 1U]) == 'r' &&
            (s_pos + 2U == s_end || !pcore_value_name_char(src[s_pos + 2U]))) {
        unit_tag = "fr";
        s_pos += 2U;
    } else if (s_pos + 3U <= s_end &&
            pcore_value_lower(src[s_pos]) == 'r' &&
            pcore_value_lower(src[s_pos + 1U]) == 'e' &&
            pcore_value_lower(src[s_pos + 2U]) == 'm' &&
            (s_pos + 3U == s_end || !pcore_value_name_char(src[s_pos + 3U]))) {
        unit_tag = "rem";
        s_pos += 3U;
    } else if (s_pos + 2U <= s_end &&
            pcore_value_lower(src[s_pos]) == 'p' &&
            pcore_value_lower(src[s_pos + 1U]) == 'x' &&
            (s_pos + 2U == s_end || !pcore_value_name_char(src[s_pos + 2U]))) {
        unit_tag = "px";
        s_pos += 2U;
    } else if (s_pos + 2U <= s_end &&
            pcore_value_lower(src[s_pos]) == 'e' &&
            pcore_value_lower(src[s_pos + 1U]) == 'm' &&
            (s_pos + 2U == s_end || !pcore_value_name_char(src[s_pos + 2U]))) {
        unit_tag = "em";
        s_pos += 2U;
    } else if (s_pos + 2U <= s_end &&
            pcore_value_lower(src[s_pos]) == 'v' &&
            pcore_value_lower(src[s_pos + 1U]) == 'w' &&
            (s_pos + 2U == s_end || !pcore_value_name_char(src[s_pos + 2U]))) {
        unit_tag = "vw";
        s_pos += 2U;
    } else if (s_pos < s_end && src[s_pos] == '%') {
        unit_tag = "pct";
        s_pos += 1U;
    } else if (scaled == 0L && (s_pos == s_end ||
            !pcore_value_name_char(src[s_pos]))) {
        unit_tag = "px";
    } else {
        return 0;
    }
    if (src == css) {
        *p_io = s_pos;
    }
    _snprintf(tok, sizeof(tok) - 1, " %s%s %ld", prefix, unit_tag, scaled);
    tok[sizeof(tok) - 1] = '\0';
    return pcore_grid_append_str(out, out_cap, opos, tok);
}

/* Parse a single grid track item: minmax(min, max) or bare track atom. */
static int pcore_grid_emit_track(const char *css, unsigned int end,
        unsigned int *p_io, char *out, unsigned int out_cap,
        unsigned int *opos)
{
    unsigned int p = *p_io;
    unsigned int open;
    unsigned int close;

    pcore_value_skip(css, end, &p);
    while (p < end && css[p] == '[') {
        p++;
        while (p < end && css[p] != ']') { p++; }
        if (p < end && css[p] == ']') { p++; }
        pcore_value_skip(css, end, &p);
    }
    if (p >= end) {
        return 0;
    }
    if (pcore_value_function(css, end, p, "minmax", 6U, &open) &&
            pcore_value_function_close(css, end, open, &close)) {
        unsigned int comma = open + 1U;
        unsigned int depth = 0U;
        unsigned int q;

        while (comma < close) {
            if (css[comma] == '(') { depth++; }
            else if (css[comma] == ')' && depth > 0U) { depth--; }
            else if (css[comma] == ',' && depth == 0U) { break; }
            comma++;
        }
        if (comma >= close) {
            return 0;
        }
        q = open + 1U;
        if (!pcore_grid_emit_atom(css, comma, &q, "__pg_m", out, out_cap,
                opos)) {
            return 0;
        }
        q = comma + 1U;
        if (!pcore_grid_emit_atom(css, close, &q, "__pg_", out, out_cap,
                opos)) {
            return 0;
        }
        *p_io = close + 1U;
        return 1;
    }
    if (!pcore_grid_emit_atom(css, end, &p, "__pg_", out, out_cap, opos)) {
        return 0;
    }
    *p_io = p;
    return 1;
}

static int pcore_grid_parse_signed_int(const char *css, unsigned int end,
        unsigned int *p_io, int *out_val)
{
    unsigned int p = *p_io;
    int sign = 1;
    int v = 0;
    int digits = 0;

    pcore_value_skip(css, end, &p);
    if (p < end && (css[p] == '-' || css[p] == '+')) {
        if (css[p] == '-') { sign = -1; }
        p++;
    }
    while (p < end && css[p] >= '0' && css[p] <= '9') {
        if (v < 1000) {
            v = v * 10 + (css[p] - '0');
        }
        digits++;
        p++;
    }
    if (digits == 0) {
        return 0;
    }
    if (p < end && pcore_value_name_char(css[p])) {
        return 0;
    }
    *out_val = sign * v;
    *p_io = p;
    return 1;
}

static int pcore_grid_encode_line8(int line)
{
    if (line == 0) {
        return 0;
    }
    if (line > 0) {
        return line <= 127 ? line : 127;
    }
    return (-line <= 127) ? (127 - line) : 254;
}

/* Parse grid-column / grid-row placement syntax:
 *   auto | <N> | span <N> | <start> / <end> | <start> / span <N> */
static int pcore_grid_parse_placement(const char *css, unsigned int start,
        unsigned int end, int *out_is_auto, int *out_start, int *out_end,
        int *out_is_span)
{
    unsigned int p = start;
    unsigned int slash = end;
    unsigned int q;

    *out_is_auto = 0;
    *out_start = 0;
    *out_end = 0;
    *out_is_span = 0;

    pcore_value_skip(css, end, &p);
    if (p >= end) {
        return 0;
    }
    if (pcore_value_ci_word(css, end, p, "auto", 4U)) {
        unsigned int rest = p + 4U;
        pcore_value_skip(css, end, &rest);
        if (rest == end) {
            *out_is_auto = 1;
            return 1;
        }
    }
    for (q = p; q < end; q++) {
        if (css[q] == '/') {
            slash = q;
            break;
        }
    }
    if (pcore_value_ci_word(css, slash, p, "span", 4U)) {
        int n = 0;
        p += 4U;
        if (!pcore_grid_parse_signed_int(css, slash, &p, &n) || n <= 0) {
            return 0;
        }
        *out_start = 0;
        *out_end = n;
        *out_is_span = 1;
        return 1;
    }
    if (!pcore_grid_parse_signed_int(css, slash, &p, out_start) ||
            *out_start == 0) {
        return 0;
    }
    if (slash < end) {
        p = slash + 1U;
        pcore_value_skip(css, end, &p);
        if (pcore_value_ci_word(css, end, p, "auto", 4U)) {
            *out_end = 1;
            *out_is_span = 1;
            return 1;
        }
        if (pcore_value_ci_word(css, end, p, "span", 4U)) {
            int n = 0;
            p += 4U;
            if (!pcore_grid_parse_signed_int(css, end, &p, &n) || n <= 0) {
                return 0;
            }
            *out_end = n;
            *out_is_span = 1;
            return 1;
        }
        if (!pcore_grid_parse_signed_int(css, end, &p, out_end) ||
                *out_end == 0) {
            return 0;
        }
        *out_is_span = 0;
        return 1;
    }
    *out_end = 1;
    *out_is_span = 1;
    return 1;
}

/* Lower CSS Grid declarations into unused non-inherited LibCSS properties so
 * full selector specificity, @media, !important, and TEST 1393 CSS cache work
 * unchanged:
 *   grid-template-columns -> counter-reset: __pg_* ...
 *   grid-column           -> counter-increment: __pgc_* ...
 *   grid-row              -> column-count: <packed 0x040000|...>
 *   row-gap               -> column-width: <len> */
static int pcore_value_rewrite_grid(const char *css, unsigned int len,
        unsigned int i, char *out, unsigned int out_cap,
        unsigned int *out_len, unsigned int *out_close)
{
    unsigned int p;
    unsigned int vend;
    unsigned int vtrim;
    unsigned int decl_end;
    int important = 0;
    unsigned int opos = 0U;

    if (pcore_value_ci_word(css, len, i, "grid-template-columns", 21U)) {
        unsigned int tracks = 0U;
        p = i + 21U;
        while (p < len && pcore_value_space(css[p])) { p++; }
        if (p >= len || css[p] != ':') { return 0; }
        p++;
        while (p < len && pcore_value_space(css[p])) { p++; }
        vend = p;
        while (vend < len && css[vend] != ';' && css[vend] != '}') { vend++; }
        decl_end = vend;
        vtrim = vend;
        while (vtrim > p && pcore_value_space(css[vtrim - 1U])) { vtrim--; }
        if (vtrim >= p + 10U) {
            unsigned int imp = vtrim;
            while (imp > p && css[imp - 1U] != '!') { imp--; }
            if (imp > p && css[imp - 1U] == '!') {
                unsigned int kw = imp;
                while (kw < vtrim && pcore_value_space(css[kw])) { kw++; }
                if (pcore_value_ci_word(css, vtrim, kw, "important", 9U)) {
                    important = 1;
                    vtrim = imp - 1U;
                    while (vtrim > p && pcore_value_space(css[vtrim - 1U])) {
                        vtrim--;
                    }
                }
            }
        }
        if (vtrim <= p) { return 0; }
        if (pcore_value_ci_word(css, vtrim, p, "none", 4U)) {
            if (!pcore_grid_append_str(out, out_cap, &opos,
                    "counter-reset:none")) {
                return 0;
            }
            if (important && !pcore_grid_append_str(out, out_cap, &opos,
                    " !important")) {
                return 0;
            }
            *out_len = opos;
            *out_close = decl_end - 1U;
            return 1;
        }
        if (!pcore_grid_append_str(out, out_cap, &opos, "counter-reset:")) {
            return 0;
        }
        while (p < vtrim && tracks < 16U) {
            unsigned int open;
            unsigned int close;
            pcore_value_skip(css, vtrim, &p);
            while (p < vtrim && css[p] == '[') {
                p++;
                while (p < vtrim && css[p] != ']') { p++; }
                if (p < vtrim && css[p] == ']') { p++; }
                pcore_value_skip(css, vtrim, &p);
            }
            if (p >= vtrim) { break; }
            if (pcore_value_function(css, vtrim, p, "repeat", 6U, &open) &&
                    pcore_value_function_close(css, vtrim, open, &close)) {
                unsigned int comma = open + 1U;
                unsigned int depth = 0U;
                unsigned int q = open + 1U;
                int rep_count = 0;
                int auto_mode = 0;

                while (comma < close) {
                    if (css[comma] == '(') { depth++; }
                    else if (css[comma] == ')' && depth > 0U) { depth--; }
                    else if (css[comma] == ',' && depth == 0U) { break; }
                    comma++;
                }
                if (comma >= close) { return 0; }
                pcore_value_skip(css, comma, &q);
                if (pcore_value_ci_word(css, comma, q, "auto-fill", 9U)) {
                    auto_mode = 1;
                } else if (pcore_value_ci_word(css, comma, q, "auto-fit", 8U)) {
                    auto_mode = 2;
                } else if (!pcore_grid_parse_signed_int(css, comma, &q,
                        &rep_count) || rep_count < 1 || rep_count > 16) {
                    return 0;
                }
                if (auto_mode != 0) {
                    unsigned int tq = comma + 1U;
                    if (!pcore_grid_append_str(out, out_cap, &opos,
                            auto_mode == 1 ? " __pg_afill 1" : " __pg_afit 1")) {
                        return 0;
                    }
                    if (!pcore_grid_emit_track(css, close, &tq, out, out_cap,
                            &opos)) {
                        return 0;
                    }
                    tracks++;
                } else {
                    int r;
                    for (r = 0; r < rep_count && tracks < 16U; r++) {
                        unsigned int tq = comma + 1U;
                        int inner_any = 0;
                        while (tq < close && tracks < 16U) {
                            unsigned int prev_tq = tq;
                            pcore_value_skip(css, close, &tq);
                            if (tq >= close) { break; }
                            if (!pcore_grid_emit_track(css, close, &tq, out,
                                    out_cap, &opos)) {
                                return 0;
                            }
                            if (tq == prev_tq) { return 0; }
                            inner_any = 1;
                            tracks++;
                        }
                        if (!inner_any) { return 0; }
                    }
                }
                p = close + 1U;
            } else {
                unsigned int prev_p = p;
                if (!pcore_grid_emit_track(css, vtrim, &p, out, out_cap,
                        &opos)) {
                    return 0;
                }
                if (p == prev_p) { return 0; }
                tracks++;
            }
        }
        if (tracks == 0U) { return 0; }
        if (important && !pcore_grid_append_str(out, out_cap, &opos,
                " !important")) {
            return 0;
        }
        *out_len = opos;
        *out_close = decl_end - 1U;
        return 1;
    }

    if (pcore_value_ci_word(css, len, i, "grid-column", 11U) ||
            pcore_value_ci_word(css, len, i, "grid-row", 8U)) {
        int is_col = pcore_value_ci_word(css, len, i, "grid-column", 11U);
        int is_auto = 0;
        int st = 0;
        int en = 0;
        int is_span = 0;
        char buf[96];

        p = i + (is_col ? 11U : 8U);
        while (p < len && pcore_value_space(css[p])) { p++; }
        if (p >= len || css[p] != ':') { return 0; }
        p++;
        while (p < len && pcore_value_space(css[p])) { p++; }
        vend = p;
        while (vend < len && css[vend] != ';' && css[vend] != '}') { vend++; }
        decl_end = vend;
        vtrim = vend;
        while (vtrim > p && pcore_value_space(css[vtrim - 1U])) { vtrim--; }
        if (vtrim >= p + 10U) {
            unsigned int imp = vtrim;
            while (imp > p && css[imp - 1U] != '!') { imp--; }
            if (imp > p && css[imp - 1U] == '!') {
                unsigned int kw = imp;
                while (kw < vtrim && pcore_value_space(css[kw])) { kw++; }
                if (pcore_value_ci_word(css, vtrim, kw, "important", 9U)) {
                    important = 1;
                    vtrim = imp - 1U;
                    while (vtrim > p && pcore_value_space(css[vtrim - 1U])) {
                        vtrim--;
                    }
                }
            }
        }
        if (!pcore_grid_parse_placement(css, p, vtrim, &is_auto, &st, &en,
                &is_span)) {
            return 0;
        }
        if (is_col) {
            if (is_auto) {
                _snprintf(buf, sizeof(buf) - 1, "counter-increment:none%s",
                        important ? " !important" : "");
            } else {
                int s_enc = pcore_grid_encode_line8(st);
                int e_enc = is_span ? en : pcore_grid_encode_line8(en);
                _snprintf(buf, sizeof(buf) - 1,
                        "counter-increment:__pgc_s %d %s %d%s",
                        s_enc, is_span ? "__pgc_sp" : "__pgc_e", e_enc,
                        important ? " !important" : "");
            }
        } else {
            if (is_auto) {
                _snprintf(buf, sizeof(buf) - 1, "column-count:auto%s",
                        important ? " !important" : "");
            } else {
                unsigned long s_enc = (unsigned long) pcore_grid_encode_line8(st);
                unsigned long e_enc = (unsigned long) (is_span ?
                        (en <= 127 ? en : 127) : pcore_grid_encode_line8(en));
                unsigned long packed = 0x040000UL |
                        ((s_enc & 0xffUL) << 10) |
                        ((e_enc & 0xffUL) << 2) |
                        (is_span ? 1UL : 0UL);
                _snprintf(buf, sizeof(buf) - 1, "column-count:%lu%s",
                        packed, important ? " !important" : "");
            }
        }
        buf[sizeof(buf) - 1] = '\0';
        if (!pcore_grid_append_str(out, out_cap, &opos, buf)) {
            return 0;
        }
        *out_len = opos;
        *out_close = decl_end - 1U;
        return 1;
    }

    if (pcore_value_ci_word(css, len, i, "row-gap", 7U)) {
        static const char cw[] = "column-width:";
        p = i + 7U;
        while (p < len && pcore_value_space(css[p])) { p++; }
        if (p < len && css[p] == ':') {
            if (sizeof(cw) > out_cap) { return 0; }
            memcpy(out, cw, sizeof(cw));
            *out_len = (unsigned int) (sizeof(cw) - 1U);
            *out_close = p;
            return 1;
        }
    }
    return 0;
}

static int pcore_block_has_line_clamp(const char *css, unsigned int len,
        unsigned int pos)
{
    unsigned int start = pos;
    unsigned int end = pos;
    unsigned int steps = 0U;
    unsigned int k;

    while (start > 0U && steps < 2048U) {
        if (css[start - 1U] == '{' || css[start - 1U] == '}') {
            break;
        }
        start--;
        steps++;
    }
    steps = 0U;
    while (end < len && steps < 2048U) {
        if (css[end] == '}' || css[end] == '{') {
            break;
        }
        end++;
        steps++;
    }
    for (k = start; k + 10U <= end; k++) {
        if (pcore_value_ci_word(css, end, k, "line-clamp", 10U) ||
                (k + 18U <= end &&
                 pcore_value_ci_word(css, end, k, "-webkit-line-clamp", 18U))) {
            return 1;
        }
    }
    return 0;
}

/* Lower legacy 2009 WebKit/Moz Flexbox (display:-webkit-box/-moz-box/box,
 * -webkit-box-flex/orient/align/pack) and -webkit-prefixed flex/box-sizing
 * properties to standard CSS Flexbox understood by libcss 3.11. Preserves
 * display:block when the same rule uses -webkit-line-clamp. */
static int pcore_value_rewrite_legacy_flex(const char *css, unsigned int len,
        unsigned int pos, char *rep, unsigned int rep_cap,
        unsigned int *rep_len, unsigned int *out_close)
{
    static const struct {
        const char *old_name;
        unsigned int old_len;
        const char *new_name;
    } k_prefix_map[] = {
        { "-webkit-box-sizing", 18U, "box-sizing" },
        { "-moz-box-sizing", 15U, "box-sizing" },
        { "-webkit-box-flex", 16U, "flex" },
        { "-moz-box-flex", 13U, "flex" },
        { "box-flex", 8U, "flex" },
        { "-webkit-flex-direction", 22U, "flex-direction" },
        { "-webkit-flex-wrap", 17U, "flex-wrap" },
        { "-webkit-flex-grow", 17U, "flex-grow" },
        { "-webkit-flex-shrink", 19U, "flex-shrink" },
        { "-webkit-flex-basis", 18U, "flex-basis" },
        { "-webkit-flex", 12U, "flex" },
        { "-webkit-align-items", 19U, "align-items" },
        { "-webkit-align-self", 18U, "align-self" },
        { "-webkit-align-content", 21U, "align-content" },
        { "-webkit-justify-content", 23U, "justify-content" },
        { "-webkit-order", 13U, "order" }
    };
    unsigned int k;
    unsigned int p;
    unsigned int vstart;
    unsigned int vend;
    pcore_sel_span tok[2];
    int ntok;
    int important = 0;

    /* 1. display: -webkit-box | -moz-box | box | -webkit-flex | ... */
    if (pcore_value_ci_word(css, len, pos, "display", 7U)) {
        const char *mapped = NULL;
        int is_legacy_box = 0;
        p = pos + 7U;
        while (p < len && pcore_value_space(css[p])) { p++; }
        if (p < len && css[p] == ':') {
            vstart = p + 1U;
            vend = vstart;
            while (vend < len && css[vend] != ';' && css[vend] != '}') {
                vend++;
            }
            ntok = pcore_split_decl_tokens(css + vstart, vend - vstart,
                    tok, 2, &important);
            if (ntok == 1) {
                const char *tv = css + vstart + tok[0].start;
                unsigned int tl = tok[0].len;
                if ((tl == 11U && pcore_value_ci_word(tv, tl, 0U, "-webkit-box", 11U)) ||
                        (tl == 8U && pcore_value_ci_word(tv, tl, 0U, "-moz-box", 8U)) ||
                        (tl == 3U && pcore_value_ci_word(tv, tl, 0U, "box", 3U))) {
                    is_legacy_box = 1;
                    mapped = pcore_block_has_line_clamp(css, len, pos) ?
                            "block" : "flex";
                } else if (tl == 12U && pcore_value_ci_word(tv, tl, 0U, "-webkit-flex", 12U)) {
                    mapped = "flex";
                } else if ((tl == 18U && pcore_value_ci_word(tv, tl, 0U, "-webkit-inline-box", 18U)) ||
                        (tl == 15U && pcore_value_ci_word(tv, tl, 0U, "-moz-inline-box", 15U)) ||
                        (tl == 19U && pcore_value_ci_word(tv, tl, 0U, "-webkit-inline-flex", 19U))) {
                    mapped = "inline-flex";
                } else if (tl == 8U && pcore_value_ci_word(tv, tl, 0U, "contents", 8U)) {
                    int w = _snprintf(rep, rep_cap - 1U,
                            important ?
                            "display:block!important;break-inside:avoid-column!important" :
                            "display:block;break-inside:avoid-column");
                    rep[rep_cap - 1U] = '\0';
                    if (w > 0 && (unsigned int) w < rep_cap) {
                        *rep_len = (unsigned int) w;
                        *out_close = vend - 1U;
                        return 1;
                    }
                }
                (void) is_legacy_box;
                if (mapped != NULL) {
                    int w = _snprintf(rep, rep_cap - 1U,
                            important ? "display:%s!important" : "display:%s",
                            mapped);
                    rep[rep_cap - 1U] = '\0';
                    if (w > 0 && (unsigned int) w < rep_cap) {
                        *rep_len = (unsigned int) w;
                        *out_close = vend - 1U;
                        return 1;
                    }
                }
            }
        }
        return 0;
    }

    /* 2. Prefix-only property renames (-webkit-box-flex -> flex, etc.) */
    for (k = 0; k < sizeof(k_prefix_map) / sizeof(k_prefix_map[0]); k++) {
        if (pcore_value_ci_word(css, len, pos, k_prefix_map[k].old_name,
                k_prefix_map[k].old_len)) {
            p = pos + k_prefix_map[k].old_len;
            while (p < len && pcore_value_space(css[p])) { p++; }
            if (p < len && css[p] == ':') {
                int w = _snprintf(rep, rep_cap - 1U, "%s:",
                        k_prefix_map[k].new_name);
                rep[rep_cap - 1U] = '\0';
                if (w > 0 && (unsigned int) w < rep_cap) {
                    *rep_len = (unsigned int) w;
                    *out_close = p;
                    return 1;
                }
            }
            return 0;
        }
    }

    /* 3. -webkit-box-orient / -moz-box-orient / box-orient */
    {
        unsigned int plen = 0U;
        if (pcore_value_ci_word(css, len, pos, "-webkit-box-orient", 18U)) {
            plen = 18U;
        } else if (pcore_value_ci_word(css, len, pos, "-moz-box-orient", 15U)) {
            plen = 15U;
        } else if (pcore_value_ci_word(css, len, pos, "box-orient", 10U)) {
            plen = 10U;
        }
        if (plen > 0U) {
            p = pos + plen;
            while (p < len && pcore_value_space(css[p])) { p++; }
            if (p < len && css[p] == ':') {
                const char *dir = NULL;
                vstart = p + 1U;
                vend = vstart;
                while (vend < len && css[vend] != ';' && css[vend] != '}') {
                    vend++;
                }
                ntok = pcore_split_decl_tokens(css + vstart, vend - vstart,
                        tok, 2, &important);
                if (ntok == 1) {
                    const char *tv = css + vstart + tok[0].start;
                    unsigned int tl = tok[0].len;
                    if (tl == 8U && pcore_value_ci_word(tv, tl, 0U, "vertical", 8U)) {
                        dir = "column";
                    } else if (tl == 10U && pcore_value_ci_word(tv, tl, 0U, "horizontal", 10U)) {
                        dir = "row";
                    }
                    if (dir != NULL) {
                        int w = _snprintf(rep, rep_cap - 1U,
                                important ? "flex-direction:%s!important"
                                          : "flex-direction:%s", dir);
                        rep[rep_cap - 1U] = '\0';
                        if (w > 0 && (unsigned int) w < rep_cap) {
                            *rep_len = (unsigned int) w;
                            *out_close = vend - 1U;
                            return 1;
                        }
                    }
                }
            }
            return 0;
        }
    }

    /* 4. -webkit-box-align / -moz-box-align / box-align */
    {
        unsigned int plen = 0U;
        if (pcore_value_ci_word(css, len, pos, "-webkit-box-align", 17U)) {
            plen = 17U;
        } else if (pcore_value_ci_word(css, len, pos, "-moz-box-align", 14U)) {
            plen = 14U;
        } else if (pcore_value_ci_word(css, len, pos, "box-align", 9U)) {
            plen = 9U;
        }
        if (plen > 0U) {
            p = pos + plen;
            while (p < len && pcore_value_space(css[p])) { p++; }
            if (p < len && css[p] == ':') {
                const char *ai = NULL;
                vstart = p + 1U;
                vend = vstart;
                while (vend < len && css[vend] != ';' && css[vend] != '}') {
                    vend++;
                }
                ntok = pcore_split_decl_tokens(css + vstart, vend - vstart,
                        tok, 2, &important);
                if (ntok == 1) {
                    const char *tv = css + vstart + tok[0].start;
                    unsigned int tl = tok[0].len;
                    if (tl == 5U && pcore_value_ci_word(tv, tl, 0U, "start", 5U)) {
                        ai = "flex-start";
                    } else if (tl == 3U && pcore_value_ci_word(tv, tl, 0U, "end", 3U)) {
                        ai = "flex-end";
                    } else if (tl == 6U && pcore_value_ci_word(tv, tl, 0U, "center", 6U)) {
                        ai = "center";
                    } else if (tl == 7U && pcore_value_ci_word(tv, tl, 0U, "stretch", 7U)) {
                        ai = "stretch";
                    } else if (tl == 8U && pcore_value_ci_word(tv, tl, 0U, "baseline", 8U)) {
                        ai = "baseline";
                    }
                    if (ai != NULL) {
                        int w = _snprintf(rep, rep_cap - 1U,
                                important ? "align-items:%s!important"
                                          : "align-items:%s", ai);
                        rep[rep_cap - 1U] = '\0';
                        if (w > 0 && (unsigned int) w < rep_cap) {
                            *rep_len = (unsigned int) w;
                            *out_close = vend - 1U;
                            return 1;
                        }
                    }
                }
            }
            return 0;
        }
    }

    /* 5. -webkit-box-pack / -moz-box-pack / box-pack */
    {
        unsigned int plen = 0U;
        if (pcore_value_ci_word(css, len, pos, "-webkit-box-pack", 16U)) {
            plen = 16U;
        } else if (pcore_value_ci_word(css, len, pos, "-moz-box-pack", 13U)) {
            plen = 13U;
        } else if (pcore_value_ci_word(css, len, pos, "box-pack", 8U)) {
            plen = 8U;
        }
        if (plen > 0U) {
            p = pos + plen;
            while (p < len && pcore_value_space(css[p])) { p++; }
            if (p < len && css[p] == ':') {
                const char *jc = NULL;
                vstart = p + 1U;
                vend = vstart;
                while (vend < len && css[vend] != ';' && css[vend] != '}') {
                    vend++;
                }
                ntok = pcore_split_decl_tokens(css + vstart, vend - vstart,
                        tok, 2, &important);
                if (ntok == 1) {
                    const char *tv = css + vstart + tok[0].start;
                    unsigned int tl = tok[0].len;
                    if (tl == 5U && pcore_value_ci_word(tv, tl, 0U, "start", 5U)) {
                        jc = "flex-start";
                    } else if (tl == 3U && pcore_value_ci_word(tv, tl, 0U, "end", 3U)) {
                        jc = "flex-end";
                    } else if (tl == 6U && pcore_value_ci_word(tv, tl, 0U, "center", 6U)) {
                        jc = "center";
                    } else if (tl == 7U && pcore_value_ci_word(tv, tl, 0U, "justify", 7U)) {
                        jc = "space-between";
                    }
                    if (jc != NULL) {
                        int w = _snprintf(rep, rep_cap - 1U,
                                important ? "justify-content:%s!important"
                                          : "justify-content:%s", jc);
                        rep[rep_cap - 1U] = '\0';
                        if (w > 0 && (unsigned int) w < rep_cap) {
                            *rep_len = (unsigned int) w;
                            *out_close = vend - 1U;
                            return 1;
                        }
                    }
                }
            }
            return 0;
        }
    }

    return 0;
}

/* Strip unsupported /<background-size> inside `background:` shorthand
 * (e.g. `background: no-repeat center/2rem url(...)`) so libcss 3.11 parses
 * the remaining background-color / image / repeat / position cleanly. */
static int pcore_value_rewrite_bg_size_slash(const char *css, unsigned int len,
        unsigned int i, char *out, unsigned int out_cap,
        unsigned int *out_len, unsigned int *out_close)
{
    unsigned int p;
    unsigned int vend;
    unsigned int k;
    unsigned int opos = 0U;
    unsigned int depth = 0U;
    int quote = 0;
    int stripped = 0;
    const char *bg_size_kw = NULL;

    if (!pcore_value_ci_word(css, len, i, "background", 10U)) {
        return 0;
    }
    p = i + 10U;
    while (p < len && pcore_value_space(css[p])) { p++; }
    if (p >= len || css[p] != ':') {
        return 0;
    }
    vend = p + 1U;
    while (vend < len) {
        char c = css[vend];
        if (quote != 0) {
            if (c == '\\' && vend + 1U < len) { vend += 2U; continue; }
            if (c == quote) { quote = 0; }
            vend++;
            continue;
        }
        if (c == '\'' || c == '"') { quote = c; vend++; continue; }
        if (c == '(') { depth++; vend++; continue; }
        if (c == ')' && depth > 0U) { depth--; vend++; continue; }
        if (depth == 0U && (c == ';' || c == '}')) { break; }
        vend++;
    }
    if (vend - i >= out_cap) {
        return 0;
    }
    depth = 0U;
    quote = 0;
    for (k = i; k < vend; ) {
        char c = css[k];
        if (quote != 0) {
            if (c == '\\' && k + 1U < vend) {
                if (opos + 2U >= out_cap) { return 0; }
                out[opos++] = css[k++];
                out[opos++] = css[k++];
                continue;
            }
            if (c == quote) { quote = 0; }
            if (opos + 1U >= out_cap) { return 0; }
            out[opos++] = css[k++];
            continue;
        }
        if (c == '\'' || c == '"') {
            quote = c;
            if (opos + 1U >= out_cap) { return 0; }
            out[opos++] = css[k++];
            continue;
        }
        if (c == '(') {
            depth++;
            if (opos + 1U >= out_cap) { return 0; }
            out[opos++] = css[k++];
            continue;
        }
        if (c == ')' && depth > 0U) {
            depth--;
            if (opos + 1U >= out_cap) { return 0; }
            out[opos++] = css[k++];
            continue;
        }
        if (depth == 0U && c == '/' && k > p + 1U &&
                !(k + 1U < vend && css[k + 1U] == '*')) {
            unsigned int s = k + 1U;
            int tokens = 0;
            while (tokens < 2) {
                unsigned int tstart;
                unsigned int tend;
                while (s < vend && pcore_value_space(css[s])) { s++; }
                if (s >= vend) { break; }
                tstart = s;
                if (pcore_value_ci_word(css, vend, s, "cover", 5U)) {
                    s += 5U;
                    tokens++;
                    bg_size_kw = "right";
                    break;
                }
                if (pcore_value_ci_word(css, vend, s, "contain", 7U)) {
                    s += 7U;
                    tokens++;
                    bg_size_kw = "left";
                    break;
                }
                if (pcore_value_ci_word(css, vend, s, "auto", 4U)) {
                    s += 4U;
                    tokens++;
                    continue;
                }
                if ((css[s] >= '0' && css[s] <= '9') || css[s] == '.') {
                    tend = s;
                    while (tend < vend && !pcore_value_space(css[tend]) &&
                            css[tend] != ',' && css[tend] != ';' &&
                            css[tend] != '}' && css[tend] != '!') {
                        tend++;
                    }
                    if (tend - s == 4U && memcmp(css + s, "100%", 4U) == 0 &&
                            bg_size_kw == NULL) {
                        bg_size_kw = "always";
                    }
                    s = tend;
                    tokens++;
                    continue;
                }
                (void) tstart;
                break;
            }
            if (tokens > 0) {
                if (opos + 1U >= out_cap) { return 0; }
                out[opos++] = ' ';
                k = s;
                stripped = 1;
                continue;
            }
        }
        if (opos + 1U >= out_cap) { return 0; }
        out[opos++] = css[k++];
    }
    if (!stripped) {
        return 0;
    }
    if (bg_size_kw != NULL) {
        char extra[48];
        int en = _snprintf(extra, sizeof(extra) - 1, ";break-after:%s",
                bg_size_kw);
        if (en > 0 && opos + (unsigned int) en < out_cap) {
            memcpy(out + opos, extra, (unsigned int) en);
            opos += (unsigned int) en;
        }
    }
    out[opos] = '\0';
    *out_len = opos;
    *out_close = vend - 1U;
    return 1;
}

/* Lower modern visual CSS declarations into unused non-inherited LibCSS 0.9.2
 * properties so full selector specificity, @media, !important, and CSS cache
 * semantics are preserved:
 *   object-fit      -> break-before (auto/left/right/avoid/always)
 *   background-size -> break-after  (auto/left/right/always/page/column)
 *   fill            -> column-rule-style + column-rule-color */
static int pcore_value_rewrite_visual_compat(const char *css, unsigned int len,
        unsigned int i, char *out, unsigned int out_cap,
        unsigned int *out_len, unsigned int *out_close)
{
    unsigned int p;
    unsigned int vend;
    unsigned int vtrim;
    int important = 0;

    if (pcore_value_ci_word(css, len, i, "object-fit", 10U)) {
        const char *mapped = NULL;
        int n;
        p = i + 10U;
        while (p < len && pcore_value_space(css[p])) { p++; }
        if (p >= len || css[p] != ':') { return 0; }
        p++;
        while (p < len && pcore_value_space(css[p])) { p++; }
        vend = p;
        while (vend < len && css[vend] != ';' && css[vend] != '}') { vend++; }
        vtrim = vend;
        while (vtrim > p && pcore_value_space(css[vtrim - 1U])) { vtrim--; }
        if (vtrim >= p + 10U) {
            unsigned int imp = vtrim;
            while (imp > p && css[imp - 1U] != '!') { imp--; }
            if (imp > p && css[imp - 1U] == '!') {
                unsigned int kw = imp;
                while (kw < vtrim && pcore_value_space(css[kw])) { kw++; }
                if (pcore_value_ci_word(css, vtrim, kw, "important", 9U)) {
                    important = 1;
                    vtrim = imp - 1U;
                    while (vtrim > p && pcore_value_space(css[vtrim - 1U])) {
                        vtrim--;
                    }
                }
            }
        }
        if (pcore_value_ci_word(css, vtrim, p, "contain", 7U)) {
            mapped = "left";
        } else if (pcore_value_ci_word(css, vtrim, p, "cover", 5U)) {
            mapped = "right";
        } else if (pcore_value_ci_word(css, vtrim, p, "none", 4U)) {
            mapped = "avoid";
        } else if (pcore_value_ci_word(css, vtrim, p, "scale-down", 10U)) {
            mapped = "always";
        } else if (pcore_value_ci_word(css, vtrim, p, "fill", 4U)) {
            mapped = "auto";
        } else {
            return 0;
        }
        n = _snprintf(out, out_cap - 1U, "break-before:%s%s", mapped,
                important ? " !important" : "");
        if (n <= 0 || (unsigned int) n >= out_cap) { return 0; }
        out[n] = '\0';
        *out_len = (unsigned int) n;
        *out_close = vend - 1U;
        return 1;
    }

    if (pcore_value_ci_word(css, len, i, "background-size", 15U)) {
        const char *mapped = NULL;
        pcore_sel_span toks[4];
        int ntoks;
        int n;
        p = i + 15U;
        while (p < len && pcore_value_space(css[p])) { p++; }
        if (p >= len || css[p] != ':') { return 0; }
        p++;
        while (p < len && pcore_value_space(css[p])) { p++; }
        vend = p;
        while (vend < len && css[vend] != ';' && css[vend] != '}') { vend++; }
        ntoks = pcore_split_decl_tokens(css + p, vend - p, toks, 4, &important);
        if (ntoks < 1) { return 0; }
        if (ntoks == 1) {
            const char *t0 = css + p + toks[0].start;
            unsigned int l0 = toks[0].len;
            if (l0 == 7U && pcore_value_ci_word(t0, l0, 0U, "contain", 7U)) {
                mapped = "left";
            } else if (l0 == 5U && pcore_value_ci_word(t0, l0, 0U, "cover", 5U)) {
                mapped = "right";
            } else if (l0 == 4U && pcore_value_ci_word(t0, l0, 0U, "auto", 4U)) {
                mapped = "auto";
            } else if (l0 == 4U && memcmp(t0, "100%", 4U) == 0) {
                mapped = "page";
            }
        } else if (ntoks == 2) {
            const char *t0 = css + p + toks[0].start;
            unsigned int l0 = toks[0].len;
            const char *t1 = css + p + toks[1].start;
            unsigned int l1 = toks[1].len;
            int w100 = (l0 == 4U && memcmp(t0, "100%", 4U) == 0);
            int h100 = (l1 == 4U && memcmp(t1, "100%", 4U) == 0);
            int wauto = (l0 == 4U && pcore_value_ci_word(t0, l0, 0U, "auto", 4U));
            int hauto = (l1 == 4U && pcore_value_ci_word(t1, l1, 0U, "auto", 4U));
            if (w100 && h100) { mapped = "always"; }
            else if (w100 && hauto) { mapped = "page"; }
            else if (wauto && h100) { mapped = "column"; }
            else if (wauto && hauto) { mapped = "auto"; }
        }
        if (mapped == NULL) { return 0; }
        n = _snprintf(out, out_cap - 1U, "break-after:%s%s", mapped,
                important ? " !important" : "");
        if (n <= 0 || (unsigned int) n >= out_cap) { return 0; }
        out[n] = '\0';
        *out_len = (unsigned int) n;
        *out_close = vend - 1U;
        return 1;
    }

    if (pcore_value_ci_word(css, len, i, "fill", 4U)) {
        int n;
        p = i + 4U;
        while (p < len && pcore_value_space(css[p])) { p++; }
        if (p >= len || css[p] != ':') { return 0; }
        vtrim = p + 1U;
        while (vtrim < len && pcore_value_space(css[vtrim])) { vtrim++; }
        vend = vtrim;
        while (vend < len && css[vend] != ';' && css[vend] != '}') { vend++; }
        {
            unsigned int te = vend;
            while (te > vtrim && pcore_value_space(css[te - 1U])) { te--; }
            if (te >= vtrim + 10U) {
                unsigned int imp = te;
                while (imp > vtrim && css[imp - 1U] != '!') { imp--; }
                if (imp > vtrim && css[imp - 1U] == '!') {
                    unsigned int kw = imp;
                    while (kw < te && pcore_value_space(css[kw])) { kw++; }
                    if (pcore_value_ci_word(css, te, kw, "important", 9U)) {
                        important = 1;
                        te = imp - 1U;
                        while (te > vtrim && pcore_value_space(css[te - 1U])) {
                            te--;
                        }
                    }
                }
            }
            if (te <= vtrim) { return 0; }
            if (te - vtrim == 4U &&
                    pcore_value_ci_word(css, te, vtrim, "none", 4U)) {
                n = _snprintf(out, out_cap - 1U, "column-rule-style:hidden%s",
                        important ? " !important" : "");
                if (n <= 0 || (unsigned int) n >= out_cap) { return 0; }
                out[n] = '\0';
                *out_len = (unsigned int) n;
                *out_close = vend - 1U;
                return 1;
            }
            if (pcore_value_ci_word(css, te, vtrim, "url", 3U)) {
                return 0;
            }
        }
        /* Prefix-only rewrite so color functions (oklch/rgb/hsl/light-dark)
         * after the colon still pass through the main value loop unchanged. */
        n = _snprintf(out, out_cap - 1U,
                "column-rule-style:solid%s;column-rule-color:",
                important ? " !important" : "");
        if (n <= 0 || (unsigned int) n >= out_cap) { return 0; }
        out[n] = '\0';
        *out_len = (unsigned int) n;
        *out_close = p;
        return 1;
    }

    /* border-radius / -webkit-border-radius -> column-rule-width:<r>
     * (CSS_COLUMN_RULE_WIDTH_WIDTH is distinct from initial MEDIUM). */
    if (pcore_value_ci_word(css, len, i, "border-radius", 13U) ||
            pcore_value_ci_word(css, len, i, "-webkit-border-radius", 21U)) {
        unsigned int plen = (css[i] == '-') ? 21U : 13U;
        pcore_sel_span toks[4];
        int ntoks;
        unsigned int slash;
        unsigned int val_end;
        const char *t0;
        unsigned int l0;
        char rad_buf[64];
        int n;

        p = i + plen;
        while (p < len && pcore_value_space(css[p])) { p++; }
        if (p >= len || css[p] != ':') { return 0; }
        p++;
        while (p < len && pcore_value_space(css[p])) { p++; }
        vend = p;
        while (vend < len && css[vend] != ';' && css[vend] != '}') { vend++; }
        val_end = vend;
        /* Ignore second elliptical radius after '/' while preserving !important. */
        slash = p;
        while (slash < vend && css[slash] != '/') { slash++; }
        if (slash < vend) {
            unsigned int imp = vend;
            while (imp > slash && pcore_value_space(css[imp - 1U])) { imp--; }
            if (imp >= slash + 10U) {
                unsigned int bang = imp;
                while (bang > slash && css[bang - 1U] != '!') { bang--; }
                if (bang > slash && css[bang - 1U] == '!') {
                    unsigned int kw = bang;
                    while (kw < imp && pcore_value_space(css[kw])) { kw++; }
                    if (pcore_value_ci_word(css, imp, kw, "important", 9U)) {
                        important = 1;
                    }
                }
            }
            val_end = slash;
        }
        {
            int tok_imp = 0;
            ntoks = pcore_split_decl_tokens(css + p, val_end - p, toks, 4,
                    &tok_imp);
            if (tok_imp) { important = 1; }
        }
        if (ntoks < 1) { return 0; }
        t0 = css + p + toks[0].start;
        l0 = toks[0].len;
        rad_buf[0] = '\0';

        if (l0 == 4U && pcore_value_ci_word(t0, l0, 0U, "none", 4U)) {
            strcpy(rad_buf, "0px");
        } else if (l0 > 5U && (t0[0] == 'c' || t0[0] == 'C') &&
                (t0[1] == 'a' || t0[1] == 'A') &&
                (t0[2] == 'l' || t0[2] == 'L') &&
                (t0[3] == 'c' || t0[3] == 'C') && t0[4] == '(') {
            unsigned int open;
            unsigned int close;
            unsigned int clen = 0;
            if (pcore_value_function(t0, l0, 0U, "calc", 4U, &open) &&
                    pcore_value_function_close(t0, l0, open, &close) &&
                    pcore_value_calc(t0, open + 1U, close, rad_buf,
                            sizeof(rad_buf), &clen) && clen > 0U) {
                /* rad_buf holds evaluated length */
            } else {
                return 0;
            }
        } else {
            unsigned int np = 0;
            double v = 0.0;
            if (!pcore_value_number(t0, l0, &np, &v) || v < 0.0) {
                return 0;
            }
            if (v == 0.0) {
                strcpy(rad_buf, "0px");
            } else if (np < l0 && t0[np] == '%') {
                if (v >= 45.0) {
                    strcpy(rad_buf, "9999px");
                } else {
                    strcpy(rad_buf, "8px");
                }
            } else if (np < l0 && l0 < sizeof(rad_buf)) {
                unsigned int ulen = l0 - np;
                const char *u = t0 + np;
                if ((ulen == 2U && (pcore_value_ci_word(u, ulen, 0U, "px", 2U) ||
                        pcore_value_ci_word(u, ulen, 0U, "em", 2U) ||
                        pcore_value_ci_word(u, ulen, 0U, "pt", 2U) ||
                        pcore_value_ci_word(u, ulen, 0U, "cm", 2U) ||
                        pcore_value_ci_word(u, ulen, 0U, "mm", 2U) ||
                        pcore_value_ci_word(u, ulen, 0U, "in", 2U) ||
                        pcore_value_ci_word(u, ulen, 0U, "vw", 2U) ||
                        pcore_value_ci_word(u, ulen, 0U, "vh", 2U))) ||
                    (ulen == 3U && pcore_value_ci_word(u, ulen, 0U, "rem", 3U))) {
                    memcpy(rad_buf, t0, l0);
                    rad_buf[l0] = '\0';
                } else {
                    return 0;
                }
            } else {
                return 0;
            }
        }
        if (rad_buf[0] == '\0') { return 0; }
        if (strcmp(rad_buf, "0px") == 0) {
            n = _snprintf(out, out_cap - 1U,
                    important ? "column-fill:balance !important;column-rule-width:0px !important"
                              : "column-fill:balance;column-rule-width:0px");
        } else {
            n = _snprintf(out, out_cap - 1U,
                    important ? "column-fill:auto !important;column-rule-width:%s !important"
                              : "column-fill:auto;column-rule-width:%s",
                    rad_buf);
        }
        if (n <= 0 || (unsigned int) n >= out_cap) { return 0; }
        out[n] = '\0';
        *out_len = (unsigned int) n;
        *out_close = vend - 1U;
        return 1;
    }

    /* scrollbar-width: none / -ms-overflow-style: none -> column-span:all */
    if (pcore_value_ci_word(css, len, i, "scrollbar-width", 15U) ||
            pcore_value_ci_word(css, len, i, "-ms-overflow-style", 18U)) {
        unsigned int plen = (css[i] == '-') ? 18U : 15U;
        pcore_sel_span toks[2];
        int ntoks;
        const char *mapped = NULL;
        int n;

        p = i + plen;
        while (p < len && pcore_value_space(css[p])) { p++; }
        if (p >= len || css[p] != ':') { return 0; }
        p++;
        while (p < len && pcore_value_space(css[p])) { p++; }
        vend = p;
        while (vend < len && css[vend] != ';' && css[vend] != '}') { vend++; }
        ntoks = pcore_split_decl_tokens(css + p, vend - p, toks, 2, &important);
        if (ntoks != 1) { return 0; }
        if (toks[0].len == 4U &&
                pcore_value_ci_word(css + p + toks[0].start, 4U, 0U,
                        "none", 4U)) {
            mapped = "all";
        } else if ((toks[0].len == 4U &&
                    pcore_value_ci_word(css + p + toks[0].start, 4U, 0U,
                            "auto", 4U)) ||
                   (toks[0].len == 4U &&
                    pcore_value_ci_word(css + p + toks[0].start, 4U, 0U,
                            "thin", 4U))) {
            mapped = "none";
        } else {
            return 0;
        }
        n = _snprintf(out, out_cap - 1U, "column-span:%s%s", mapped,
                important ? " !important" : "");
        if (n <= 0 || (unsigned int) n >= out_cap) { return 0; }
        out[n] = '\0';
        *out_len = (unsigned int) n;
        *out_close = vend - 1U;
        return 1;
    }

    /* aspect-ratio: [auto] <w> [/ <h>] -> counter-reset:__par <ratio_milli> */
    if (pcore_value_ci_word(css, len, i, "aspect-ratio", 12U)) {
        unsigned int q;
        double num = 0.0;
        double den = 1.0;
        int has_num = 0;
        int is_auto_only = 0;
        int n;

        p = i + 12U;
        while (p < len && pcore_value_space(css[p])) { p++; }
        if (p >= len || css[p] != ':') { return 0; }
        p++;
        while (p < len && pcore_value_space(css[p])) { p++; }
        vend = p;
        while (vend < len && css[vend] != ';' && css[vend] != '}') { vend++; }
        vtrim = vend;
        while (vtrim > p && pcore_value_space(css[vtrim - 1U])) { vtrim--; }
        if (vtrim >= p + 10U) {
            unsigned int imp = vtrim;
            while (imp > p && css[imp - 1U] != '!') { imp--; }
            if (imp > p && css[imp - 1U] == '!') {
                unsigned int kw = imp;
                while (kw < vtrim && pcore_value_space(css[kw])) { kw++; }
                if (pcore_value_ci_word(css, vtrim, kw, "important", 9U)) {
                    important = 1;
                    vtrim = imp - 1U;
                    while (vtrim > p && pcore_value_space(css[vtrim - 1U])) {
                        vtrim--;
                    }
                }
            }
        }
        q = p;
        if (pcore_value_ci_word(css, vtrim, q, "auto", 4U)) {
            q += 4U;
            while (q < vtrim && pcore_value_space(css[q])) { q++; }
            if (q >= vtrim) {
                is_auto_only = 1;
            }
        }
        if (!is_auto_only && q < vtrim) {
            if (pcore_value_number(css, vtrim, &q, &num) && num > 0.0) {
                has_num = 1;
                while (q < vtrim && pcore_value_space(css[q])) { q++; }
                if (q < vtrim && css[q] == '/') {
                    q++;
                    while (q < vtrim && pcore_value_space(css[q])) { q++; }
                    if (!pcore_value_number(css, vtrim, &q, &den) ||
                            den <= 0.0) {
                        has_num = 0;
                    }
                }
                while (q < vtrim && pcore_value_space(css[q])) { q++; }
                if (has_num && q < vtrim &&
                        pcore_value_ci_word(css, vtrim, q, "auto", 4U)) {
                    q += 4U;
                    while (q < vtrim && pcore_value_space(css[q])) { q++; }
                }
                if (q < vtrim) {
                    has_num = 0;
                }
            }
        }
        if (is_auto_only) {
            n = _snprintf(out, out_cap - 1U, "counter-reset:none%s",
                    important ? " !important" : "");
        } else if (has_num) {
            double ratio = num / den;
            long milli = (long) (ratio * 1000.0 + 0.5);
            if (milli < 50L) { milli = 50L; }
            if (milli > 20000L) { milli = 20000L; }
            n = _snprintf(out, out_cap - 1U, "counter-reset:__par %ld%s",
                    milli, important ? " !important" : "");
        } else {
            return 0;
        }
        if (n <= 0 || (unsigned int) n >= out_cap) { return 0; }
        out[n] = '\0';
        *out_len = (unsigned int) n;
        *out_close = vend - 1U;
        return 1;
    }

    /* Mark author borderless declarations (border: 0 / border: none /
     * border-width: 0 / border-style: none) with page-break-after:avoid
     * (non-inherited) so native WM6 <input> controls omit WS_BORDER when
     * author CSS clears the border while keeping native WS_BORDER for
     * unstyled <input>s. */
    if (pcore_value_ci_word(css, len, i, "border", 6U) ||
            pcore_value_ci_word(css, len, i, "border-width", 12U) ||
            pcore_value_ci_word(css, len, i, "border-style", 12U)) {
        int is_width = pcore_value_ci_word(css, len, i, "border-width", 12U);
        int is_style = pcore_value_ci_word(css, len, i, "border-style", 12U);
        unsigned int plen = (is_width || is_style) ? 12U : 6U;
        pcore_sel_span toks[4];
        int ntoks;
        int borderless = 0;
        int k;

        p = i + plen;
        while (p < len && pcore_value_space(css[p])) { p++; }
        if (p >= len || css[p] != ':') { return 0; }
        p++;
        while (p < len && pcore_value_space(css[p])) { p++; }
        vend = p;
        while (vend < len && css[vend] != ';' && css[vend] != '}') { vend++; }
        ntoks = pcore_split_decl_tokens(css + p, vend - p, toks, 4,
                &important);
        if (ntoks < 1) { return 0; }
        if (is_width) {
            borderless = 1;
            for (k = 0; k < ntoks; k++) {
                const char *tk = css + p + toks[k].start;
                unsigned int tl = toks[k].len;
                unsigned int np = 0;
                double v = -1.0;
                if (!pcore_value_number(tk, tl, &np, &v) || v != 0.0) {
                    borderless = 0;
                    break;
                }
            }
        } else if (is_style) {
            borderless = 1;
            for (k = 0; k < ntoks; k++) {
                const char *tk = css + p + toks[k].start;
                unsigned int tl = toks[k].len;
                if (!((tl == 4U && pcore_value_ci_word(tk, tl, 0U, "none", 4U)) ||
                      (tl == 6U && pcore_value_ci_word(tk, tl, 0U, "hidden", 6U)))) {
                    borderless = 0;
                    break;
                }
            }
        } else {
            /* border shorthand: zero width or none/hidden style clears all sides. */
            for (k = 0; k < ntoks; k++) {
                const char *tk = css + p + toks[k].start;
                unsigned int tl = toks[k].len;
                unsigned int np = 0;
                double v = -1.0;
                if ((tl == 4U && pcore_value_ci_word(tk, tl, 0U, "none", 4U)) ||
                    (tl == 6U && pcore_value_ci_word(tk, tl, 0U, "hidden", 6U))) {
                    borderless = 1;
                    break;
                }
                if (pcore_value_number(tk, tl, &np, &v) && v == 0.0) {
                    borderless = 1;
                    break;
                }
            }
        }
        if (borderless) {
            unsigned int orig_len = vend - i;
            const char *suffix = important ?
                    ";page-break-after:avoid !important" :
                    ";page-break-after:avoid";
            unsigned int slen = (unsigned int) strlen(suffix);
            if (orig_len + slen < out_cap) {
                memcpy(out, css + i, orig_len);
                memcpy(out + orig_len, suffix, slen);
                out[orig_len + slen] = '\0';
                *out_len = orig_len + slen;
                *out_close = vend - 1U;
                return 1;
            }
        }
    }

    return 0;
}

char *pcore_css_compat_values(const char *css, unsigned int len,
        unsigned int *out_len)
{
    pcore_value_buffer out;
    unsigned long limit;
    unsigned int i = 0;
    unsigned int conversions = 0;
    int quote = 0;
    int comment = 0;
    int pending_keyframes = 0;
    unsigned int keyframes_depth = 0;

    if (css == NULL || out_len == NULL) {
        return NULL;
    }
    if (len < 5U) {
        return NULL;
    }
    {
        unsigned int scan;
        int has_fn = 0;

        for (scan = 0; scan + 3U < len; scan++) {
            char ch = css[scan];
            if ((ch == 'c' || ch == 'C') &&
                    (css[scan + 1U] == 'a' || css[scan + 1U] == 'A') &&
                    (css[scan + 2U] == 'l' || css[scan + 2U] == 'L') &&
                    (css[scan + 3U] == 'c' || css[scan + 3U] == 'C')) {
                has_fn = 1;
                break;
            }
            if (scan + 4U < len &&
                    (ch == 'o' || ch == 'O') &&
                    (css[scan + 1U] == 'k' || css[scan + 1U] == 'K') &&
                    (css[scan + 2U] == 'l' || css[scan + 2U] == 'L') &&
                    (css[scan + 3U] == 'c' || css[scan + 3U] == 'C') &&
                    (css[scan + 4U] == 'h' || css[scan + 4U] == 'H')) {
                has_fn = 1;
                break;
            }
            if (scan + 9U < len &&
                    (ch == 'l' || ch == 'L') &&
                    (css[scan + 1U] == 'i' || css[scan + 1U] == 'I') &&
                    (css[scan + 2U] == 'g' || css[scan + 2U] == 'G') &&
                    (css[scan + 3U] == 'h' || css[scan + 3U] == 'H') &&
                    (css[scan + 4U] == 't' || css[scan + 4U] == 'T') &&
                    css[scan + 5U] == '-') {
                has_fn = 1;
                break;
            }
            if (scan + 8U < len &&
                    (ch == 'f' || ch == 'F') &&
                    (css[scan + 1U] == 'l' || css[scan + 1U] == 'L') &&
                    (css[scan + 2U] == 'o' || css[scan + 2U] == 'O') &&
                    (css[scan + 3U] == 'w' || css[scan + 3U] == 'W') &&
                    css[scan + 4U] == '-') {
                has_fn = 1;
                break;
            }
            if (scan + 14U < len &&
                    (ch == 'l' || ch == 'L') &&
                    (css[scan + 1U] == 'i' || css[scan + 1U] == 'I') &&
                    (css[scan + 2U] == 'n' || css[scan + 2U] == 'N') &&
                    (css[scan + 3U] == 'e' || css[scan + 3U] == 'E') &&
                    (css[scan + 4U] == 'a' || css[scan + 4U] == 'A') &&
                    (css[scan + 5U] == 'r' || css[scan + 5U] == 'R') &&
                    css[scan + 6U] == '-') {
                has_fn = 1;
                break;
            }
            if (scan + 9U < len &&
                    (ch == 'm' || ch == 'M') &&
                    (css[scan + 1U] == 'a' || css[scan + 1U] == 'A') &&
                    (css[scan + 2U] == 's' || css[scan + 2U] == 'S') &&
                    (css[scan + 3U] == 'k' || css[scan + 3U] == 'K') &&
                    css[scan + 4U] == '-') {
                has_fn = 1;
                break;
            }
            if ((ch == 'g' || ch == 'G') &&
                    (css[scan + 1U] == 'a' || css[scan + 1U] == 'A') &&
                    (css[scan + 2U] == 'p' || css[scan + 2U] == 'P')) {
                has_fn = 1;
                break;
            }
            if (((ch == 'r' || ch == 'R') &&
                    (css[scan + 1U] == 'g' || css[scan + 1U] == 'G') &&
                    (css[scan + 2U] == 'b' || css[scan + 2U] == 'B')) ||
                ((ch == 'h' || ch == 'H') &&
                    (css[scan + 1U] == 's' || css[scan + 1U] == 'S') &&
                    (css[scan + 2U] == 'l' || css[scan + 2U] == 'L'))) {
                has_fn = 1;
                break;
            }
            if (((ch == 'm' || ch == 'M') &&
                    (css[scan + 1U] == 'i' || css[scan + 1U] == 'I') &&
                    (css[scan + 2U] == 'n' || css[scan + 2U] == 'N') &&
                    css[scan + 3U] == '(') ||
                ((ch == 'm' || ch == 'M') &&
                    (css[scan + 1U] == 'a' || css[scan + 1U] == 'A') &&
                    (css[scan + 2U] == 'x' || css[scan + 2U] == 'X') &&
                    css[scan + 3U] == '(')) {
                has_fn = 1;
                break;
            }
            if (scan + 5U < len &&
                    (ch == 'c' || ch == 'C') &&
                    (css[scan + 1U] == 'l' || css[scan + 1U] == 'L') &&
                    (css[scan + 2U] == 'a' || css[scan + 2U] == 'A') &&
                    (css[scan + 3U] == 'm' || css[scan + 3U] == 'M') &&
                    (css[scan + 4U] == 'p' || css[scan + 4U] == 'P') &&
                    css[scan + 5U] == '(') {
                has_fn = 1;
                break;
            }
            if (scan + 6U < len && ch == '-' && (
                    ((css[scan + 1U] == 'w' || css[scan + 1U] == 'W') &&
                     (css[scan + 2U] == 'e' || css[scan + 2U] == 'E') &&
                     (css[scan + 3U] == 'b' || css[scan + 3U] == 'B')) ||
                    ((css[scan + 1U] == 'm' || css[scan + 1U] == 'M') &&
                     (css[scan + 2U] == 'o' || css[scan + 2U] == 'O') &&
                     (css[scan + 3U] == 'z' || css[scan + 3U] == 'Z')) ||
                    ((css[scan + 1U] == 'm' || css[scan + 1U] == 'M') &&
                     (css[scan + 2U] == 's' || css[scan + 2U] == 'S') &&
                     css[scan + 3U] == '-'))) {
                has_fn = 1;
                break;
            }
            if (scan + 5U < len && (
                    ((ch == 'b' || ch == 'B') &&
                     (css[scan + 1U] == 'o' || css[scan + 1U] == 'O') &&
                     (css[scan + 2U] == 'x' || css[scan + 2U] == 'X') &&
                     (css[scan + 3U] == '-' || css[scan + 3U] == ';' ||
                      css[scan + 3U] == '}')) ||
                    ((ch == 'i' || ch == 'I') &&
                     (css[scan + 1U] == 'n' || css[scan + 1U] == 'N') &&
                     (css[scan + 2U] == 's' || css[scan + 2U] == 'S') &&
                     (css[scan + 3U] == 'e' || css[scan + 3U] == 'E') &&
                     (css[scan + 4U] == 't' || css[scan + 4U] == 'T')) ||
                    ((ch == 'i' || ch == 'I') &&
                     (css[scan + 1U] == 'n' || css[scan + 1U] == 'N') &&
                     (css[scan + 2U] == 'l' || css[scan + 2U] == 'L') &&
                     (css[scan + 3U] == 'i' || css[scan + 3U] == 'I') &&
                     (css[scan + 4U] == 'n' || css[scan + 4U] == 'N') &&
                     (css[scan + 5U] == 'e' || css[scan + 5U] == 'E')) ||
                    ((ch == 'b' || ch == 'B') &&
                     (css[scan + 1U] == 'l' || css[scan + 1U] == 'L') &&
                     (css[scan + 2U] == 'o' || css[scan + 2U] == 'O') &&
                     (css[scan + 3U] == 'c' || css[scan + 3U] == 'C') &&
                     (css[scan + 4U] == 'k' || css[scan + 4U] == 'K')) ||
                    ((ch == 't' || ch == 'T') &&
                     (css[scan + 1U] == 'r' || css[scan + 1U] == 'R') &&
                     (css[scan + 2U] == 'a' || css[scan + 2U] == 'A') &&
                     (css[scan + 3U] == 'n' || css[scan + 3U] == 'N')) ||
                    ((ch == 'l' || ch == 'L') &&
                     (css[scan + 1U] == 'i' || css[scan + 1U] == 'I') &&
                     (css[scan + 2U] == 'n' || css[scan + 2U] == 'N') &&
                     (css[scan + 3U] == 'e' || css[scan + 3U] == 'E') &&
                     css[scan + 4U] == '-') ||
                    ((ch == 'c' || ch == 'C') &&
                     (css[scan + 1U] == 'o' || css[scan + 1U] == 'O') &&
                     (css[scan + 2U] == 'l' || css[scan + 2U] == 'L') &&
                     (css[scan + 3U] == 'o' || css[scan + 3U] == 'O') &&
                     (css[scan + 4U] == 'r' || css[scan + 4U] == 'R') &&
                     css[scan + 5U] == '-') ||
                    ((ch == 'c' || ch == 'C') &&
                     (css[scan + 1U] == 'l' || css[scan + 1U] == 'L') &&
                     (css[scan + 2U] == 'i' || css[scan + 2U] == 'I') &&
                     (css[scan + 3U] == 'p' || css[scan + 3U] == 'P') &&
                     (css[scan + 4U] == '-' || css[scan + 4U] == ':')) ||
                    ((ch == 'f' || ch == 'F') &&
                     (css[scan + 1U] == 'i' || css[scan + 1U] == 'I') &&
                     (css[scan + 2U] == 'l' || css[scan + 2U] == 'L') &&
                     (css[scan + 3U] == 't' || css[scan + 3U] == 'T') &&
                     (css[scan + 4U] == 'e' || css[scan + 4U] == 'E') &&
                     (css[scan + 5U] == 'r' || css[scan + 5U] == 'R')) ||
                    ((ch == 'g' || ch == 'G') &&
                     (css[scan + 1U] == 'r' || css[scan + 1U] == 'R') &&
                     (css[scan + 2U] == 'i' || css[scan + 2U] == 'I') &&
                     (css[scan + 3U] == 'd' || css[scan + 3U] == 'D') &&
                     css[scan + 4U] == '-') ||
                    ((ch == 'b' || ch == 'B') &&
                     (css[scan + 1U] == 'a' || css[scan + 1U] == 'A') &&
                     (css[scan + 2U] == 'c' || css[scan + 2U] == 'C') &&
                     (css[scan + 3U] == 'k' || css[scan + 3U] == 'K') &&
                     (css[scan + 4U] == 'g' || css[scan + 4U] == 'G')) ||
                    ((ch == 'o' || ch == 'O') &&
                     (css[scan + 1U] == 'b' || css[scan + 1U] == 'B') &&
                     (css[scan + 2U] == 'j' || css[scan + 2U] == 'J') &&
                     (css[scan + 3U] == 'e' || css[scan + 3U] == 'E') &&
                     (css[scan + 4U] == 'c' || css[scan + 4U] == 'C')) ||
                    ((ch == 'f' || ch == 'F') &&
                     (css[scan + 1U] == 'i' || css[scan + 1U] == 'I') &&
                     (css[scan + 2U] == 'l' || css[scan + 2U] == 'L') &&
                     (css[scan + 3U] == 'l' || css[scan + 3U] == 'L') &&
                     (css[scan + 4U] == ':' || css[scan + 4U] == ' ')) ||
                    ((ch == 'b' || ch == 'B') &&
                     (css[scan + 1U] == 'o' || css[scan + 1U] == 'O') &&
                     (css[scan + 2U] == 'r' || css[scan + 2U] == 'R') &&
                     (css[scan + 3U] == 'd' || css[scan + 3U] == 'D') &&
                     (css[scan + 4U] == 'e' || css[scan + 4U] == 'E') &&
                     (css[scan + 5U] == 'r' || css[scan + 5U] == 'R')) ||
                    ((ch == 'a' || ch == 'A') &&
                     (css[scan + 1U] == 's' || css[scan + 1U] == 'S') &&
                     (css[scan + 2U] == 'p' || css[scan + 2U] == 'P') &&
                     (css[scan + 3U] == 'e' || css[scan + 3U] == 'E') &&
                     (css[scan + 4U] == 'c' || css[scan + 4U] == 'C') &&
                     (css[scan + 5U] == 't' || css[scan + 5U] == 'T')) ||
                    ((ch == 's' || ch == 'S') &&
                     (css[scan + 1U] == 'c' || css[scan + 1U] == 'C') &&
                     (css[scan + 2U] == 'r' || css[scan + 2U] == 'R') &&
                     (css[scan + 3U] == 'o' || css[scan + 3U] == 'O') &&
                     (css[scan + 4U] == 'l' || css[scan + 4U] == 'L') &&
                     (css[scan + 5U] == 'l' || css[scan + 5U] == 'L')) ||
                    (scan + 7U < len &&
                     (ch == 'c' || ch == 'C') &&
                     (css[scan + 1U] == 'o' || css[scan + 1U] == 'O') &&
                     (css[scan + 2U] == 'n' || css[scan + 2U] == 'N') &&
                     (css[scan + 3U] == 't' || css[scan + 3U] == 'T') &&
                     (css[scan + 4U] == 'e' || css[scan + 4U] == 'E') &&
                     (css[scan + 5U] == 'n' || css[scan + 5U] == 'N') &&
                     (css[scan + 6U] == 't' || css[scan + 6U] == 'T') &&
                     (css[scan + 7U] == 's' || css[scan + 7U] == 'S')))) {
                has_fn = 1;
                break;
            }
            if (ch == '#' && scan + 4U < len &&
                    pcore_value_hex_digit(css[scan + 1U]) >= 0 &&
                    pcore_value_hex_digit(css[scan + 2U]) >= 0 &&
                    pcore_value_hex_digit(css[scan + 3U]) >= 0 &&
                    pcore_value_hex_digit(css[scan + 4U]) >= 0) {
                has_fn = 1;
                break;
            }
        }
        if (!has_fn) {
            return NULL;
        }
    }
    limit = (unsigned long) len * 2UL + 4096UL;
    if (limit > 0x7ffffffeUL) {
        return NULL;
    }
    out.cap = len + 64U;
    if (out.cap < len || out.cap > (unsigned int) limit + 1U) {
        out.cap = (unsigned int) limit + 1U;
    }
    out.data = (char *) malloc(out.cap);
    if (out.data == NULL) {
        return NULL;
    }
    out.len = 0;
    out.limit = (unsigned int) limit;
    out.data[0] = '\0';

    while (i < len) {
        if (comment) {
            unsigned int start = i;
            while (i < len) {
                if (css[i] == '*' && i + 1U < len && css[i + 1U] == '/') {
                    i += 2U;
                    comment = 0;
                    break;
                }
                i++;
            }
            if (!pcore_value_append(&out, css + start, i - start)) {
                free(out.data);
                return NULL;
            }
            continue;
        }
        if (quote != 0) {
            unsigned int start = i;
            while (i < len) {
                if (css[i] == '\\' && i + 1U < len) {
                    i += 2U;
                } else {
                    if (css[i] == quote) {
                        quote = 0;
                        i++;
                        break;
                    }
                    i++;
                }
            }
            if (!pcore_value_append(&out, css + start, i - start)) {
                free(out.data);
                return NULL;
            }
            continue;
        }
        if (css[i] == '/' && i + 1U < len && css[i + 1U] == '*') {
            comment = 1;
            continue;
        }
        if (css[i] == '\'' || css[i] == '"') {
            quote = css[i];
            if (!pcore_value_append(&out, css + i, 1)) {
                free(out.data);
                return NULL;
            }
            i++;
            continue;
        }
        if (css[i] == '@' && keyframes_depth == 0U &&
                (pcore_value_ci_word(css, len, i + 1U, "keyframes", 9U) ||
                 pcore_value_ci_word(css, len, i + 1U, "-webkit-keyframes",
                         17U))) {
            pending_keyframes = 1;
        } else if (css[i] == '{') {
            if (keyframes_depth > 0U) {
                keyframes_depth++;
            } else if (pending_keyframes) {
                keyframes_depth = 1U;
                pending_keyframes = 0;
            }
        } else if (css[i] == '}' && keyframes_depth > 0U) {
            keyframes_depth--;
        } else if (css[i] == ';') {
            pending_keyframes = 0;
        }
        {
            unsigned int open;
            unsigned int close;
            char replacement[1024];
            unsigned int replacement_len;
            int converted = 0;

            if (pcore_value_function(css, len, i, "oklch", 5U, &open) &&
                    pcore_value_function_close(css, len, open, &close)) {
                converted = pcore_value_oklch(css, open + 1U, close,
                        replacement, sizeof(replacement), &replacement_len);
            } else if ((pcore_value_function(css, len, i, "rgb", 3U, &open) ||
                    pcore_value_function(css, len, i, "rgba", 4U, &open)) &&
                    pcore_value_function_close(css, len, open, &close)) {
                converted = pcore_value_color4_rgb(css, open + 1U, close,
                        replacement, sizeof(replacement), &replacement_len);
            } else if ((pcore_value_function(css, len, i, "hsl", 3U, &open) ||
                    pcore_value_function(css, len, i, "hsla", 4U, &open)) &&
                    pcore_value_function_close(css, len, open, &close)) {
                converted = pcore_value_color4_hsl(css, open + 1U, close,
                        replacement, sizeof(replacement), &replacement_len);
            } else if (pcore_value_function(css, len, i, "calc", 4U,
                    &open) &&
                    pcore_value_function_close(css, len, open, &close)) {
                converted = pcore_value_calc(css, open + 1U, close,
                        replacement, sizeof(replacement), &replacement_len);
            } else if (pcore_value_function(css, len, i, "min", 3U, &open) &&
                    pcore_value_function_close(css, len, open, &close)) {
                converted = pcore_value_math_fn(css, open + 1U, close, 1,
                        replacement, sizeof(replacement), &replacement_len);
            } else if (pcore_value_function(css, len, i, "max", 3U, &open) &&
                    pcore_value_function_close(css, len, open, &close)) {
                converted = pcore_value_math_fn(css, open + 1U, close, 2,
                        replacement, sizeof(replacement), &replacement_len);
            } else if (pcore_value_function(css, len, i, "clamp", 5U, &open) &&
                    pcore_value_function_close(css, len, open, &close)) {
                converted = pcore_value_math_fn(css, open + 1U, close, 3,
                        replacement, sizeof(replacement), &replacement_len);
            } else if (pcore_value_function(css, len, i, "light-dark", 10U,
                    &open) &&
                    pcore_value_function_close(css, len, open, &close)) {
                converted = pcore_value_light_dark(css, open + 1U, close,
                        replacement, sizeof(replacement), &replacement_len);
            } else if (pcore_value_function(css, len, i, "color-mix", 9U,
                    &open) &&
                    pcore_value_function_close(css, len, open, &close)) {
                converted = pcore_value_color_mix(css, open + 1U, close,
                        replacement, sizeof(replacement), &replacement_len);
            } else if (css[i] == '#' &&
                    pcore_value_rewrite_hex_alpha(css, len, i, replacement,
                            sizeof(replacement), &replacement_len, &close)) {
                converted = 1;
            } else if (pcore_value_at_decl_start(css, i) &&
                    pcore_value_rewrite_clip_path(css, len, i, replacement,
                            sizeof(replacement), &replacement_len, &close)) {
                converted = 1;
            } else if (pcore_value_ci_word(css, len, i, "flow-root", 9U)) {
                /* Map CSS Display 3 flow-root to block + overflow:hidden so
                 * containers like IANA #header establish a BFC around floats. */
                static const char bfc[] = "block;overflow:hidden";
                memcpy(replacement, bfc, sizeof(bfc));
                replacement_len = (unsigned int) (sizeof(bfc) - 1);
                close = i + 8U;
                converted = 1;
            } else if (pcore_value_at_decl_start(css, i) &&
                    pcore_value_rewrite_legacy_flex(css, len, i, replacement,
                            sizeof(replacement), &replacement_len, &close)) {
                converted = 1;
            } else if (pcore_value_at_decl_start(css, i) &&
                    pcore_value_rewrite_logical(css, len, i, replacement,
                            sizeof(replacement), &replacement_len, &close)) {
                converted = 1;
            } else if (pcore_value_at_decl_start(css, i) &&
                    pcore_value_rewrite_line_clamp(css, len, i, replacement,
                            sizeof(replacement), &replacement_len, &close)) {
                converted = 1;
            } else if (keyframes_depth == 0U &&
                    pcore_value_at_decl_start(css, i) &&
                    pcore_value_rewrite_transform(css, len, i, replacement,
                            sizeof(replacement), &replacement_len, &close)) {
                converted = 1;
            } else if (pcore_value_at_decl_start(css, i) &&
                    pcore_value_rewrite_grid(css, len, i, replacement,
                            sizeof(replacement), &replacement_len, &close)) {
                converted = 1;
            } else if (pcore_value_at_decl_start(css, i) &&
                    pcore_value_rewrite_bg_size_slash(css, len, i, replacement,
                            sizeof(replacement), &replacement_len, &close)) {
                converted = 1;
            } else if (pcore_value_at_decl_start(css, i) &&
                    pcore_value_rewrite_visual_compat(css, len, i, replacement,
                            sizeof(replacement), &replacement_len, &close)) {
                converted = 1;
            } else if (pcore_value_at_decl_start(css, i) &&
                    pcore_value_ci_word(css, len, i, "gap", 3U)) {
                /* Map standalone CSS Box Alignment gap: <row> [<col>] into
                 * column-width:<row>;column-gap:<col> so both row-gap (Grid)
                 * and column-gap (Flex/Grid) survive libcss 3.11 cascade. */
                unsigned int p = i + 3U;
                while (p < len && pcore_value_space(css[p])) { p++; }
                if (p < len && css[p] == ':') {
                    unsigned int vstart = p + 1U;
                    unsigned int vend;
                    unsigned int first_end;
                    unsigned int second_start;
                    unsigned int depth = 0U;
                    char v1[128];
                    char v2[128];
                    unsigned int v1_len = 0U;
                    unsigned int v2_len = 0U;

                    while (vstart < len && pcore_value_space(css[vstart])) {
                        vstart++;
                    }
                    vend = vstart;
                    while (vend < len) {
                        if (css[vend] == '(') { depth++; }
                        else if (css[vend] == ')' && depth > 0U) { depth--; }
                        else if (depth == 0U && (css[vend] == ';' ||
                                css[vend] == '}' || css[vend] == '!')) {
                            break;
                        }
                        vend++;
                    }
                    while (vend > vstart && pcore_value_space(css[vend - 1U])) {
                        vend--;
                    }
                    if (vend > vstart) {
                        depth = 0U;
                        first_end = vstart;
                        while (first_end < vend) {
                            if (css[first_end] == '(') { depth++; }
                            else if (css[first_end] == ')' && depth > 0U) {
                                depth--;
                            } else if (depth == 0U &&
                                    pcore_value_space(css[first_end])) {
                                break;
                            }
                            first_end++;
                        }
                        second_start = first_end;
                        while (second_start < vend &&
                                pcore_value_space(css[second_start])) {
                            second_start++;
                        }
                        /* Evaluate calc() inside gap tokens when present. */
                        if (pcore_value_function(css, first_end, vstart,
                                "calc", 4U, &open) &&
                                pcore_value_function_close(css, first_end,
                                        open, &close)) {
                            if (!pcore_value_calc(css, open + 1U, close,
                                    v1, sizeof(v1), &v1_len)) {
                                v1_len = 0U;
                            }
                        }
                        if (v1_len == 0U && first_end - vstart < sizeof(v1)) {
                            v1_len = first_end - vstart;
                            memcpy(v1, css + vstart, v1_len);
                            v1[v1_len] = '\0';
                        }
                        if (second_start < vend) {
                            if (pcore_value_function(css, vend, second_start,
                                    "calc", 4U, &open) &&
                                    pcore_value_function_close(css, vend,
                                            open, &close)) {
                                if (!pcore_value_calc(css, open + 1U, close,
                                        v2, sizeof(v2), &v2_len)) {
                                    v2_len = 0U;
                                }
                            }
                            if (v2_len == 0U && vend - second_start < sizeof(v2)) {
                                v2_len = vend - second_start;
                                memcpy(v2, css + second_start, v2_len);
                                v2[v2_len] = '\0';
                            }
                        } else if (v1_len > 0U) {
                            memcpy(v2, v1, v1_len + 1U);
                            v2_len = v1_len;
                        }
                        if (v1_len > 0U && v2_len > 0U) {
                            int n = _snprintf(replacement,
                                    sizeof(replacement) - 1U,
                                    "column-width:%s;column-gap:%s", v1, v2);
                            if (n > 0 && (unsigned int) n < sizeof(replacement)) {
                                replacement[n] = '\0';
                                replacement_len = (unsigned int) n;
                                close = vend - 1U;
                                converted = 1;
                            }
                        }
                    }
                }
            } else if (pcore_value_ci_word(css, len, i, "mask-image", 10U)) {
                /* Map unprefixed mask-image: url(...) icons (e.g. Wikimedia
                 * Codex/Minerva UI icons) to background-image: url(...) with
                 * transparent background-color so libcss paints the vector
                 * asset instead of a solid fallback colour block. */
                unsigned int p = i + 10U;
                while (p < len && pcore_value_space(css[p])) { p++; }
                if (p < len && css[p] == ':') {
                    p++;
                    while (p < len && pcore_value_space(css[p])) { p++; }
                    if (pcore_value_function(css, len, p, "url", 3U, &open)) {
                        static const char bg_mask[] =
                                "background-color:transparent !important;"
                                "background-repeat:no-repeat;"
                                "background-position:center;"
                                "background-size:contain;"
                                "background-image:";
                        memcpy(replacement, bg_mask, sizeof(bg_mask));
                        replacement_len = (unsigned int) (sizeof(bg_mask) - 1);
                        close = p - 1U;
                        converted = 1;
                    }
                }
            } else if (css[i] == ',') {
                /* Drop trailing comma-separated linear-gradient(...) fallback
                 * layers (e.g. url("icon.svg"), linear-gradient(...)) that
                 * libcss 3.11 otherwise rejects as a whole background value. */
                unsigned int p = i + 1U;
                while (p < len && pcore_value_space(css[p])) { p++; }
                if (pcore_value_function(css, len, p, "linear-gradient", 15U,
                        &open) &&
                        pcore_value_function_close(css, len, open, &close)) {
                    replacement[0] = ' ';
                    replacement[1] = '\0';
                    replacement_len = 1U;
                    converted = 1;
                }
            }
            if (converted) {
                if (!pcore_value_append(&out, replacement, replacement_len)) {
                    free(out.data);
                    return NULL;
                }
                i = close + 1U;
                conversions++;
                continue;
            }
        }
        if (!pcore_value_append(&out, css + i, 1)) {
            free(out.data);
            return NULL;
        }
        i++;
    }

    if (conversions == 0) {
        free(out.data);
        return NULL;
    }
    *out_len = out.len;
    return out.data;
}
