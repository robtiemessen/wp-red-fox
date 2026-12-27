#!/bin/sh
# Background job: obtains and renews certificates, reloads nginx when they change.
set -u
log() { echo "[certs] $*" >&2; }
fingerprint() { cat "$SSL_CERT" "$SSL_KEY" 2>/dev/null | sha256sum; }
reload() { nginx -t -q && nginx -s reload && log "certificate loaded: $(openssl x509 -in "$SSL_CERT" -noout -enddate)"; }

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
	set -- "$@"
	action=$1; shift
	args=
	for d in $SSL_DOMAINS; do args="$args --domains $d"; done
	if [ -n "${SSL_DNS_PROVIDER:-}" ]; then args="$args --dns $SSL_DNS_PROVIDER"; else args="$args --http --http.webroot /ssl/webroot"; fi
	# shellcheck disable=SC2086
	lego --accept-tos --server "$server" --email "$SSL_EMAIL" --path "$store" $args "$action" "$@"
}

sleep 2 # let nginx open its ports
wait_for=3600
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
