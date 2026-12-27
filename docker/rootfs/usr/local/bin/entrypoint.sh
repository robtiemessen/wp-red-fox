#!/bin/sh
set -eu
umask 022

log() { echo "[entrypoint] $*" >&2; }
die() { log "ERROR: $*"; exit 1; }
bool() { case "$(echo "${1:-}" | tr A-Z a-z)" in 1|true|yes|on) return 0 ;; *) return 1 ;; esac; }
port() { case "$2" in ''|*[!0-9]*) die "$1 must be a port number, got '$2'" ;; esac
	[ "$2" -ge 1 ] && [ "$2" -le 65535 ] || die "$1 is out of range: $2"; }
# Values end up in config files, so refuse anything that could break out of a line.
plain() { case "$2" in *[\;\{\}\"\'\`\$\\]*|*"
"*) die "$1 contains characters that are not allowed: $2" ;; esac; }

[ "${1:-serve}" = serve ] || exec "$@"

# ---- settings --------------------------------------------------------------
HTTP_PORT=${HTTP_PORT:-80}
HTTPS_PORT=${HTTPS_PORT:-443}
HTTPS_PUBLIC_PORT=${HTTPS_PUBLIC_PORT:-$HTTPS_PORT}
SSL_MODE=${SSL_MODE:-off}
SSL_DOMAINS=$(echo "${SSL_DOMAINS:-}" | tr ',' ' ' | tr -s ' ' | sed 's/^ //; s/ $//')
# Names from the time when this image used nginx.
PAGE_CACHE=${PAGE_CACHE:-${NGINX_CACHE:-off}}
PAGE_CACHE_TTL=${PAGE_CACHE_TTL:-${NGINX_CACHE_TTL:-60}}
COMPRESSION=${COMPRESSION:-${NGINX_COMPRESSION:-on}}
WEB_THREADS=${WEB_THREADS:-${NGINX_WORKERS:-}}
case "$PAGE_CACHE_TTL" in *m) PAGE_CACHE_TTL=$((${PAGE_CACHE_TTL%m} * 60)) ;; *h) PAGE_CACHE_TTL=$((${PAGE_CACHE_TTL%h} * 3600)) ;; esac
PAGE_CACHE_TTL=${PAGE_CACHE_TTL%s}
case "$PAGE_CACHE_TTL" in ''|*[!0-9]*) die "PAGE_CACHE_TTL must be a number of seconds" ;; esac
[ "$WEB_THREADS" != auto ] || WEB_THREADS=
UPLOAD_MAX=${PHP_UPLOAD_MAX_FILESIZE:-64M}
port HTTP_PORT "$HTTP_PORT"; port HTTPS_PORT "$HTTPS_PORT"; port HTTPS_PUBLIC_PORT "$HTTPS_PUBLIC_PORT"
for v in SSL_DOMAINS UPLOAD_MAX; do eval "plain $v \"\$$v\""; done
for v in PHP_MEMORY_LIMIT PHP_MAX_EXECUTION_TIME PHP_MAX_INPUT_VARS PHP_DISPLAY_ERRORS PHP_ERROR_REPORTING PHP_TIMEZONE \
	PHP_FPM_PM PHP_FPM_MAX_CHILDREN PHP_FPM_START_SERVERS PHP_FPM_MIN_SPARE PHP_FPM_MAX_SPARE PHP_FPM_MAX_REQUESTS \
	WEB_THREADS SSL_CERT SSL_KEY SSL_HSTS_MAX_AGE WP_RED_FOX WP_RED_FOX_DISABLE WP_RED_FOX_LOG WP_OBJECT_CACHE_SIZE WP_RED_FOX_MEMO_SIZE \
	XDEBUG_MODE XDEBUG_CLIENT_HOST XDEBUG_CLIENT_PORT XDEBUG_START; do
	eval "plain $v \"\${$v:-}\""
done
case "$SSL_MODE" in off|custom|letsencrypt) ;; *) die "SSL_MODE must be off, custom or letsencrypt" ;; esac
[ "$HTTP_PORT" != "$HTTPS_PORT" ] || die "HTTP_PORT and HTTPS_PORT must differ"
# The web server does not run as root. Docker lets everyone use low ports, but not every setup does.
low=$(cat /proc/sys/net/ipv4/ip_unprivileged_port_start 2>/dev/null || echo 0)
for v in HTTP_PORT $([ "$SSL_MODE" = off ] || echo HTTPS_PORT); do
	eval "[ \"\$$v\" -ge $low ]" || die "$v must be $low or higher here (host networking?)"
done

