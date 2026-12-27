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

start http -e HTTP_PORT=8080 -e WORDPRESS_SITE_URL=http://$net-http:8080 -e PAGE_CACHE=on -e "WORDPRESS_OPTION_permalink_structure=/%postname%/" -e WP_RED_FOX=verify "$image"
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
t "page cache" "$($c -o /dev/null -D - $h/ | grep -i x-cache | tr -d '\r')" "x-cache: HIT"
t "login" "$(login $h)" 302
t "dashboard" "$($c -b /tmp/jar -o /dev/null -w '%{http_code}' $h/wp-admin/)" 200
t "rest api" "$($c "$h/?rest_route=/wp/v2/posts" | grep -c 'Hello world')" 1
js=wp-includes/js/jquery/jquery.min.js
t "brotli" "$($c -H 'Accept-Encoding: br' -o /dev/null -D - $h/$js | grep -i '^content-encoding' | tr -d '\r')" "content-encoding: br"
t "gzip content" "$($c --compressed -H 'Accept-Encoding: gzip' $h/$js | md5sum)" "$(md5sum < /usr/src/wordpress/$js)"
t "wp-config.php is blocked" "$($c -o /dev/null -w '%{http_code}' $h/wp-config.php)" 403
x() { $c -o /dev/null -D - "$@" | tr -d '\r' | sed -n 's/^x-cache: //Ip'; }
t "cached page, packed" "$($c -H 'Accept-Encoding: gzip' -o /dev/null -D - $h/ | tr -d '\r' | grep -ciE '^(content-encoding: gzip|x-cache: hit|vary: accept-encoding)$')" 3
t "cached page, same content" "$($c --compressed -H 'Accept-Encoding: gzip' $h/ | md5sum)" "$($c $h/ | md5sum)"
t "no cache with a query" "$(x "$h/?a=1")" BYPASS
t "no cache when logged in" "$(x -b /tmp/jar $h/)" BYPASS
t "no cache for the login page" "$($c -c /dev/null -o /dev/null -D - $h/wp-login.php | grep -ci 'x-cache: hit')" 0
t "uncached page, packed" "$($c -H 'Accept-Encoding: br' -o /dev/null -D - "$h/?a=1" | tr -d '\r' | grep -ci '^content-encoding: br$')" 1
t "not cached: 404" "$(x $h/nope/; x $h/nope/)" "MISS
MISS"
t "https" "$($c -o /dev/null -w '%{http_code} %{http_version}' $s/)" "200 2"
t "redirect to https" "$($c -o /dev/null -w '%{http_code} %{redirect_url}' "http://$N-https:8080/a?b")" "308 https://$N-https:8443/a?b"
t "https login" "$(login $s)" 302
exit $bad
X
# Files that show up while the container runs. Nothing in uploads may run, and logs stay private.
docker exec $net-http sh -c 'mkdir -p wp-content/uploads/t wp-content/plugins/t && echo hello > wp-content/uploads/t/a.txt && echo private > wp-content/debug.log &&
	echo "<?php echo 6 * 7;" | tee wp-content/uploads/t/x.php > wp-content/plugins/t/x.php
	cp wp-content/uploads/t/x.php wp-content/uploads/t/photo.jpg
	echo "<?php echo var_export( @include \"../../uploads/t/photo.jpg\", true );" > wp-content/plugins/t/include.php'
docker run --rm -i --network $net -e N=$net -e P=$pass --entrypoint sh "$build" <<'X' || exit 1
bad=0; t() { got=$(curl -s -m 30 -w ' %{http_code}' "http://$N-http:8080/wp-content/$1" | tr -d '\n'); if [ "$got" = "$2" ]; then echo "ok   $1 [$2]"; else echo "FAIL $1: got [$got], want [$2]"; bad=1; fi; }
t uploads/t/a.txt "hello 200"
t plugins/t/x.php "42 200"
t uploads/t/x.php " 403"
t uploads/t/x.php/a.jpg " 403"
t uploads//t/X.PHP " 403"
t debug.log " 403"
t plugins/t/include.php "false 200"
# An administrator installs a plugin from a zip file, which goes through the uploads folder.
c="curl -s -m 60 -b /tmp/jar" a=http://$N-http:8080/wp-admin
curl -s -c /tmp/jar -b 'wordpress_test_cookie=WP Cookie check' -o /dev/null -d "log=admin&pwd=$P&testcookie=1" "http://$N-http:8080/wp-login.php"
php -r '$z = new ZipArchive; $z->open( "/tmp/fox-test.zip", ZipArchive::CREATE );
	$z->addFromString( "fox-test/fox-test.php", "<?php\n/* Plugin Name: Fox test */\nrequire __DIR__ . \"/part.php\";" );
	$z->addFromString( "fox-test/part.php", "<?php add_action( \"init\", fn() => header( \"X-Fox-Test: works\" ) );" );'
nonce=$($c "$a/plugin-install.php?tab=upload" | sed -n 's/.*name="_wpnonce" value="\([a-z0-9]*\)".*/\1/p' | head -1)
$c -F "_wpnonce=$nonce" -F pluginzip=@/tmp/fox-test.zip "$a/update.php?action=upload-plugin" > /tmp/installed
link=$(grep -o 'plugins.php?action=activate[^"]*' /tmp/installed | head -1 | sed 's/&amp;/\&/g; s/&#038;/\&/g')
$c -o /dev/null "$a/$link"
if curl -s -D - -o /dev/null "http://$N-http:8080/?fresh=1" | grep -qi 'X-Fox-Test: works'; then echo "ok   plugin installed and activated by an administrator"; else echo "FAIL plugin installation"; sed 's/<[^>]*>//g' /tmp/installed | grep -i 'plugin\|error' | head; bad=1; fi
exit $bad
X
docker exec $net-http healthcheck.sh && echo "ok   health check"
for n in http https; do
	if docker logs $net-$n 2>&1 | grep -iE 'returned a different|PHP (Fatal|Warning)|shared cache not available'; then echo "FAIL log of $n"; exit 1; fi
done
for n in http https; do
	u=$(docker exec $net-$n sh -c 'stat -c %U /proc/$(cat /run/springbok.pid)')
	e=$(docker exec -u springbok $net-$n sh -c 'tr "\0" "\n" < /proc/$(cat /run/springbok.pid)/environ')
	case "$u $e" in *PASSWORD*|*DB_*) bad=1 ;; "springbok "*LIVE=true*) bad=0 ;; *) bad=1 ;; esac
	[ $bad = 0 ] && echo "ok   web server of $n: own user, no passwords" || { echo "FAIL web server of $n: $u $e"; exit 1; }
done
docker exec $net-http php -r 'require "wp-load.php"; exit( wp_using_ext_object_cache() ? 0 : 1 );' && echo "ok   object cache in use"
