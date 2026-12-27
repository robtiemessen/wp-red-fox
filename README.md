<p align="center"><img src="assets/logo.svg" width="160" alt="WP Red Fox logo"></p>
<h1 align="center">WP Red Fox</h1>

WordPress 7.2 on PHP 8.6 (FastCGI/FPM) and nginx, in a BusyBox-based image, with `wp_red_fox`:
a PHP extension that runs some hot WordPress core functions in C and keeps a shared cache in a memory-mapped file.
PHP itself is compiled for WordPress, and the bundled WordPress has a few performance patches.

## Start

```bash
cp .env.example .env   # then edit it
docker compose up -d
```

Without Compose:

```bash
docker run -d -p 8080:8080 -e HTTP_PORT=8080 -e WORDPRESS_DB_HOST=... -v wp:/var/www/html -v ssl:/ssl ghcr.io/robtiemessen/wp-red-fox
```

The image is available for amd64 and arm64. To build it yourself: `docker compose up -d --build`, or `docker build -t wp-red-fox .`

## Settings

### WordPress
The names of the official `wordpress` image work here. Every `WORDPRESS_X` can also be given as
`WORDPRESS_X_FILE` (Docker secrets).

| Variable | Default | |
|---|---|---|
| `WORDPRESS_DB_HOST`, `_USER`, `_PASSWORD`, `_NAME` | `mysql`, –, –, `wordpress` | host may be `host:port` |
| `WORDPRESS_DB_CHARSET`, `WORDPRESS_DB_COLLATE`, `WORDPRESS_TABLE_PREFIX` | `utf8mb4`, –, `wp_` | |
| `WORDPRESS_AUTH_KEY`, `_SECURE_AUTH_KEY`, `_LOGGED_IN_KEY`, `_NONCE_KEY` and the four `_SALT`s | random, kept in `wp-config.php` | |
| `WORDPRESS_CONFIG_EXTRA` | | PHP code added to the configuration |
| `WORDPRESS_SITE_URL` | | full URL incl. port, e.g. `https://example.com` |
| `WORDPRESS_ADMIN_USER`, `_ADMIN_PASSWORD`, `_ADMIN_EMAIL` | | with the site URL: installs WordPress on first start. Leave out for the browser installer. Later changes do not alter an existing user. |
| `WORDPRESS_SITE_TITLE`, `WORDPRESS_LOCALE`, `WORDPRESS_SITE_PUBLIC` | `WordPress`, `en_US`, `true` | first install only |
| `WORDPRESS_CONST_<NAME>` | | defines any constant: `WORDPRESS_CONST_WP_MEMORY_LIMIT=300M` |
| `WORDPRESS_OPTION_<name>` | | sets any plain option **on every start**: `WORDPRESS_OPTION_timezone_string=Europe/Amsterdam` |
| `WORDPRESS_DB_WAIT` | `60` | seconds to wait for the database |

### Ports and TLS

