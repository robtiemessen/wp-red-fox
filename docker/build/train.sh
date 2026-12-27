#!/bin/sh
# Runs the instrumented PHP build through ordinary WordPress traffic.
set -eu
php_dir=$1 wp=$2
export PHP_INI_SCAN_DIR=/nonexistent # the base image's ini files are for its own build
mkdir -p /run/mysqld /tmp/train
mariadb-install-db --user=root --datadir=/tmp/train/db --auth-root-authentication-method=normal >/dev/null
mariadbd --user=root --datadir=/tmp/train/db --socket=/run/mysqld/s --skip-networking & db=$!
until mariadb -S /run/mysqld/s -uroot -e 'create database if not exists wp' 2>/dev/null; do sleep 1; done
cp -a "$wp" /tmp/train/wp
cat > /tmp/train/wp/wp-config.php <<'X'
<?php
define( 'DB_NAME', 'wp' ); define( 'DB_USER', 'root' ); define( 'DB_PASSWORD', '' ); define( 'DB_HOST', 'localhost:/run/mysqld/s' );
define( 'DB_CHARSET', 'utf8mb4' ); define( 'DB_COLLATE', '' ); define( 'DISABLE_WP_CRON', true ); define( 'WP_HTTP_BLOCK_EXTERNAL', true );
define( 'WP_HOME', 'http://localhost:8099' ); define( 'WP_SITEURL', 'http://localhost:8099' );
$table_prefix = 'wp_';
defined( 'ABSPATH' ) || define( 'ABSPATH', __DIR__ . '/' );
require_once ABSPATH . 'wp-settings.php';
X
ini="-c /dev/null -d memory_limit=512M -d opcache.enable=1 -d opcache.jit=disable -d opcache.memory_consumption=192"
"$php_dir/sapi/cli/php" $ini /build/seed.php /tmp/train/wp
printf '[global]\nerror_log=/tmp/train/fpm.log\n[www]\nlisten=/tmp/train/fpm.sock\nlisten.mode=0666\nuser=www-data\ngroup=www-data\npm=static\npm.max_children=2\n' > /tmp/train/fpm.conf
chown -R www-data /tmp/train/wp
# Workers write their profile next to the object files.
chmod -R a+rwX "$php_dir"
"$php_dir/sapi/fpm/php-fpm" $ini -F -y /tmp/train/fpm.conf & fpm=$!
i=0; until [ -S /tmp/train/fpm.sock ]; do i=$((i + 1)); [ $i -lt 60 ] || { cat /tmp/train/fpm.log; exit 1; }; sleep 1; done
ROOT=/tmp/train/wp LIVE=true HTTP_PORT=8099 PROXY=fastcgi://unix:/tmp/train/fpm.sock PROXY_TIMEOUT=300 springbok & web=$!
i=0; until HTTP_PORT=8099 springbok healthcheck 2>/dev/null; do i=$((i + 1)); [ $i -lt 30 ] || exit 1; sleep 1; done
u=http://localhost:8099
curl -s -o /dev/null -c /tmp/train/jar -b 'wordpress_test_cookie=WP Cookie check' -d 'log=admin&pwd=train&testcookie=1' $u/wp-login.php
code=$(curl -s -o /dev/null -w '%{http_code}' -b /tmp/train/jar $u/wp-admin/)
[ "$code" = 200 ] || { echo "training login failed: $code"; exit 1; }
for i in 1 2 3 4 5 6; do
	for q in / '/?paged=2' '/?p=5' '/?p=6' '/?p=8' '/?p=9' '/?page_id=10' '/?s=quoted' '/?cat=1' '/?tag=a' '/?feed=rss2' '/?p=99999' /wp-login.php \
		'/?rest_route=/wp/v2/posts' '/?rest_route=/wp/v2/posts/5'; do
		[ "$(curl -s -o /dev/null -w '%{http_code}' "$u$q")" != 500 ] || { echo "training: $q failed"; exit 1; }
	done
done
for i in 1 2; do for q in '' edit.php 'post.php?post=5&action=edit' plugins.php options-general.php edit-comments.php upload.php 'admin-ajax.php?action=heartbeat'; do
	curl -s -o /dev/null -b /tmp/train/jar "$u/wp-admin/$q"
done; done
kill -QUIT $fpm; wait $fpm || true
kill $web; wait $web || true
kill $db; wait $db || true
echo "profiles written: $(find "$php_dir" -name '*.gcda' | wc -l)"
rm -rf /tmp/train
