<?php
/**
 * Reads its settings from the environment on every request, using the variable names of
 * the official WordPress image. Every WORDPRESS_X also accepts WORDPRESS_X_FILE.
 */

if ( ! function_exists( 'getenv_docker' ) ) {
	function getenv_docker( $env, $default ) {
		if ( $file = getenv( $env . '_FILE' ) ) {
			return rtrim( file_get_contents( $file ), "\r\n" );
		}
		return false !== ( $val = getenv( $env ) ) ? $val : $default;
	}
	/* "true"/"false"/numbers become real booleans/integers, everything else stays a string. */
	function getenv_docker_typed( $env, $default ) {
		$val = getenv_docker( $env, $default );
		if ( ! is_string( $val ) ) {
			return $val;
		}
		switch ( strtolower( $val ) ) {
			case 'true': case 'on': case 'yes': return true;
			case 'false': case 'off': case 'no': case '': return false;
		}
		return preg_match( '/^-?(0|[1-9][0-9]{0,17})$/', $val ) ? (int) $val : $val;
	}
}

define( 'DB_NAME', getenv_docker( 'WORDPRESS_DB_NAME', 'wordpress' ) );
define( 'DB_USER', getenv_docker( 'WORDPRESS_DB_USER', 'example username' ) );
define( 'DB_PASSWORD', getenv_docker( 'WORDPRESS_DB_PASSWORD', 'example password' ) );
define( 'DB_HOST', getenv_docker( 'WORDPRESS_DB_HOST', 'mysql' ) );
define( 'DB_CHARSET', getenv_docker( 'WORDPRESS_DB_CHARSET', 'utf8mb4' ) );
define( 'DB_COLLATE', getenv_docker( 'WORDPRESS_DB_COLLATE', '' ) );

define( 'AUTH_KEY',         getenv_docker( 'WORDPRESS_AUTH_KEY',         'put your unique phrase here' ) );
define( 'SECURE_AUTH_KEY',  getenv_docker( 'WORDPRESS_SECURE_AUTH_KEY',  'put your unique phrase here' ) );
define( 'LOGGED_IN_KEY',    getenv_docker( 'WORDPRESS_LOGGED_IN_KEY',    'put your unique phrase here' ) );
define( 'NONCE_KEY',        getenv_docker( 'WORDPRESS_NONCE_KEY',        'put your unique phrase here' ) );
define( 'AUTH_SALT',        getenv_docker( 'WORDPRESS_AUTH_SALT',        'put your unique phrase here' ) );
define( 'SECURE_AUTH_SALT', getenv_docker( 'WORDPRESS_SECURE_AUTH_SALT', 'put your unique phrase here' ) );
define( 'LOGGED_IN_SALT',   getenv_docker( 'WORDPRESS_LOGGED_IN_SALT',   'put your unique phrase here' ) );
define( 'NONCE_SALT',       getenv_docker( 'WORDPRESS_NONCE_SALT',       'put your unique phrase here' ) );

$table_prefix = getenv_docker( 'WORDPRESS_TABLE_PREFIX', 'wp_' );

/* A reverse proxy in front terminates TLS. */
if ( isset( $_SERVER['HTTP_X_FORWARDED_PROTO'] ) && strpos( $_SERVER['HTTP_X_FORWARDED_PROTO'], 'https' ) !== false ) {
	$_SERVER['HTTPS'] = 'on';
}

/* Runs first, so it wins over everything below. */
if ( $config_extra = getenv_docker( 'WORDPRESS_CONFIG_EXTRA', '' ) ) {
	eval( $config_extra );
}

/* WORDPRESS_CONST_<NAME>=value defines any constant, e.g. WORDPRESS_CONST_WP_MEMORY_LIMIT=256M. */
foreach ( array_keys( getenv() ) as $env ) {
	if ( preg_match( '/^WORDPRESS_CONST_([A-Za-z_][A-Za-z0-9_]*?)(_FILE)?$/', $env, $m ) && ! defined( $m[1] ) ) {
		define( $m[1], getenv_docker_typed( 'WORDPRESS_CONST_' . $m[1], '' ) );
	}
}
unset( $env, $m, $config_extra );

if ( $site_url = rtrim( getenv_docker( 'WORDPRESS_SITE_URL', '' ), '/' ) ) {
	defined( 'WP_HOME' ) || define( 'WP_HOME', $site_url );
	defined( 'WP_SITEURL' ) || define( 'WP_SITEURL', $site_url );
}
unset( $site_url );

defined( 'WP_DEBUG' ) || define( 'WP_DEBUG', (bool) getenv_docker_typed( 'WORDPRESS_DEBUG', false ) );
defined( 'WP_DEBUG_DISPLAY' ) || define( 'WP_DEBUG_DISPLAY', (bool) getenv_docker_typed( 'WORDPRESS_DEBUG_DISPLAY', false ) );
if ( ! defined( 'WP_DEBUG_LOG' ) ) {
	/* "stderr" (default): leave PHP's log alone, it already goes to the container log. */
	$debug_log = getenv_docker_typed( 'WORDPRESS_DEBUG_LOG', 'stderr' );
	define( 'WP_DEBUG_LOG', 'stderr' === $debug_log ? false : $debug_log );
	unset( $debug_log );
}
defined( 'SCRIPT_DEBUG' ) || define( 'SCRIPT_DEBUG', (bool) getenv_docker_typed( 'WORDPRESS_SCRIPT_DEBUG', false ) );
defined( 'SAVEQUERIES' ) || define( 'SAVEQUERIES', (bool) getenv_docker_typed( 'WORDPRESS_SAVEQUERIES', false ) );

if ( ! defined( 'ABSPATH' ) ) {
	define( 'ABSPATH', __DIR__ . '/' );
}
require_once ABSPATH . 'wp-settings.php';
