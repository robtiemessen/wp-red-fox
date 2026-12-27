#!/bin/sh
# Runs the tests inside the "build" stage of the Dockerfile, against an empty database "wp":
#   docker build --target build -t wrf-build .
#   docker run --rm --network ... -e DB_HOST=... -e DB_PASSWORD=... -v "$PWD/tests:/t:ro" \
#     -v "$PWD/docker/rootfs/usr/local/share/wp/object-cache.php:/dropin.php:ro" wrf-build sh /t/run.sh
set -u
cd "$(mktemp -d)" || exit 1
cp -a /usr/src/wordpress patched && cp -a /usr/src/wordpress original && cp -a /usr/src/original/. original/ || exit 1
cat > patched/wp-config.php <<'X'
<?php
define( 'DB_NAME', 'wp' ); define( 'DB_USER', 'root' ); define( 'DB_PASSWORD', getenv( 'DB_PASSWORD' ) ); define( 'DB_HOST', getenv( 'DB_HOST' ) );
define( 'DB_CHARSET', 'utf8mb4' ); define( 'DB_COLLATE', '' ); define( 'DISABLE_WP_CRON', true ); define( 'WP_HTTP_BLOCK_EXTERNAL', true );
define( 'WP_HOME', 'http://localhost' ); define( 'WP_SITEURL', 'http://localhost' ); define( 'WP_CONTENT_URL', 'http://localhost/wp-content' );
$table_prefix = 'wp_';
defined( 'ABSPATH' ) || define( 'ABSPATH', __DIR__ . '/' );
require_once ABSPATH . 'wp-settings.php';
X
cp patched/wp-config.php original/
here=$PWD; x="php -d memory_limit=1G -d display_errors=0 -d extension=wp_red_fox"
oc="-d opcache.enable_cli=1 -d opcache.file_update_protection=0 -d opcache.jit=disable"
until php -r 'mysqli_report( MYSQLI_REPORT_OFF ); exit( @mysqli_connect( getenv( "DB_HOST" ), "root", getenv( "DB_PASSWORD" ), "wp" ) ? 0 : 1 );' 2>/dev/null; do
	n=$((${n:-0} + 1)); [ $n -lt 60 ] || { echo "no database"; exit 1; }; sleep 1; done
php -d memory_limit=512M /build/seed.php "$here/patched" || exit 1

result() { if [ "$1" = 0 ]; then echo "ok   $2"; else echo "FAIL $2"; echo "$2" >> failed; fi; }
same() { tail -n1 "$1" | grep -q '^counters' && cmp -s "$1" "$2"; r=$?; result $r "$3"; [ $r = 0 ] || diff "$1" "$2" | head -4 | cut -c1-300; }

fuzz() { # C functions against PHP, with and without OPcache
	$x -d wp_red_fox.mode=off /t/fuzz.php "$here/patched" $1 "${CASES:-60000}" > fuzz.$1.off 2>/dev/null
	$x /t/fuzz.php "$here/patched" $1 "${CASES:-60000}" > fuzz.$1.on 2>/dev/null
	$x $oc /t/fuzz.php "$here/patched" $1 "${CASES:-60000}" > fuzz.$1.oc 2>/dev/null
	same fuzz.$1.off fuzz.$1.on "fuzz, seed $1"; same fuzz.$1.off fuzz.$1.oc "fuzz with OPcache, seed $1"
}
patches() { # patched files against the original ones, with an empty and with a filled cache
	c="-d wp_red_fox.cache_file=$here/cache.$1"
	$x /t/patches.php "$here/original" $1 12000 > patch.$1.0 2>/dev/null
	for i in 1 2; do $x $c /t/patches.php "$here/patched" $1 12000 > patch.$1.$i 2>/dev/null; same patch.$1.0 patch.$1.$i "patches, seed $1, run $i"; done
}
other() {
	$x -d wp_red_fox.cache_file="$here/cache" -d wp_red_fox.cache_size=2M -d wp_red_fox.memo_size=1M /t/cache.php > cache.out 2>&1; r=$?; grep -v '^ok' cache.out; result $r "shared cache"
	for s in 1 2; do $x -d wp_red_fox.cache_file="$here/oc.$s" /t/object-cache.php "$here/original" /dropin.php $s; result $? "object cache, seed $s"; done
	php -d phar.readonly=0 /t/guard.php make "$here/guard" 2>&1
	for o in "" "$oc"; do $x -d phar.readonly=0 $o -d wp_red_fox.no_php="$here/guard/uploads:$here/guard/linked/" /t/guard.php run "$here/guard" > guard.out 2>&1; r=$?; grep -v '^ok' guard.out; result $r "no PHP from uploads${o:+, with OPcache}"; done
	for m in off on; do $x $oc -d wp_red_fox.mode=$m /t/behaviour.php "$here/patched" > b.$m; r=$?; grep -v '^ok' b.$m; result $r "behaviour, mode $m"; done
}
fuzz 1 & fuzz 2 & patches 1 & wait
patches 2 & other & wait
[ ! -e failed ] || { echo "$(wc -l < failed) failed"; exit 1; }
echo "all passed"
