<?php
/* Runs at container start: waits for the database, installs WordPress once, applies options. */
function say( $m ) { fwrite( STDERR, "[setup] $m\n" ); }
function env( $name, $default = '' ) {
	if ( $f = getenv( "{$name}_FILE" ) ) {
		return rtrim( (string) file_get_contents( $f ), "\r\n" );
	}
	return false !== ( $v = getenv( $name ) ) ? $v : $default;
}

$url = rtrim( env( 'WORDPRESS_SITE_URL' ), '/' );
$user = env( 'WORDPRESS_ADMIN_USER' );
$pass = env( 'WORDPRESS_ADMIN_PASSWORD' );
$mail = env( 'WORDPRESS_ADMIN_EMAIL' );
$options = array();
foreach ( array_keys( getenv() ) as $k ) {
	if ( preg_match( '/^WORDPRESS_OPTION_(.+?)(_FILE)?$/', $k, $m ) ) {
		$options[ $m[1] ] = env( "WORDPRESS_OPTION_$m[1]" );
	}
}
$given = array_filter( array( $user, $pass, $mail ), 'strlen' );
if ( ! $given && ! $options ) {
	exit( 0 ); /* nothing asked for: the browser installer takes over */
}
if ( $given && ( count( $given ) < 3 || '' === $url ) ) {
	say( 'Automatic install needs WORDPRESS_SITE_URL, WORDPRESS_ADMIN_USER, WORDPRESS_ADMIN_PASSWORD and WORDPRESS_ADMIN_EMAIL.' );
	exit( 1 );
}

/* Wait for the database ourselves; WordPress would die() with an HTML page. */
$host = env( 'WORDPRESS_DB_HOST', 'mysql' );
$port = null; $socket = null;
if ( preg_match( '/^(.*?):(\d+|\/.*)$/', $host, $m ) ) {
	$host = $m[1];
	ctype_digit( $m[2] ) ? $port = (int) $m[2] : $socket = $m[2];
}
mysqli_report( MYSQLI_REPORT_ERROR | MYSQLI_REPORT_STRICT );
for ( $end = time() + (int) env( 'WORDPRESS_DB_WAIT', '60' ); ; sleep( 1 ) ) {
	try {
		( new mysqli( $host, env( 'WORDPRESS_DB_USER' ), env( 'WORDPRESS_DB_PASSWORD' ), env( 'WORDPRESS_DB_NAME', 'wordpress' ), $port, $socket ) )->close();
		break;
	} catch ( mysqli_sql_exception $e ) {
		if ( time() >= $end ) {
			say( 'Database not reachable: ' . $e->getMessage() );
			exit( 1 );
		}
	}
}

$parts = parse_url( $url ) ?: array();
$_SERVER['HTTP_HOST'] = ( $parts['host'] ?? 'localhost' ) . ( isset( $parts['port'] ) ? ":{$parts['port']}" : '' );
$_SERVER['REQUEST_URI'] = '/';
$_SERVER['SERVER_PROTOCOL'] = 'HTTP/1.1';
if ( 'https' === ( $parts['scheme'] ?? '' ) ) {
	$_SERVER['HTTPS'] = 'on';
}
define( 'WP_INSTALLING', true );
require '/var/www/html/wp-load.php';
require_once ABSPATH . 'wp-admin/includes/upgrade.php';

if ( ! is_blog_installed() ) {
	if ( ! $given ) {
		say( 'WordPress is not installed yet; WORDPRESS_OPTION_* will be applied on a later start.' );
		exit( 0 );
	}
	/* The install mail would only repeat what is already in the environment. */
	add_filter( 'pre_wp_mail', '__return_false' );
	$locale = env( 'WORDPRESS_LOCALE' );
	if ( '' !== $locale && 'en_US' !== $locale ) {
		require_once ABSPATH . 'wp-admin/includes/translation-install.php';
		if ( wp_download_language_pack( $locale ) ) {
			load_default_textdomain( $locale );
			$GLOBALS['wp_locale'] = new WP_Locale();
		} else {
			say( "Language $locale could not be downloaded, continuing in English." );
			$locale = '';
		}
	}
	$public = ! in_array( strtolower( env( 'WORDPRESS_SITE_PUBLIC', 'true' ) ), array( 'false', '0', 'no', 'off' ), true );
	$r = wp_install( env( 'WORDPRESS_SITE_TITLE', 'WordPress' ), $user, $mail, $public, '', wp_slash( $pass ), $locale );
	if ( empty( $r['user_id'] ) ) {
		say( 'Install failed.' );
		exit( 1 );
	}
	say( "WordPress installed at $url with administrator \"$user\"." );
}
foreach ( $options as $name => $value ) {
	if ( is_array( get_option( $name ) ) ) {
		say( "Option $name holds structured data and cannot be set from a variable; skipped." );
		continue;
	}
	update_option( $name, $value );
}
if ( isset( $options['permalink_structure'] ) ) {
	flush_rewrite_rules( false );
}