# ---- WordPress files -------------------------------------------------------
cd /var/www/html
if [ ! -e index.php ] && [ ! -e wp-includes/version.php ]; then
	log "copying WordPress to /var/www/html"
	[ "$(stat -c %u .)" != 0 ] || chown www-data:www-data .
	set --
	# Never overwrite plugins and themes that are already there.
	for d in /usr/src/wordpress/wp-content/*/*/; do
		d=${d#/usr/src/wordpress/}; d=${d%/}
		[ ! -e "$d" ] || set -- "$@" --exclude "./$d"
	done
	tar -C /usr/src/wordpress -cf - "$@" . | tar -xf -
fi
# Files with performance patches: swapped only when they are exactly what this image ships,
# so WordPress updates and own changes are left alone.
( cd /usr/local/share/wp/original && find . -type f ) | while read -r f; do
	[ -f "$f" ] || continue
	from=/usr/local/share/wp/original/$f to=/usr/src/wordpress/$f
	bool "${WP_PATCHES:-on}" || { from=$to; to=/usr/local/share/wp/original/$f; }
	! cmp -s "$f" "$from" || { cat "$to" > "$f.new" && chown www-data:www-data "$f.new" && mv -f "$f.new" "$f"; } ||
		log "could not update $f"
done
if [ ! -s wp-config.php ]; then
	awk '/put your unique phrase here/ {
			cmd = "head -c 48 /dev/urandom | base64 | tr -d \"\\n\""
			cmd | getline key; close(cmd)
			gsub("put your unique phrase here", key)
		} { print }' /usr/local/share/wp/wp-config-docker.php > wp-config.php
	chown www-data:www-data wp-config.php 2>/dev/null || true
	chmod 640 wp-config.php 2>/dev/null || true
fi

# ---- shared cache ----------------------------------------------------------
# One memory-mapped file for all PHP processes. Emptied at every start: the database may
# have changed in the meantime.
CACHE_FILE=/var/cache/wp-red-fox/cache.bin
mkdir -p "${CACHE_FILE%/*}"
rm -f "$CACHE_FILE" /run/php-fpm.sock
chown www-data:www-data "${CACHE_FILE%/*}"
dropin=wp-content/object-cache.php
ours() { [ -f "$dropin" ] && grep -qE 'Plugin Name: wp_(native|red_fox) object cache' "$dropin"; }
if bool "${WP_OBJECT_CACHE:-on}"; then
	if [ ! -e "$dropin" ] || ours; then
		if ! cmp -s /usr/local/share/wp/object-cache.php "$dropin"; then
			cp /usr/local/share/wp/object-cache.php "$dropin" && chown www-data:www-data "$dropin" ||
				log "could not write $dropin, continuing without object cache"
		fi
	else
		log "$dropin belongs to a plugin; leaving it in charge of the object cache"
	fi
elif ours; then
	rm -f "$dropin"
fi

