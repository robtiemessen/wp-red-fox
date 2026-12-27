#ifndef WRF_CACHE_H
#define WRF_CACHE_H
#include "php.h"
#define WRF_CACHE_FE \
	ZEND_FE(wp_red_fox_cache_get, arginfo_cache_get) ZEND_FE(wp_red_fox_cache_set, arginfo_cache_set) \
	ZEND_FE(wp_red_fox_cache_delete, arginfo_cache_key) ZEND_FE(wp_red_fox_cache_incr, arginfo_cache_incr) \
	ZEND_FE(wp_red_fox_cache_flush, arginfo_cache_flush) ZEND_FE(wp_red_fox_cache_stats, arginfo_cache_stats) \
	ZEND_FE(wp_red_fox_cache_delete_prefix, arginfo_cache_prefix) \
	ZEND_FE(wp_red_fox_memo_get, arginfo_memo_get) ZEND_FE(wp_red_fox_memo_set, arginfo_memo_set)
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_cache_get, 0, 1, IS_MIXED, 0)
	ZEND_ARG_TYPE_INFO(0, key, IS_STRING, 0)
	ZEND_ARG_INFO_WITH_DEFAULT_VALUE(1, found, "null")
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_cache_set, 0, 2, _IS_BOOL, 0)
	ZEND_ARG_TYPE_INFO(0, key, IS_STRING, 0)
	ZEND_ARG_TYPE_INFO(0, value, IS_MIXED, 0)
	ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, ttl, IS_LONG, 0, "0")
	ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, mode, IS_LONG, 0, "0")
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_cache_key, 0, 1, _IS_BOOL, 0)
	ZEND_ARG_TYPE_INFO(0, key, IS_STRING, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_MASK_EX(arginfo_cache_incr, 0, 2, MAY_BE_LONG | MAY_BE_FALSE)
	ZEND_ARG_TYPE_INFO(0, key, IS_STRING, 0)
	ZEND_ARG_TYPE_INFO(0, by, IS_LONG, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_cache_flush, 0, 0, _IS_BOOL, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_MASK_EX(arginfo_cache_stats, 0, 0, MAY_BE_ARRAY | MAY_BE_FALSE)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_MASK_EX(arginfo_cache_prefix, 0, 1, MAY_BE_LONG | MAY_BE_FALSE)
	ZEND_ARG_TYPE_INFO(0, prefix, IS_STRING, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_memo_get, 0, 2, IS_MIXED, 0)
	ZEND_ARG_TYPE_INFO(0, kind, IS_STRING, 0)
	ZEND_ARG_TYPE_INFO(0, input, IS_STRING, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_memo_set, 0, 3, _IS_BOOL, 0)
	ZEND_ARG_TYPE_INFO(0, kind, IS_STRING, 0)
	ZEND_ARG_TYPE_INFO(0, input, IS_STRING, 0)
	ZEND_ARG_TYPE_INFO(0, result, IS_MIXED, 0)
ZEND_END_ARG_INFO()
PHP_FUNCTION(wp_red_fox_cache_delete_prefix);
PHP_FUNCTION(wp_red_fox_memo_get);
PHP_FUNCTION(wp_red_fox_memo_set);
PHP_FUNCTION(wp_red_fox_cache_get);
PHP_FUNCTION(wp_red_fox_cache_set);
PHP_FUNCTION(wp_red_fox_cache_delete);
PHP_FUNCTION(wp_red_fox_cache_incr);
PHP_FUNCTION(wp_red_fox_cache_flush);
PHP_FUNCTION(wp_red_fox_cache_stats);
/* Called from MINIT with the wp_red_fox.cache_* settings; mapping happens on first use. */
void wrf_cache_config(const char *path, zend_long size, zend_long memo_size);
void wrf_memo_rinit(void);
void wrf_cache_shutdown(void);
#endif
