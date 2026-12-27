#!/bin/sh
# Tests an image the way a user runs it: tests/ci.sh <image> <image of the build stage>
# Needs Docker only. Everything it creates is removed again.
set -eu
image=$1 build=$2 here=$(cd "$(dirname "$0")/.." && pwd)
net=wrf-ci-$$ pass=ci$$
clean() { docker rm -fv $net-db $net-http $net-https >/dev/null 2>&1 || true; docker network rm $net >/dev/null 2>&1 || true; }
trap clean EXIT; trap 'exit 1' INT TERM
docker network create $net >/dev/null
docker run -d --name $net-db --network $net -e MARIADB_ROOT_PASSWORD=$pass -e MARIADB_DATABASE=wp mariadb:lts >/dev/null

start() { name=$1; shift; docker run -d --name $net-$name --network $net -e WORDPRESS_DB_HOST=$net-db -e WORDPRESS_DB_USER=root \
	-e WORDPRESS_DB_PASSWORD=$pass -e WORDPRESS_DB_NAME=wp -e WORDPRESS_TABLE_PREFIX=${name}_ -e WORDPRESS_ADMIN_USER=admin \
	-e WORDPRESS_ADMIN_PASSWORD=$pass -e WORDPRESS_ADMIN_EMAIL=ci@example.test "$@" >/dev/null; }
docker run --rm --network $net -e DB_HOST=$net-db -e DB_PASSWORD=$pass -v "$here/tests:/t:ro" \
	-v "$here/docker/rootfs/usr/local/share/wp/object-cache.php:/dropin.php:ro" "$build" sh /t/run.sh

start http -e HTTP_PORT=8080 -e WORDPRESS_SITE_URL=http://$net-http:8080 -e NGINX_CACHE=on -e WP_RED_FOX=verify "$image"
# The key pair is made in the container, so that nothing has to be shared with the host.
start https -e HTTP_PORT=8080 -e HTTPS_PORT=8443 -e WORDPRESS_SITE_URL=https://$net-https:8443 -e SSL_MODE=custom -e SSL_CERT=/tmp/c -e SSL_KEY=/tmp/k --entrypoint sh "$image" \
	-c 'openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj /CN=ci -keyout /tmp/k -out /tmp/c 2>/dev/null; exec /sbin/tini -g -- entrypoint.sh serve'

docker run --rm -i --network $net -e N=$net -e P=$pass --entrypoint sh "$build" <<'X' || { docker logs $net-http 2>&1 | tail -30; docker logs $net-https 2>&1 | tail -30; exit 1; }
c="curl -sk -m 30"; bad=0
t() { if [ "$2" = "$3" ]; then echo "ok   $1"; else echo "FAIL $1: got [$2], want [$3]"; bad=1; fi; }
login() { $c -c /tmp/jar -b 'wordpress_test_cookie=WP Cookie check' -o /dev/null -w '%{http_code}' -d "log=admin&pwd=$P&testcookie=1" "$1/wp-login.php"; }
h=http://$N-http:8080 s=https://$N-https:8443
for u in $h $s; do i=0; until [ "$($c -o /dev/null -w '%{http_code}' $u/)" = 200 ] || [ $i = 60 ]; do i=$((i + 1)); sleep 1; done; done
t "http" "$($c -o /dev/null -w '%{http_code}' $h/)" 200
t "page cache" "$($c -o /dev/null -D - $h/ | grep -i x-cache | tr -d '\r')" "X-Cache: HIT"
t "login" "$(login $h)" 302
t "dashboard" "$($c -b /tmp/jar -o /dev/null -w '%{http_code}' $h/wp-admin/)" 200
t "rest api" "$($c "$h/?rest_route=/wp/v2/posts" | grep -c 'Hello world')" 1
js=wp-includes/js/jquery/jquery.min.js
t "brotli" "$($c -H 'Accept-Encoding: br' -o /dev/null -D - $h/$js | grep -i '^content-encoding' | tr -d '\r')" "Content-Encoding: br"
t "gzip content" "$($c --compressed -H 'Accept-Encoding: gzip' $h/$js | md5sum)" "$(md5sum < /usr/src/wordpress/$js)"
t "wp-config.php is blocked" "$($c -o /dev/null -w '%{http_code}' $h/wp-config.php)" 403
t "https" "$($c -o /dev/null -w '%{http_code} %{http_version}' $s/)" "200 2"
t "redirect to https" "$($c -o /dev/null -w '%{http_code}' http://$N-https:8080/)" 301
t "https login" "$(login $s)" 302
exit $bad
X
docker exec $net-http healthcheck.sh && echo "ok   health check"
for n in http https; do
	if docker logs $net-$n 2>&1 | grep -iE 'returned a different|PHP (Fatal|Warning)|shared cache not available'; then echo "FAIL log of $n"; exit 1; fi
done
docker exec $net-http php -r 'require "wp-load.php"; exit( wp_using_ext_object_cache() ? 0 : 1 );' && echo "ok   object cache in use"
