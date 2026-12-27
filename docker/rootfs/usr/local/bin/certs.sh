#!/bin/sh
# Hands certificates to the web server, and keeps them up to date.
#   certs.sh install   once, before the web server starts
#   certs.sh watch     in the background: replaced files, and renewal with a DNS challenge
set -u
log() { echo "[certs] $*" >&2; }
fingerprint() { cat "$SSL_CERT" "$SSL_KEY" 2>/dev/null | sha256sum; }

# Only the web server's own user can read these copies; PHP cannot.
install() {
	[ "$(openssl x509 -in "$SSL_CERT" -noout -pubkey 2>/dev/null)" = "$(openssl pkey -in "$SSL_KEY" -pubout 2>/dev/null)" ] ||
		{ log "certificate and private key do not belong together"; return 1; }
	(umask 077 && cp "$SSL_KEY" /run/springbok/tls.key.new && cp "$SSL_CERT" /run/springbok/tls.crt.new) &&
		chown springbok /run/springbok/*.new &&
		mv /run/springbok/tls.key.new /run/springbok/tls.key && mv /run/springbok/tls.crt.new /run/springbok/tls.crt
}
reload() { install && kill -HUP "$(cat /run/springbok.pid)" && log "certificate loaded: $(openssl x509 -in "$SSL_CERT" -noout -enddate)"; }

if [ "${1:-}" = install ]; then install; exit; fi

if [ "$SSL_MODE" = custom ]; then
	# Pick up certificates that are replaced from outside.
	old=$(fingerprint)
	while sleep "${SSL_CHECK_INTERVAL:-300}"; do
		new=$(fingerprint)
		[ "$new" = "$old" ] || { reload && old=$new; }
	done
	exit
fi

server=https://acme-v02.api.letsencrypt.org/directory
case "$(echo "${SSL_STAGING:-}" | tr A-Z a-z)" in 1|true|yes|on) server=https://acme-staging-v02.api.letsencrypt.org/directory ;; esac
server=${SSL_ACME_SERVER:-$server}
main=${SSL_DOMAINS%% *}
store=/ssl/acme/$(echo "$server" | sed 's|https*://||; s|[^A-Za-z0-9.]|_|g')
want="$server $SSL_DOMAINS"

lego_() {
	action=$1; shift
	args=
	for d in $SSL_DOMAINS; do args="$args --domains $d"; done
	# shellcheck disable=SC2086
	lego --accept-tos --server "$server" --email "$SSL_EMAIL" --path "$store" $args --dns "$SSL_DNS_PROVIDER" "$action" "$@"
}

while :; do
	crt="$store/certificates/$(echo "$main" | sed 's/^\*/_/').crt"
	if [ -s "$crt" ] && [ "$(cat "$store/domains" 2>/dev/null)" = "$want" ]; then
		lego_ renew --days "${SSL_RENEW_DAYS:-30}" --no-random-sleep
	else
		log "requesting a certificate for $SSL_DOMAINS from $server"
		lego_ run
	fi
	if [ $? -eq 0 ] && [ -s "$crt" ]; then
		echo "$want" > "$store/domains"
		if ! cmp -s "$crt" "$SSL_CERT"; then
			cp "$crt" "$SSL_CERT.new" && (umask 077; cp "${crt%.crt}.key" "$SSL_KEY.new") &&
				mv "$SSL_KEY.new" "$SSL_KEY" && mv "$SSL_CERT.new" "$SSL_CERT" && reload
		fi
		wait_for=${SSL_CHECK_INTERVAL:-43200}
	else
		# Let's Encrypt limits failed attempts per hour, so do not hurry.
		wait_for=${SSL_RETRY_INTERVAL:-3600}
		log "failed; the site keeps its current certificate. Next attempt in ${wait_for}s"
	fi
	sleep "$wait_for"
done
