PHP_ARG_ENABLE([wp_red_fox], [whether to enable wp_red_fox], [AS_HELP_STRING([--enable-wp_red_fox], [Native fast paths for WordPress])], [yes])
if test "$PHP_WP_RED_FOX" != "no"; then
  PHP_NEW_EXTENSION(wp_red_fox, wp_red_fox.c wrf_text.c wrf_cache.c wrf_guard.c, $ext_shared,, -O3 -Wall -Wextra -Wno-unused-parameter -DZEND_ENABLE_STATIC_TSRMLS_CACHE=1)
fi
