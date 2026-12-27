#!/bin/sh
# nginx and PHP-FPM both have to answer. Independent of WordPress and the database.
exec wget -q -T 4 -O /dev/null http://127.0.0.1:9180/fpm-ping
