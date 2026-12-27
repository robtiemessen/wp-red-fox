#!/bin/sh
# Copies binaries, the libraries they link against and their data files into $1.
set -eu
dst=$1
extdir=$(php-config --extension-dir)

put() { # keep the path, resolve symlinks
	[ -e "$dst$1" ] && return 0
	mkdir -p "$dst$(dirname "$1")"
	cp -L "$1" "$dst$1"
}
bins="/usr/local/sbin/php-fpm /usr/local/bin/php /usr/sbin/nginx /usr/bin/lego /usr/bin/openssl /sbin/tini
	/usr/lib/nginx/modules/ngx_http_brotli_filter_module.so"
for f in $bins "$extdir"/*.so; do
	[ -e "$f" ] || { echo "missing $f" >&2; exit 1; }
	put "$f"
	# "Error relocating" is expected for PHP extensions: their symbols come from php itself.
	ldd "$f" 2>/dev/null | awk '$2 == "=>" && $3 ~ /^\// { print $3 } $1 ~ /^\// { print $1 }' | sort -u |
		while read -r lib; do put "$lib"; done
done

mkdir -p "$dst/etc/nginx" "$dst/etc/ssl/certs" "$dst/usr/local/etc/php/conf.d" "$dst/usr/local/etc/php-fpm.d" \
	"$dst/usr/src" "$dst/var/www/html" "$dst/var/log/nginx" "$dst/var/lib/nginx/tmp" "$dst/var/lib/nginx/logs" \
	"$dst/var/cache/nginx" "$dst/run" "$dst/ssl"
cp /etc/passwd /etc/group "$dst/etc/"
cp /etc/nginx/mime.types /etc/nginx/fastcgi_params "$dst/etc/nginx/"
# Browsers refuse JavaScript modules without the right type.
sed -i 's/\(application\/javascript *js\);/\1 mjs;/' "$dst/etc/nginx/mime.types"
grep -q 'js mjs;' "$dst/etc/nginx/mime.types"
cp -L /etc/ssl/certs/ca-certificates.crt "$dst/etc/ssl/certs/"
ln -s certs/ca-certificates.crt "$dst/etc/ssl/cert.pem"
cp -L /etc/ssl/openssl.cnf "$dst/etc/ssl/" 
[ ! -d /usr/share/icu ] || { mkdir -p "$dst/usr/share"; cp -r /usr/share/icu "$dst/usr/share/"; }
cp /usr/local/etc/php/php.ini-production "$dst/usr/local/etc/php/php.ini"
cp -a /usr/src/wordpress "$dst/usr/src/"
mkdir -p "$dst/usr/local/share/wp"
cp -a /usr/src/original "$dst/usr/local/share/wp/original"
chown www-data:www-data "$dst/var/www/html"