# ---- folders without PHP ---------------------------------------------------
# PHP refuses to run anything from here, under any name. Files on their way in are kept in a
# folder of their own, so that they are covered as well.
mkdir -p /tmp/php-uploads
chown www-data:www-data /tmp/php-uploads
chmod 700 /tmp/php-uploads
NO_PHP= DENY=
case "${NO_PHP_DIRS=wp-content/uploads}" in ''|off|none) ;; *)
	plain NO_PHP_DIRS "$NO_PHP_DIRS"
	NO_PHP=/tmp/php-uploads
	for d in $(echo "$NO_PHP_DIRS" | tr ',' ' '); do
		case "$d" in
			*[:*]*) die "NO_PHP_DIRS: unexpected character in $d" ;;
			/*) NO_PHP="$NO_PHP:$d" ;;
			*) NO_PHP="$NO_PHP:/var/www/html/$d"; d=${d%/}; DENY="$DENY,/$d/*.php,/$d/*.phar,/$d/*.phtml" ;;
		esac
	done ;;
esac

# ---- PHP -------------------------------------------------------------------
{
	cat <<-EOF
	expose_php = Off
	memory_limit = ${PHP_MEMORY_LIMIT:-256M}
	upload_max_filesize = $UPLOAD_MAX
	post_max_size = $UPLOAD_MAX
	max_execution_time = ${PHP_MAX_EXECUTION_TIME:-60}
	max_input_vars = ${PHP_MAX_INPUT_VARS:-3000}
	display_errors = ${PHP_DISPLAY_ERRORS:-Off}
	error_reporting = ${PHP_ERROR_REPORTING:-E_ALL & ~E_DEPRECATED}
	log_errors = On
	date.timezone = ${PHP_TIMEZONE:-UTC}
	opcache.memory_consumption = 192
	opcache.interned_strings_buffer = 16
	opcache.max_accelerated_files = 20000
	opcache.revalidate_freq = 2
	opcache.jit = disable
	extension = wp_red_fox
	wp_red_fox.mode = "${WP_RED_FOX:-on}"
	wp_red_fox.disable = "${WP_RED_FOX_DISABLE:-}"
	wp_red_fox.log = "${WP_RED_FOX_LOG:-0}"
	wp_red_fox.cache_file = "$CACHE_FILE"
	wp_red_fox.cache_size = "${WP_OBJECT_CACHE_SIZE:-64M}"
	upload_tmp_dir = /tmp/php-uploads
	wp_red_fox.no_php = "$NO_PHP"
	wp_red_fox.memo_size = "${WP_RED_FOX_MEMO_SIZE:-8M}"
	EOF
	if bool "$PAGE_CACHE"; then echo "auto_prepend_file = /usr/local/share/wp/page-cache.php"; fi
	if [ "${XDEBUG_MODE:-off}" != off ]; then
		log "Xdebug enabled (mode ${XDEBUG_MODE}); do not use this in production"
		cat <<-EOF
		zend_extension = xdebug
		xdebug.mode = "$XDEBUG_MODE"
		xdebug.client_host = "${XDEBUG_CLIENT_HOST:-host.docker.internal}"
		xdebug.client_port = ${XDEBUG_CLIENT_PORT:-9003}
		xdebug.start_with_request = "${XDEBUG_START:-trigger}"
		xdebug.output_dir = /tmp
		EOF
	fi
} > /usr/local/etc/php/conf.d/zz-env.ini

cat > /usr/local/etc/php-fpm.conf <<EOF
[global]
error_log = /proc/self/fd/2
log_limit = 8192
daemonize = no
[www]
user = www-data
group = www-data
listen = /run/php-fpm.sock
listen.owner = www-data
listen.group = www-data
pm = ${PHP_FPM_PM:-dynamic}
pm.max_children = ${PHP_FPM_MAX_CHILDREN:-10}
pm.start_servers = ${PHP_FPM_START_SERVERS:-2}
pm.min_spare_servers = ${PHP_FPM_MIN_SPARE:-1}
pm.max_spare_servers = ${PHP_FPM_MAX_SPARE:-3}
pm.max_requests = ${PHP_FPM_MAX_REQUESTS:-1000}
ping.path = /fpm-ping
clear_env = no
catch_workers_output = yes
decorate_workers_output = no
EOF

# ---- web server ------------------------------------------------------------
# Springbok serves the files and passes everything else to PHP. It gets its own user and only
# the settings below, so it knows no passwords and cannot change WordPress.
onoff() { if bool "$1"; then echo true; else echo false; fi; }
web() { web_env="$web_env
$1"; }
web_env="ROOT=/var/www/html
LIVE=true
PROXY=fastcgi://unix:/run/php-fpm.sock
PROXY_TIMEOUT=$((${PHP_MAX_EXECUTION_TIME:-60} + 30))
DENY=/wp-config.php,/wp-content/debug.log,/readme.html,/license.txt$DENY
CACHE_CONTROL=public, max-age=2592000
CACHE_MAX_TOTAL=134217728
HTTP_PORT=$HTTP_PORT
HTTPS_PORT=$HTTPS_PORT
HTTPS_PUBLIC_PORT=$HTTPS_PUBLIC_PORT
HTTPS_REDIRECT=$(onoff "${SSL_REDIRECT:-true}")
COMPRESS=$(onoff "$COMPRESSION")
PROXY_COMPRESS=$(onoff "$COMPRESSION")"
[ -z "$WEB_THREADS" ] || web "THREADS=$WEB_THREADS"
# Without TLS here there is usually something in front that has it, and says so in X-Forwarded-Proto.
web "PROXY_TRUST_FORWARDED=$(onoff "${TRUST_PROXY:-$([ "$SSL_MODE" = off ] && echo on || echo off)}")"
if [ -n "${SSL_HSTS_MAX_AGE:-}" ]; then web "HSTS=max-age=$SSL_HSTS_MAX_AGE"; else web "HSTS=off"; fi

export WRF_PAGE_TTL="$PAGE_CACHE_TTL" WRF_PAGE_GZIP=
if bool "$COMPRESSION"; then WRF_PAGE_GZIP=1; fi

mkdir -p /run/springbok
chown springbok /run/springbok
chmod 700 /run/springbok
CERTS=0
case "$SSL_MODE" in
custom)
	SSL_CERT=${SSL_CERT:-/certs/tls.crt}; SSL_KEY=${SSL_KEY:-/certs/tls.key}
	[ -r "$SSL_CERT" ] || die "certificate not found: $SSL_CERT (set SSL_CERT)"
	[ -r "$SSL_KEY" ] || die "private key not found: $SSL_KEY (set SSL_KEY)"
	CERTS=1
	;;
letsencrypt)
	[ -n "$SSL_DOMAINS" ] || die "SSL_MODE=letsencrypt needs SSL_DOMAINS"
	[ -n "${SSL_EMAIL:-}" ] || die "SSL_MODE=letsencrypt needs SSL_EMAIL"
	plain SSL_EMAIL "$SSL_EMAIL"
	bool "${SSL_ACCEPT_TOS:-}" || die "set SSL_ACCEPT_TOS=true to accept the Let's Encrypt terms (https://letsencrypt.org/repository/)"
	if [ -n "${SSL_DNS_PROVIDER:-}" ]; then
		CERTS=1
		mkdir -p /ssl/live
		SSL_CERT=/ssl/live/tls.crt; SSL_KEY=/ssl/live/tls.key
		if [ ! -s "$SSL_CERT" ]; then
			# Something to start with until the real one is there.
			openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -days 7 \
				-subj "/CN=${SSL_DOMAINS%% *}" -keyout "$SSL_KEY" -out "$SSL_CERT" 2>/dev/null
			chmod 600 "$SSL_KEY"
		fi
	else
		case "$SSL_DOMAINS" in *\**) die "a wildcard in SSL_DOMAINS needs SSL_DNS_PROVIDER" ;; esac
		mkdir -p /ssl/springbok
		chown -R springbok /ssl/springbok
		chmod 700 /ssl/springbok
		web "DOMAIN=$(echo "$SSL_DOMAINS" | tr ' ' ',')"
		web "ACME_EMAIL=$SSL_EMAIL"
		web "ACME_CACHE=/ssl/springbok"
		web "ACME_STAGING=$(onoff "${SSL_STAGING:-}")"
		[ -z "${SSL_ACME_SERVER:-}" ] || web "ACME_DIRECTORY=$SSL_ACME_SERVER"
		[ -z "${SSL_ACME_CA_FILE:-}" ] || web "ACME_CA_FILE=$SSL_ACME_CA_FILE"
	fi
	;;
esac
export SSL_DOMAINS SSL_CERT SSL_KEY
if [ $CERTS = 1 ]; then
	certs.sh install || die "cannot use $SSL_CERT and $SSL_KEY"
	web "TLS_CERT=/run/springbok/tls.crt"
	web "TLS_KEY=/run/springbok/tls.key"
fi

php-fpm -t 2>/dev/null || php-fpm -t

# Created by www-data, so that a later "docker exec" as root cannot become its owner.
su -s /bin/sh www-data -c 'exec php -r "exit( wp_red_fox_cache_stats() ? 0 : 1 );"' ||
	log "shared cache not available, continuing without it"

# ---- first run -------------------------------------------------------------
# As www-data, so that uploads and language files get the right owner.
su -s /bin/sh -p www-data -c 'exec php -d memory_limit=512M /usr/local/share/wp/setup.php' || die "setup failed"
# PHP can read its environment; the web server has no business knowing this one.
unset WORDPRESS_ADMIN_PASSWORD WORDPRESS_ADMIN_PASSWORD_FILE

# ---- run -------------------------------------------------------------------
pids= fpm= web=
stop() { trap - TERM INT QUIT; [ -z "$pids" ] || { kill -QUIT "$fpm"; kill "$web"; } 2>/dev/null || true; wait; exit "${1:-0}"; }
trap 'log "stopping"; stop 0' TERM INT QUIT
php-fpm -F & fpm=$!; pids="$fpm"
i=0
until [ -S /run/php-fpm.sock ] || [ $i -ge 50 ]; do i=$((i + 1)); sleep 0.1; done
# One argument per line, as values may contain spaces.
( IFS='
'; set -f; set -- $web_env; unset IFS
	exec su -s /bin/sh springbok -c 'exec env -i "$@" /usr/local/bin/springbok' sh "$@" ) & web=$!; pids="$fpm $web"
echo "$web" > /run/springbok.pid
[ $CERTS = 0 ] || { certs.sh watch & }
log "ready: http :$HTTP_PORT$([ "$SSL_MODE" = off ] || echo ", https :$HTTPS_PORT ($SSL_MODE)")"
while kill -0 "$fpm" 2>/dev/null && kill -0 "$web" 2>/dev/null; do sleep 2 & wait $! || true; done
log "a service stopped unexpectedly"
stop 1
