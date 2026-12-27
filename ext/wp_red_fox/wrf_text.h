/* Pure string helpers: no WordPress state, no user code. */
#ifndef WRF_TEXT_H
#define WRF_TEXT_H
#include "php.h"
bool wrf_has_special(const char *s, size_t n);          /* any of & < > " ' */
bool wrf_utf8_valid(const char *s, size_t n);
/* wp_kses_normalize_entities( $s, 'html' ); names = $allowedentitynames */
zend_string *wrf_normalize_entities(zend_string *in, HashTable *names);
zend_string *wrf_sanitize_key(zend_string *in);
bool wrf_is_serialized(zend_string *in, bool strict);
zend_string *wrf_utf8_uri_encode(zend_string *in, zend_long limit, bool ascii);
#endif
