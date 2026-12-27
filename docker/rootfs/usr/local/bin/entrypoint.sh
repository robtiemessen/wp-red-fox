#!/bin/sh
set -eu

log() { echo "[entrypoint] $*" >&2; }
die() { log "ERROR: $*"; exit 1; }
bool() { case "$(echo "${1:-}" | tr A-Z a-z)" in 1|true|yes|on) return 0 ;; *) return 1 ;; esac; }
port() { case "$2" in ''|*[!0-9]*) die "$1 must be a port number, got '$2'" ;; esac
	[ "$2" -ge 1 ] && [ "$2" -le 65535 ] || die "$1 is out of range: $2"
	[ "$2" -ne 9180 ] || die "$1: port 9180 is used internally"; }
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
SERVER_NAME=${SERVER_NAME:-${SSL_DOMAINS:-_}}
UPLOAD_MAX=${PHP_UPLOAD_MAX_FILESIZE:-64M}
port HTTP_PORT "$HTTP_PORT"; port HTTPS_PORT "$HTTPS_PORT"; port HTTPS_PUBLIC_PORT "$HTTPS_PUBLIC_PORT"
for v in SERVER_NAME SSL_DOMAINS UPLOAD_MAX; do eval "plain $v \"\$$v\""; done
for v in PHP_MEMORY_LIMIT PHP_MAX_EXECUTION_TIME PHP_MAX_INPUT_VARS PHP_DISPLAY_ERRORS PHP_ERROR_REPORTING PHP_TIMEZONE \
	PHP_FPM_PM PHP_FPM_MAX_CHILDREN PHP_FPM_START_SERVERS PHP_FPM_MIN_SPARE PHP_FPM_MAX_SPARE PHP_FPM_MAX_REQUESTS \
	NGINX_LOG_LEVEL NGINX_WORKERS NGINX_CACHE_TTL SSL_CERT SSL_KEY SSL_HSTS_MAX_AGE WP_RED_FOX WP_RED_FOX_DISABLE WP_RED_FOX_LOG WP_OBJECT_CACHE_SIZE WP_RED_FOX_MEMO_SIZE \
	XDEBUG_MODE XDEBUG_CLIENT_HOST XDEBUG_CLIENT_PORT XDEBUG_START; do
	eval "plain $v \"\${$v:-}\""
done
case "$SSL_MODE" in off|custom|letsencrypt) ;; *) die "SSL_MODE must be off, custom or letsencrypt" ;; esac
[ "$SSL_MODE" = off ] || [ "$HTTP_PORT" != "$HTTPS_PORT" ] || die "HTTP_PORT and HTTPS_PORT must differ"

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
rm -f "$CACHE_FILE"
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
	wp_red_fox.memo_size = "${WP_RED_FOX_MEMO_SIZE:-8M}"
	EOF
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

# ---- TLS -------------------------------------------------------------------
LIVE=/ssl/live
if [ "$SSL_MODE" != off ]; then
	mkdir -p "$LIVE" /ssl/webroot
	case "$SSL_MODE" in
	custom)
		SSL_CERT=${SSL_CERT:-/certs/tls.crt}; SSL_KEY=${SSL_KEY:-/certs/tls.key}
		[ -r "$SSL_CERT" ] || die "certificate not found: $SSL_CERT (set SSL_CERT)"
		[ -r "$SSL_KEY" ] || die "private key not found: $SSL_KEY (set SSL_KEY)"
		[ "$(openssl x509 -in "$SSL_CERT" -noout -pubkey)" = "$(openssl pkey -in "$SSL_KEY" -pubout)" ] ||
			die "SSL_CERT and SSL_KEY do not belong together"
		;;
	letsencrypt)
		[ -n "$SSL_DOMAINS" ] || die "SSL_MODE=letsencrypt needs SSL_DOMAINS"
		[ -n "${SSL_EMAIL:-}" ] || die "SSL_MODE=letsencrypt needs SSL_EMAIL"
		bool "${SSL_ACCEPT_TOS:-}" || die "set SSL_ACCEPT_TOS=true to accept the Let's Encrypt terms (https://letsencrypt.org/repository/)"
		SSL_CERT=$LIVE/tls.crt; SSL_KEY=$LIVE/tls.key
		if [ ! -s "$SSL_CERT" ]; then
			# nginx has to be up to answer the challenge, so start with a throwaway certificate.
			openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -days 7 \
				-subj "/CN=${SSL_DOMAINS%% *}" -keyout "$SSL_KEY" -out "$SSL_CERT" 2>/dev/null
			chmod 600 "$SSL_KEY"
		fi
		;;
	esac