| Variable | Default | |
|---|---|---|
| `HTTP_PORT`, `HTTPS_PORT` | `80`, `443` | ports nginx listens on in the container |
| `HTTPS_PUBLIC_PORT` | `HTTPS_PORT` | set when Docker publishes HTTPS on another port |
| `SERVER_NAME` | `SSL_DOMAINS` or any | |
| `SSL_MODE` | `off` | `off`, `letsencrypt`, `custom` |
| `SSL_REDIRECT`, `SSL_HSTS_MAX_AGE` | `true`, off | |
| `SSL_CERT`, `SSL_KEY` | `/certs/tls.crt`, `/certs/tls.key` | custom mode; replaced files are picked up within 5 minutes |
| `SSL_DOMAINS`, `SSL_EMAIL`, `SSL_ACCEPT_TOS=true` | | required for Let's Encrypt |
| `SSL_STAGING` | `false` | test against Let's Encrypt staging first |
| `SSL_DNS_PROVIDER` | | use a DNS challenge ([lego provider](https://go-acme.github.io/lego/dns/) plus its variables), also for wildcards |
| `SSL_ACME_SERVER`, `SSL_RENEW_DAYS` | Let's Encrypt, `30` | |

Without a DNS provider, port **80** of the domain must reach `HTTP_PORT`. Keep the `/ssl` volume: it holds
the account and certificates.

### Debugging

| Variable | Default | |
|---|---|---|
| `WORDPRESS_DEBUG`, `WORDPRESS_DEBUG_DISPLAY`, `WORDPRESS_SCRIPT_DEBUG`, `WORDPRESS_SAVEQUERIES` | `false` | |
| `WORDPRESS_DEBUG_LOG` | `stderr` | `stderr` = `docker logs`; `true` = `wp-content/debug.log`; or a path |
| `PHP_DISPLAY_ERRORS`, `PHP_ERROR_REPORTING` | `Off`, `E_ALL & ~E_DEPRECATED` | |
| `XDEBUG_MODE` | `off` | e.g. `debug`, `profile`. Also `XDEBUG_CLIENT_HOST`, `XDEBUG_CLIENT_PORT`, `XDEBUG_START`. Alpha release: the only one for PHP 8.6. |
| `NGINX_LOG_LEVEL` | `warn` | |
| `WP_RED_FOX_LOG` | `0` | log per request how much ran in C |

### PHP and nginx
`PHP_MEMORY_LIMIT` (256M), `PHP_UPLOAD_MAX_FILESIZE` (64M), `PHP_MAX_EXECUTION_TIME` (60), `PHP_MAX_INPUT_VARS` (3000),
`PHP_TIMEZONE` (UTC), `PHP_FPM_PM` (dynamic), `PHP_FPM_MAX_CHILDREN` (10), `PHP_FPM_START_SERVERS`, `PHP_FPM_MIN_SPARE`,
`PHP_FPM_MAX_SPARE`, `PHP_FPM_MAX_REQUESTS`, `NGINX_WORKERS` (auto).

`NGINX_CACHE=on` caches whole pages for anonymous visitors for `NGINX_CACHE_TTL` (60s). Edits show up for them after that
time. Logged-in users, carts, commenters and URLs with a query string are never cached.

### Performance

| Variable | Default | |
|---|---|---|
| `WP_OBJECT_CACHE` | `on` | WordPress' object cache in a memory-mapped file (see below) |
| `WP_OBJECT_CACHE_SIZE` | `64M` | size of that file; when full, the oldest entries go first |
| `WP_RED_FOX_MEMO_SIZE` | `8M` | per PHP worker: ready-made results of the patched functions; `0` switches this off |
| `WP_PATCHES` | `on` | `off` puts the original WordPress files back |
| `NGINX_COMPRESSION` | `on` | Brotli and gzip |

## What makes it faster

**PHP** is built without thread safety (FPM does not use threads) and optimized with a profile of real WordPress
requests. Its code runs from OPcache, which is shared memory already.

**Object cache.** `/var/cache/wp-red-fox/cache.bin` is mapped into every PHP process, web and command line alike, so
options, posts and query results are not fetched from the database again on every request. The container puts
`object-cache.php` in `wp-content`; if a plugin has its own there, that one stays. The cache is emptied at every start.
*It belongs to one container.* Switch it off when several containers use the same database, or when something
else writes to the database directly; otherwise pages can show old data. After an import, run
`docker exec <container> php -r 'require "wp-load.php"; wp_cache_flush();'`.

**Patches** ([performance.patch](docker/wordpress/performance.patch), 7 files). WordPress formats the same texts, parses the
same blocks and checks the same `theme.json` on every request. The patched functions remember results by their complete
input, and take the original path as soon as a plugin filters them. At every start only files that are exactly the original or
exactly the patched version are switched; updated or edited files are left alone. A WordPress update replaces them with
unpatched ones, which works, just slower. `wp core verify-checksums` and security scanners will report these 7 files.

**Compression.** CSS, JavaScript, SVG and fonts are compressed once at a high level and then served from nginx' cache, which
is checked against the file every 5 seconds. With `NGINX_CACHE=on` pages are stored compressed as well.

## The extension

| Variable | Default | |
|---|---|---|
| `WP_RED_FOX` | `on` | `off`, or `verify`: run C and PHP, use PHP's result, log any difference (slow) |
| `WP_RED_FOX_DISABLE` | | comma-separated function names to leave to PHP |

The extension hooks the first instruction of 15 core functions, so reflection, backtraces and
callbacks still see the PHP functions. The C code never calls PHP code: if a plugin has hooked in, or the input is
unusual, the original PHP body runs. A function is only taken over if its source matches WordPress 7.2 exactly, so after an
update changed functions simply run as PHP. It turns itself off with Xdebug, tracing extensions and the JIT.
`wp_red_fox_status()` returns what happened in the current request.

For a new WordPress version: compare the listed functions with the C code, then run
`php ext/wp_red_fox/gen-fingerprints.php <wordpress> > ext/wp_red_fox/fingerprints.h` and the tests.

For a new WordPress version the patch has to apply as well; the image build stops if it does not.

### Tests
`sh tests/ci.sh <image> <image of the build stage>` runs everything below plus a check of the finished image, with only Docker.
[GitHub Actions](.github/workflows/image.yml) does this on amd64 and arm64 for every change, and publishes the image if it passes.

`tests/fuzz.php <wordpress> <seed> <cases>` prints one line per case; the output with `wp_red_fox.mode=off` and `=on` must be
identical. `tests/behaviour.php <wordpress>` checks reflection, backtraces, exceptions, references and leaks.
Both need an installed WordPress.
`tests/patches.php` does the same for the patches: compare the output for the original and the patched files, twice, so that
the second run uses a filled cache. `tests/cache.php` tests the shared cache with several processes that get killed at random;
`tests/object-cache.php` compares the drop-in with WordPress' own cache.

## License

[GPL-2.0-or-later](LICENSE), like WordPress, because the patches and the C code are derived from it.
WP Red Fox is not affiliated with or endorsed by the WordPress Foundation.
