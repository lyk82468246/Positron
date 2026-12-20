#ifndef PCORE_CSS_VALUES_H
#define PCORE_CSS_VALUES_H

/* Returns non-zero if a @supports condition prelude (excluding "@supports")
 * tests a positive feature supported by Positron's CSS compat layer. */
int pcore_css_supports_condition_is_supported(const char *css,
        unsigned int start, unsigned int end);

/* Unwrap @layer / supported @supports blocks and flatten :is()/:where()
 * selector lists for libcss 3.11. Returns an allocated, NUL-terminated
 * replacement only when at least one construct was transformed. */
char *pcore_css_compat_structure(const char *css, unsigned int len,
        unsigned int *out_len);

/* Returns an allocated, NUL-terminated replacement only when at least one
 * supported modern value or logical property was converted. Caller owns it. */
char *pcore_css_compat_values(const char *css, unsigned int len,
        unsigned int *out_len);

#endif
