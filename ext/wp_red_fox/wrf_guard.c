/*
 * Refuses to run PHP code from folders that visitors can upload to, whatever the file is called
 * and however it is reached: requested, included by a plugin, or through a link or a wrapper.
 * Reading such files stays possible; code that is read and passed to eval() is not covered.
 */
#ifdef HAVE_CONFIG_H
# include "config.h"
#endif
#include "php.h"
#include "zend_exceptions.h"
#include <unistd.h>
#include "wrf_guard.h"

#define MAX_DIRS 16

static struct {
	int count;
	char *dir[MAX_DIRS];              /* as configured, without a slash at the end */
	char real[MAX_DIRS][MAXPATHLEN];  /* where it really is, if it is there; looked up per request */
} D;

void wrf_guard_config(const char *list)
{
	for (const char *p = list; p && *p && D.count < MAX_DIRS; ) {
		size_t n = strcspn(p, ":");
		size_t len = n;
		while (len > 1 && p[len - 1] == '/') len--;
		if (len > 1 && *p == '/') D.dir[D.count++] = strndup(p, len);
		p += n + (p[n] == ':');
	}
}

void wrf_guard_shutdown(void)
{
	while (D.count) free(D.dir[--D.count]);
}

void wrf_guard_rinit(void)
{
	for (int i = 0; i < D.count; i++) {
		if (!tsrm_realpath(D.dir[i], D.real[i])) *D.real[i] = 0;
	}
}

/* Ignores case, because some shared folders do so too. */
static bool below(const char *path, const char *dir)
{
	size_t n = strlen(dir);
	return n && !strncasecmp(path, dir, n) && (path[n] == '/' || !path[n]);
}

static bool guarded(const char *path)
{
	for (int i = 0; i < D.count; i++) {
		if (below(path, D.dir[i]) || below(path, D.real[i])) return true;
	}
	return false;
}

static bool starts(const char *s, const char *with)
{
	return !strncasecmp(s, with, strlen(with));
}

static bool refuse(zend_string *name)
{
	const char *path = ZSTR_VAL(name);
	char real[MAXPATHLEN];

	const char *colon = strstr(path, "://");
	if (colon && starts(path, "phar://")) {
		/* phar:///dir/archive.jpg/file.php: find the archive. */
		char part[MAXPATHLEN];
		if (strlcpy(part, colon + 3, sizeof(part)) >= sizeof(part)) return true;
		for (char *slash; !tsrm_realpath(part, real); *slash = 0) {
			slash = strrchr(part, '/');
			if (!slash || slash == part) return false;
		}
		return guarded(real);
	}
	if (colon && starts(path, "file://")) {
		return !tsrm_realpath(colon + 3, real) || guarded(real);
	}
	/* These can wrap any other file. Wrappers made by plugins are their own business. */
	if (colon && (starts(path, "php://") || starts(path, "compress.") || starts(path, "zip://"))) return true;
	if (colon) return false;

	/* A link inside such a folder may lead out of it. */
	if (*path == '/' && !strstr(path, "/../") && guarded(path)) return true;
	zend_string *found = zend_resolve_path(name);
	if (!found) return !access(path, F_OK); /* there, but nobody can tell where */
	bool yes = guarded(ZSTR_VAL(found));
	zend_string_release(found);
	return yes;
}

bool wrf_guard_refuses(zend_file_handle *fh, int type)
{
	if (!D.count) return false;
	zend_string *name = fh->opened_path ? fh->opened_path : fh->filename;
	if (!name || !refuse(name)) return false;
	/* Always logged, also when the plugin hides its warnings. */
	char *line;
	spprintf(&line, 0, "wp_red_fox: refused to run PHP code from %s", ZSTR_VAL(name));
	php_log_err(line);
	efree(line);
	if (type == ZEND_REQUIRE || type == ZEND_REQUIRE_ONCE) {
		zend_throw_error(NULL, "Running PHP code from %s is not allowed", ZSTR_VAL(name));
	} else {
		zend_error(E_WARNING, "Running PHP code from %s is not allowed", ZSTR_VAL(name));
	}
	return true;
}
