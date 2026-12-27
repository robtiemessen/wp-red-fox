#!/bin/sh
# Compares images on the same content and database: tests/bench.sh <image> <image of the build stage> [official image]
# Takes about two minutes. Prints Markdown tables. Run it on an idle computer; everything it creates is removed again.
set -eu
image=$1 build=$2 official=${3:-wordpress:7.2-php8.6-apache}
net=wrf-bench-$$ pass=bench$$
all="official plain fox cached"
clean() { for n in db $all; do docker rm -fv $net-$n >/dev/null 2>&1 || true; done; docker network rm $net >/dev/null 2>&1 || true; }
trap clean EXIT; trap 'exit 1' INT TERM
docker network create $net >/dev/null
docker run -d --name $net-db --network $net -e MARIADB_ROOT_PASSWORD=$pass -e MARIADB_DATABASE=wp mariadb:lts >/dev/null
docker run --rm -i --network $net -e DB_HOST=$net-db -e DB_PASSWORD=$pass --entrypoint sh "$build" <<'X' >&2
cat > /usr/src/wordpress/wp-config.php <<'C'
<?php
define( 'DB_NAME', 'wp' ); define( 'DB_USER', 'root' ); define( 'DB_PASSWORD', getenv( 'DB_PASSWORD' ) ); define( 'DB_HOST', getenv( 'DB_HOST' ) );
define( 'DB_CHARSET', 'utf8mb4' ); define( 'DB_COLLATE', '' ); define( 'DISABLE_WP_CRON', true ); define( 'WP_HTTP_BLOCK_EXTERNAL', true );
define( 'WP_HOME', 'http://bench' ); define( 'WP_SITEURL', 'http://bench' );
$table_prefix = 'wp_';
defined( 'ABSPATH' ) || define( 'ABSPATH', __DIR__ . '/' );
require_once ABSPATH . 'wp-settings.php';
C
until php -r 'mysqli_report( MYSQLI_REPORT_OFF ); exit( @mysqli_connect( getenv( "DB_HOST" ), "root", getenv( "DB_PASSWORD" ), "wp" ) ? 0 : 1 );' 2>/dev/null; do sleep 1; done
php -d memory_limit=512M /build/seed.php /usr/src/wordpress
X
start() { name=$1; shift; docker run -d --name $net-$name --network $net -e WORDPRESS_DB_HOST=$net-db -e WORDPRESS_DB_USER=root -e WORDPRESS_DB_PASSWORD=$pass \
	-e WORDPRESS_DB_NAME=wp -e WORDPRESS_CONFIG_EXTRA="define('WP_HOME','http://bench');define('WP_SITEURL','http://bench');define('DISABLE_WP_CRON',true);define('WP_HTTP_BLOCK_EXTERNAL',true);" "$@" >/dev/null; }
start official "$official"
start plain -e WP_RED_FOX=off -e WP_PATCHES=off -e WP_OBJECT_CACHE=off "$image"
start fox "$image"
start cached -e PAGE_CACHE=on -e PAGE_CACHE_TTL=600 "$image"

docker run --rm -i --network $net -e N=$net --entrypoint sh "$build" <<'X'
apk add -q wrk
all="official plain fox cached"
h="Host: bench"
for n in $all; do
	i=0; until [ "$(curl -s -o /dev/null -w '%{http_code}' -H "$h" http://$N-$n/)" = 200 ] || [ $i = 60 ]; do i=$((i + 1)); sleep 1; done
	curl -s -o /dev/null -D - -H "$h" -b 'wordpress_test_cookie=WP Cookie check' -d 'log=admin&pwd=train&testcookie=1' http://$N-$n/wp-login.php |
		tr -d '\r' | sed -n 's/^set-cookie: \([^;]*\);.*/\1/Ip' | grep -v '=+\|=%20' | sort -u | paste -sd ';' - > /tmp/jar.$n
	[ "$(curl -s -o /dev/null -w '%{http_code}' -H "$h" -b "$(cat /tmp/jar.$n)" http://$N-$n/wp-admin/)" = 200 ] || { echo "login at $n failed"; exit 1; }