fi
export SSL_DOMAINS SSL_CERT SSL_KEY

# ---- nginx -----------------------------------------------------------------
CACHE_ON=0
if bool "${NGINX_CACHE:-off}"; then CACHE_ON=1; fi
[ "$HTTPS_PUBLIC_PORT" = 443 ] && suffix= || suffix=":$HTTPS_PUBLIC_PORT"

COMPRESS=0
if bool "${NGINX_COMPRESSION:-on}"; then COMPRESS=1; fi
TEXT_TYPES="text/css text/plain text/xml text/javascript application/javascript application/json application/ld+json application/manifest+json application/rss+xml application/atom+xml application/xml application/wasm application/vnd.ms-fontobject font/ttf font/otf image/svg+xml image/x-icon"
HSTS=
[ -z "${SSL_HSTS_MAX_AGE:-}" ] || HSTS="add_header Strict-Transport-Security \"max-age=$SSL_HSTS_MAX_AGE\" always;"

# add_header in a location replaces those of the server, hence \$1 (the HSTS line of an HTTPS server).
site() { cat <<EOF
		location = /favicon.ico { try_files \$uri /index.php?\$args; access_log off; log_not_found off; }
		location ~ /\.(?!well-known) { deny all; }
		location ~* ^/(wp-config\.php|wp-content/debug\.log|readme\.html|license\.txt)$ { deny all; }
		location ~* ^/wp-content/uploads/.*\.(php|phar|phtml)$ { deny all; }
EOF
[ $COMPRESS = 0 ] || cat <<EOF
		# Text files: compressed once at a high level, then served from the cache. The copy is
		# checked against the file every few seconds.
		location ~* \.(css|js|mjs|svg|ico|ttf|otf|eot|wasm)$ {
			expires 30d;
			access_log off;
			try_files \$uri /index.php?\$args;
			proxy_pass http://unix:/run/nginx-static.sock;
			proxy_set_header Accept-Encoding \$encoding;
			proxy_cache static;
			proxy_cache_key "\$encoding\$uri?\$args";
			proxy_cache_valid 200 5s;
			proxy_cache_revalidate on;
			proxy_cache_lock on;
			proxy_cache_use_stale updating;
			add_header Vary Accept-Encoding;
			$1
		}
EOF
cat <<EOF
		location ~* \.(css|js|mjs|gif|jpe?g|png|webp|avif|svg|ico|woff2?|ttf|otf|eot|mp4|webm|mp3|pdf)$ {
			expires 30d;
			access_log off;
			try_files \$uri /index.php?\$args;
		}
		location / { try_files \$uri \$uri/ /index.php?\$args; }
		location ~ \.php$ {
			try_files \$uri =404;
EOF
[ $CACHE_ON = 0 ] || cat <<EOF
			error_page 418 = @cached;
			if (\$skip_cache = 0) { return 418; }
			add_header X-Cache BYPASS always;
			$1
EOF
cat <<EOF
			include fastcgi_params;
			fastcgi_param SCRIPT_FILENAME \$document_root\$fastcgi_script_name;
			fastcgi_param HTTP_PROXY "";
			fastcgi_pass php;
			fastcgi_read_timeout ${PHP_TIMEOUT}s;
		}
EOF
[ $CACHE_ON = 0 ] || cat <<EOF
		# Pages are stored in compressed form, one copy per encoding.
		location @cached {
			proxy_pass http://pages\$request_uri;
			proxy_set_header Host \$http_host;
			proxy_set_header Accept-Encoding \$encoding;
			proxy_set_header X-Wrf-Addr \$remote_addr;
			proxy_set_header X-Wrf-Script \$fastcgi_script_name;
			proxy_set_header X-Wrf-Scheme \$scheme;
			proxy_set_header X-Wrf-Port \$server_port;
			proxy_set_header Proxy "";
			proxy_read_timeout ${PHP_TIMEOUT}s;
			proxy_cache pages;
			proxy_cache_key "\$scheme\$request_method\$http_host\$request_uri\$http_x_forwarded_proto\$encoding";
			proxy_cache_convert_head off;
			proxy_cache_valid 200 ${NGINX_CACHE_TTL:-60s};
			proxy_cache_lock on;
			proxy_cache_use_stale updating error timeout;
			add_header X-Cache \$upstream_cache_status always;
			add_header Vary Accept-Encoding always;
			$1
		}
EOF
return 0; }

