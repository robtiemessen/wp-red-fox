#!/bin/sh
# Springbok and PHP-FPM both have to answer. Independent of WordPress and the database.
env -i HTTP_PORT="${HTTP_PORT:-80}" HTTPS_PORT="${HTTPS_PORT:-443}" /usr/local/bin/springbok healthcheck &&
	exec php -n /usr/local/share/wp/healthcheck.php