done
one() { # instance, path, cookie, count: times in ms
	i=0; while [ $i -lt $4 ]; do curl -s -o /dev/null -H "$h" -H 'Accept-Encoding: gzip, br' ${3:+-b "$3"} -w '%{http_code} %{time_starttransfer}\n' "http://$N-$1$2"; i=$((i + 1)); done |
		awk '$1 != 200 { print "status " $1 > "/dev/stderr" } { print $2 * 1000 }'; }
median() { sort -n "$1" | awk '{ a[NR] = $1 } END { m = a[int((NR + 1) / 2)]; if (m < 1) printf "%.2f", m; else printf "%.1f", m }'; }
cookie() { [ "$2" != admin ] || cat /tmp/jar.$1; }
row() { # name, path, admin
	for n in $all; do one $n "$2" "$(cookie $n $3)" 10 > /dev/null; : > /tmp/$n; done
	# In turns, so that a busy moment hits everyone.
	for r in 1 2 3 4; do for n in $all; do one $n "$2" "$(cookie $n $3)" 10 >> /tmp/$n; done; done
	echo "| $1 | $(for n in $all; do printf '%s | ' "$(median /tmp/$n)"; done)" | sed 's/ $//'
}
echo; echo "Time to the first byte, one visitor, median of 40 requests, in ms:"; echo
echo "| | official | ours, all off | ours | ours, page cache |"; echo "|---|---|---|---|---|"
row "Home page" / no; row "Single post" '/?p=5' no; row "Search" '/?s=quoted' no; row "REST API, posts" '/?rest_route=/wp/v2/posts' no
row "Login page" /wp-login.php no; row "Dashboard, logged in" /wp-admin/ admin; row "Post list, logged in" /wp-admin/edit.php admin
echo; echo "Requests per second, 8 at a time, best of 2 runs of 3 seconds:"; echo
echo "| | official | ours, all off | ours | ours, page cache |"; echo "|---|---|---|---|---|"
load() { printf '| %s |' "$1"; for n in $all; do
	for r in 1 2; do wrk -t2 -c8 -d3s -H "$h" -H 'Accept-Encoding: gzip, br' "http://$N-$n$2" | awk '/Non-2xx/ { print "errors " $0 > "/dev/stderr" } /Requests.sec/ { print $2 }'; done | sort -n | tail -1 | awk '{ printf " %d |", $1 }'
done; echo; }
load "Home page" /; load "jquery.min.js" /wp-includes/js/jquery/jquery.min.js; load "Small image" /wp-includes/images/w-logo-blue.png
echo; echo "Bytes sent:"; echo; echo "| | official | ours |"; echo "|---|---|---|"
for f in / /wp-includes/js/jquery/jquery.min.js /wp-includes/css/dist/block-library/style.min.css; do printf '| `%s` |' "$f"; for n in official fox; do printf ' %d |' "$(curl -s -o /dev/null -w '%{size_download}' -H "$h" -H 'Accept-Encoding: gzip, br' http://$N-$n$f)"; done; echo; done
X
echo; echo "Memory after the test:"; echo; echo "| official | ours, all off | ours | ours, page cache |"; echo "|---|---|---|---|"
printf '|'; for n in $all; do printf ' %s |' "$(docker stats --no-stream --format '{{.MemUsage}}' $net-$n | cut -d/ -f1 | tr -d ' ')"; done; echo
echo; echo "Compressed image: official $(docker image inspect -f '{{.Size}}' "$official" | awk '{ printf "%d MB", $1 / 1e6 }'), ours $(docker image inspect -f '{{.Size}}' "$image" | awk '{ printf "%d MB", $1 / 1e6 }')."
