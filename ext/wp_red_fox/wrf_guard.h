#ifndef WRF_GUARD_H
#define WRF_GUARD_H
#include "php.h"
/* A list of absolute paths, separated by colons. */
void wrf_guard_config(const char *list);
void wrf_guard_rinit(void);
void wrf_guard_shutdown(void);
/* True if this file must not run; the error has then been raised. */
bool wrf_guard_refuses(zend_file_handle *fh, int type);
#endif