PHP_TIMEOUT=$((${PHP_MAX_EXECUTION_TIME:-60} + 30))
{
	[ $COMPRESS = 0 ] || echo "load_module /usr/lib/nginx/modules/ngx_http_brotli_filter_module.so;"
	cat <<EOF
user www-data;
worker_processes ${NGINX_WORKERS:-auto};
pid /run/nginx.pid;
error_log /dev/stderr ${NGINX_LOG_LEVEL:-warn};
events { worker_connections 1024; }
http {
	include mime.types;
	default_type application/octet-stream;
	access_log /dev/stdout combined;
	sendfile on;
	tcp_nopush on;
	server_tokens off;
	client_max_body_size $UPLOAD_MAX;
	client_body_temp_path /tmp/nginx-body;
	fastcgi_temp_path /tmp/nginx-fastcgi;
	fastcgi_buffers 32 16k;
	fastcgi_buffer_size 32k;
	proxy_temp_path /tmp/nginx-proxy;
	proxy_http_version 1.1;
	proxy_buffers 32 16k;
	proxy_buffer_size 32k;
	upstream php { server unix:/run/php-fpm.sock; }
	server {
		listen 127.0.0.1:9180;
		access_log off;
		location = /fpm-ping { include fastcgi_params; fastcgi_param SCRIPT_NAME /fpm-ping; fastcgi_param SCRIPT_FILENAME /fpm-ping; fastcgi_pass php; }
		location / { return 404; }
	}
EOF
	if [ $COMPRESS = 1 ]; then
		cat <<EOF
	gzip on;
	gzip_comp_level 4;
	gzip_min_length 256;
	gzip_vary on;
	gzip_proxied any;
	gzip_types $TEXT_TYPES;
	brotli on;
	brotli_comp_level 4;
	brotli_min_length 256;
	brotli_types $TEXT_TYPES;
	map \$http_accept_encoding \$encoding {
		default "";
		"~*(^|,)\s*br\s*(,|\$|;\s*q=(1|0\.0*[1-9]))" br;
		"~*(^|,)\s*gzip\s*(,|\$|;\s*q=(1|0\.0*[1-9]))" gzip;
	}
	proxy_cache_path /var/cache/nginx/static levels=1:2 keys_zone=static:8m max_size=256m inactive=7d use_temp_path=off;
	server {
		listen unix:/run/nginx-static.sock;
		access_log off;
		root /var/www/html;
		gzip_vary off;
		gzip_comp_level 8;
		brotli_comp_level 9;
		brotli_window 1m;
	}
EOF
	else
		echo '	map "" $encoding { default ""; }'
	fi
	[ $CACHE_ON = 0 ] || cat <<EOF
	proxy_cache_path /var/cache/nginx/pages levels=1:2 keys_zone=pages:32m max_size=1g inactive=1h use_temp_path=off;
	map \$http_x_wrf_scheme \$wrf_https { default ""; https on; }
	upstream pages { server unix:/run/nginx-pages.sock; }
	server {
		listen unix:/run/nginx-pages.sock;
		access_log off;
		root /var/www/html;
		set_real_ip_from unix:;
		real_ip_header X-Wrf-Addr;
		gzip_vary off;
		location / {
			include fastcgi_params;
			fastcgi_param SCRIPT_NAME \$http_x_wrf_script;
			fastcgi_param SCRIPT_FILENAME \$document_root\$http_x_wrf_script;
			fastcgi_param DOCUMENT_URI \$http_x_wrf_script;
			fastcgi_param REQUEST_SCHEME \$http_x_wrf_scheme;
			fastcgi_param HTTPS \$wrf_https if_not_empty;
			fastcgi_param SERVER_PORT \$http_x_wrf_port;
			fastcgi_param HTTP_X_WRF_ADDR "";
			fastcgi_param HTTP_PROXY "";
			fastcgi_pass php;
			fastcgi_read_timeout ${PHP_TIMEOUT}s;
		}
	}
	map "\$request_method:\$request_uri" \$skip_uri {
		default 1;
		"~^(GET|HEAD):[^?]*$" 0;
		"~*^[A-Z]+:.*/(wp-admin|wp-json|wp-login\.php|wp-cron\.php|xmlrpc\.php|cart|checkout|my-account)" 1;
	}
	map \$http_cookie \$skip_cookie {
		default 0;
		"~*(wordpress_|wp-postpass|comment_author|woocommerce_|wp_woocommerce_session|PHPSESSID|edd_)" 1;
	}
	map "\$skip_uri\$skip_cookie\$http_authorization" \$skip_cache { default 1; "00" 0; }
EOF
	echo "	server {"
	echo "		listen $HTTP_PORT default_server;"
	echo "		listen [::]:$HTTP_PORT default_server;"
	echo "		server_name $SERVER_NAME;"
	echo "		root /var/www/html;"
	echo "		index index.php;"
	[ "$SSL_MODE" != letsencrypt ] || echo "		location ^~ /.well-known/acme-challenge/ { root /ssl/webroot; default_type text/plain; }"
	if [ "$SSL_MODE" != off ] && bool "${SSL_REDIRECT:-true}"; then
		echo "		location / { return 301 https://\$host$suffix\$request_uri; }"
	else
		site ""
	fi
	echo "	}"
	if [ "$SSL_MODE" != off ]; then
		cat <<EOF
	server {
		listen $HTTPS_PORT ssl default_server;
		listen [::]:$HTTPS_PORT ssl default_server;
		http2 on;
		server_name $SERVER_NAME;
		root /var/www/html;
		index index.php;
		ssl_certificate $SSL_CERT;
		ssl_certificate_key $SSL_KEY;
		ssl_protocols TLSv1.2 TLSv1.3;
		ssl_ciphers ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256:ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-RSA-AES256-GCM-SHA384:ECDHE-ECDSA-CHACHA20-POLY1305:ECDHE-RSA-CHACHA20-POLY1305;
		ssl_prefer_server_ciphers off;
		ssl_session_cache shared:tls:10m;
		ssl_session_timeout 1d;
EOF
		echo "		$HSTS"
		site "$HSTS"
		echo "	}"
	fi
	echo "}"
} > /etc/nginx/nginx.conf

mkdir -p /var/cache/nginx /tmp/nginx-body /tmp/nginx-fastcgi /tmp/nginx-proxy
chown www-data:www-data /var/cache/nginx /tmp/nginx-body /tmp/nginx-fastcgi /tmp/nginx-proxy
rm -f /run/nginx-static.sock /run/nginx-pages.sock # left behind when the container was killed
[ -c /dev/ipv6 ] || [ -e /proc/net/if_inet6 ] || sed -i '/listen \[::\]/d' /etc/nginx/nginx.conf
nginx -t -q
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
pids=
stop() { trap - TERM INT QUIT; [ -z "$pids" ] || kill -QUIT $pids 2>/dev/null || true; wait; exit "${1:-0}"; }
trap 'log "stopping"; stop 0' TERM INT QUIT
php-fpm -F & fpm=$!; pids="$fpm"
nginx -g 'daemon off;' & web=$!; pids="$fpm $web"
[ "$SSL_MODE" = off ] || { certs.sh & }
log "ready: http :$HTTP_PORT$([ "$SSL_MODE" = off ] || echo ", https :$HTTPS_PORT ($SSL_MODE)")"
while kill -0 "$fpm" 2>/dev/null && kill -0 "$web" 2>/dev/null; do sleep 2 & wait $! || true; done
log "a service stopped unexpectedly"
stop 1
