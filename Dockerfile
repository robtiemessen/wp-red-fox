# syntax=docker/dockerfile:1
ARG PHP_IMAGE=php:8.6.1-fpm-alpine3.24
ARG SPRINGBOK_IMAGE=ghcr.io/robtiemessen/springbok:latest

FROM ${SPRINGBOK_IMAGE} AS springbok

# ---- PHP, tuned for WordPress ---------------------------------------------
# Same source and options as the official image, but without thread safety (FPM does not
# use threads), with the WordPress extensions built in, and optimized by the compiler with
# a profile of real WordPress requests (PGO).
FROM ${PHP_IMAGE} AS php
RUN apk add --no-cache $PHPIZE_DEPS linux-headers icu-dev libzip-dev libpng-dev libjpeg-turbo-dev \
      libwebp-dev libavif-dev freetype-dev oniguruma-dev argon2-dev curl-dev libsodium-dev libxml2-dev \
      gnu-libiconv-dev openssl-dev readline-dev sqlite-dev zlib-dev bison re2c \
      mariadb mariadb-client
COPY --from=springbok /usr/local/bin/springbok /usr/local/bin/
COPY docker/build/ /build/
RUN gcc -O2 -Wall -fno-builtin -fPIC -c /build/fastmem.c -o /build/fastmem.o \
 && gcc -O1 -fno-builtin /build/fastmem-test.c /build/fastmem.o -o /tmp/fastmem-test && /tmp/fastmem-test
ADD --checksum=sha256:1c2cc8b25bf47aedc0bf5efcdd3188280cadab326ef40f2f90f84940517889a7 \
    https://downloads.wordpress.org/release/wordpress-7.2.zip /tmp/wordpress.zip
RUN mkdir -p /usr/src && unzip -q /tmp/wordpress.zip -d /usr/src && chown -R www-data:www-data /usr/src/wordpress
RUN docker-php-source extract && cd /usr/src/php \
 && export CFLAGS="$PHP_CFLAGS" CPPFLAGS="$PHP_CPPFLAGS" LDFLAGS="$PHP_LDFLAGS" \
 && ./configure -q --build="$(uname -m)-linux-musl" --sysconfdir=/usr/local/etc \
      --with-config-file-path=/usr/local/etc/php --with-config-file-scan-dir=/usr/local/etc/php/conf.d \
      --with-mhash --enable-mysqlnd --with-password-argon2 --with-sodium --with-pdo-sqlite=/usr --with-sqlite3=/usr \
      --with-curl --with-iconv=/usr --with-openssl --with-readline --with-zlib --disable-phpdbg --disable-cgi \
      --enable-fpm --with-fpm-user=www-data --with-fpm-group=www-data --disable-zend-signals \
      --enable-mbstring --enable-exif --enable-intl --with-mysqli --with-zip \
      --enable-gd --with-jpeg --with-webp --with-avif --with-freetype \
 && make -s -j"$(nproc)" prof-gen EXTRA_LIBS="$(sed -n 's/^EXTRA_LIBS = //p' Makefile) /build/fastmem.o" >/dev/null \
 && sh /build/train.sh /usr/src/php /usr/src/wordpress \
 && make -s prof-clean \
 && make -s -j"$(nproc)" prof-use EXTRA_LIBS="$(sed -n 's/^EXTRA_LIBS = //p' Makefile) /build/fastmem.o" >/dev/null 2>/tmp/build.log \
      || { tail -40 /tmp/build.log; exit 1; }
RUN cd /usr/src/php && rm -rf /usr/local/lib/php/extensions /usr/local/etc/php/conf.d/*.ini \
 && make -s install >/dev/null && strip /usr/local/bin/php /usr/local/sbin/php-fpm \
 && php -v && php -m | tr '\n' ' '

# ---- PHP extensions -------------------------------------------------------
FROM php AS build
# Xdebug 3.6 is the first series for PHP 8.6 and only has an alpha so far. Never loaded by default.
ADD --checksum=sha256:5f464dfbba2f2aec384f9a10cb42cbfb2b3c07274b70491c46080b707271fcde \
    https://xdebug.org/files/xdebug-3.6.0alpha1.tgz /tmp/xdebug.tgz
RUN mkdir /tmp/xdebug && tar xzf /tmp/xdebug.tgz -C /tmp/xdebug --strip-components=1 && cd /tmp/xdebug \
 && phpize && ./configure -q && make -s -j"$(nproc)" && make -s install

# Performance patches. The untouched files are kept for WP_PATCHES=off.
COPY docker/wordpress/performance.patch /tmp/
RUN apk add --no-cache patch && cd /usr/src/wordpress \
 && sed -n 's|^--- a/||p' /tmp/performance.patch | while read -r f; do \
      mkdir -p "/usr/src/original/$(dirname "$f")" && cp -p "$f" "/usr/src/original/$f" || exit 1; done \
 && patch -p1 < /tmp/performance.patch \
 && cd /usr/src/original && for f in $(find . -type f); do \
      ! cmp -s "$f" "../wordpress/$f" && php -l "../wordpress/$f" >/dev/null && chown www-data:www-data "../wordpress/$f" || exit 1; done

COPY ext/wp_red_fox /tmp/wp_red_fox
# Fails the build when the bundled WordPress differs from the one the C code was written against.
RUN cd /tmp/wp_red_fox && php gen-fingerprints.php /usr/src/wordpress | diff - fingerprints.h \
 && phpize && ./configure -q && make -s -j"$(nproc)" && make -s install \
 && strip "$(php-config --extension-dir)"/*.so

# ---- Only the files that are needed at runtime ----------------------------
FROM build AS rootfs
RUN apk add --no-cache lego openssl tini ca-certificates icu-data-en
# In the group of PHP, to reach its socket.
RUN adduser -S -D -H -u 65532 -G www-data -s /sbin/nologin springbok
COPY docker/collect.sh /tmp/collect.sh
RUN sh /tmp/collect.sh /rootfs
COPY docker/rootfs/ /rootfs/
RUN chmod 755 /rootfs/usr/local/bin/*.sh

# ---- Final image ----------------------------------------------------------
FROM busybox:musl
COPY --from=rootfs /rootfs/ /
ENV PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
WORKDIR /var/www/html
VOLUME ["/var/www/html", "/ssl"]
EXPOSE 80 443
STOPSIGNAL SIGTERM
HEALTHCHECK --interval=30s --timeout=5s --start-period=60s CMD ["healthcheck.sh"]
ENTRYPOINT ["/sbin/tini", "-g", "--", "entrypoint.sh"]
CMD ["serve"]
