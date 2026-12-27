<?php
/**
 * Whole pages for anonymous visitors, from the shared cache. PHP runs this before WordPress
 * (auto_prepend_file, set by the container when PAGE_CACHE=on).
 */
( static function () {
	if ( 'fpm-fcgi' !== PHP_SAPI || ! function_exists( 'wp_red_fox_cache_stats' ) || '/index.php' !== ( $_SERVER['SCRIPT_NAME'] ?? '' ) ) {
		return;
	}
	$method = $_SERVER['REQUEST_METHOD'] ?? '';
	$uri    = $_SERVER['REQUEST_URI'] ?? '';
	$ttl    = max( 1, (int) getenv( 'WRF_PAGE_TTL' ) );
	if ( ( 'GET' !== $method && 'HEAD' !== $method ) || str_contains( $uri, '?' )
		|| ! empty( $_SERVER['HTTP_AUTHORIZATION'] ) || isset( $_SERVER['PHP_AUTH_USER'] )
		|| preg_match( '~/(wp-admin|wp-json|wp-login\.php|wp-cron\.php|xmlrpc\.php|cart|checkout|my-account)~i', $uri )
		|| preg_match( '~wordpress_|wp-postpass|comment_author|woocommerce_|wp_woocommerce_session|PHPSESSID|edd_~i', $_SERVER['HTTP_COOKIE'] ?? '' ) ) {
		header( 'X-Cache: BYPASS' );
		return;
	}
	$key  = "page\0" . implode( "\0", array( $_SERVER['REQUEST_SCHEME'] ?? '', $_SERVER['HTTP_X_FORWARDED_PROTO'] ?? '', $_SERVER['HTTP_HOST'] ?? '', $uri ) );
	$lock = "lock\0$key";

	$send = static function ( $status, $headers, $gz ) {
		foreach ( $headers as $line ) {
			header( $line, false );
		}
		header( "X-Cache: $status" );
		$accept = $_SERVER['HTTP_ACCEPT_ENCODING'] ?? '';
		if ( ! getenv( 'WRF_PAGE_GZIP' ) ) {
			return gzdecode( $gz );
		}
		header( 'Vary: Accept-Encoding', false );
		if ( ! preg_match( '~(^|,)\s*gzip\s*(,|$|;\s*q=(1|0\.0*[1-9]))~i', $accept ) ) {
			return gzdecode( $gz );
		}
		header( 'Content-Encoding: gzip' );
		return $gz;
	};

	for ( $tries = 0; ; $tries++ ) {
		$page = wp_red_fox_cache_get( $key, $found );
		if ( $found && ! is_array( $page ) ) { // Known not to be cacheable.
			header( 'X-Cache: BYPASS' );
			return;
		}
		$age = $found ? time() - $page[0] : 0;
		if ( $found && $age >= 0 && $age < $ttl ) {
			echo $send( 'HIT', $page[1], $page[2] );
			exit;
		}
		if ( 'HEAD' === $method ) {
			header( 'X-Cache: MISS' );
			return;
		}
		// One request makes the page. Others get the old one or, if there is none, wait a moment.
		if ( wp_red_fox_cache_set( $lock, 1, 30, 1 ) ) {
			break;
		}
		if ( $found ) {
			echo $send( 'STALE', $page[1], $page[2] );
			exit;
		}
		if ( $tries >= 100 ) {
			header( 'X-Cache: MISS' );
			return;
		}
		usleep( 20000 );
	}

	header( 'X-Cache: MISS' );
	$whole = true;
	ob_start( static function ( $html, $phase ) use ( $key, $lock, $ttl, $send, &$whole ) {
		if ( ! ( $phase & PHP_OUTPUT_HANDLER_FINAL ) ) {
			// A discarded part is no problem, one that was sent early is.
			$whole = $whole && ( $phase & PHP_OUTPUT_HANDLER_CLEAN );
			return $html;
		}
		$error = error_get_last();
		$fatal = $error && ( $error['type'] & ( E_ERROR | E_PARSE | E_CORE_ERROR | E_COMPILE_ERROR | E_USER_ERROR | E_RECOVERABLE_ERROR ) );
		$keep  = null;
		if ( $whole && ! $fatal && ! ( $phase & PHP_OUTPUT_HANDLER_CLEAN ) && '' !== $html && 200 === http_response_code() && ! headers_sent() ) {
			$keep = ! defined( 'DONOTCACHEPAGE' ) || ! DONOTCACHEPAGE;
			$headers = array();
			foreach ( headers_list() as $line ) {
				list( $name, $value ) = explode( ':', $line, 2 ) + array( 1 => '' );
				$name  = strtolower( $name );
				$value = strtolower( trim( $value ) );
				if ( 'set-cookie' === $name || 'content-encoding' === $name
					|| ( 'cache-control' === $name && preg_match( '~no-store|no-cache|private|(max-age|s-maxage)=0\b~', $value ) )
					|| ( 'expires' === $name && (int) strtotime( $value ) <= time() )
					|| ( 'vary' === $name && 'accept-encoding' !== $value ) ) {
					$keep = false;
				}
				if ( 'x-cache' !== $name && 'content-length' !== $name && 'vary' !== $name ) {
					$headers[] = $line;
				}
			}
		}
		if ( $keep ) {
			$gz = gzencode( $html, 6 );
			// Twice as long as it is fresh, so that there is an old page while a new one is made.
			wp_red_fox_cache_set( $key, array( time(), $headers, $gz ), 2 * $ttl );
			header_remove( 'Vary' );
			header_remove( 'Content-Length' );
			$html = $send( 'MISS', array(), $gz );
		} elseif ( false === $keep ) {
			wp_red_fox_cache_set( $key, 0, $ttl );
		}
		wp_red_fox_cache_delete( $lock );
		return $html;
	} );
} )();
