<?php
/* Runs the same random calls against WordPress' own object cache and the drop-in; every result must match.
 * Usage: php -d wp_red_fox.cache_file=/tmp/c object-cache.php <wordpress> <drop-in> [seed] */
[ , $root, $dropin ] = $argv; $seed = (int) ( $argv[3] ?? 1 );
define( 'ABSPATH', $root . '/' ); define( 'WPINC', 'wp-includes' ); define( 'KB_IN_BYTES', 1024 );
define( 'DB_HOST', 'h' ); define( 'DB_NAME', 'n' );
$GLOBALS['ms'] = (bool) ( $seed % 2 ); $GLOBALS['wrong'] = 0; $GLOBALS['suspend'] = false;
function is_multisite() { return $GLOBALS['ms']; }
function get_current_blog_id() { return 1; }
function wp_suspend_cache_addition() { return $GLOBALS['suspend']; }
function __( $s ) { return $s; }
function _doing_it_wrong( $f, $m ) { $GLOBALS['wrong']++; }
$src = str_replace( 'class WP_Object_Cache', 'class Core_Cache', file_get_contents( ABSPATH . 'wp-includes/class-wp-object-cache.php' ) );
eval( '?>' . $src );
require $dropin;
$core = new Core_Cache(); wp_cache_init(); $ours = $GLOBALS['wp_object_cache']; $ours->flush();
foreach ( array( $core, $ours ) as $c ) { $c->add_global_groups( array( 'users', 'site' ) ); }
$ours->add_non_persistent_groups( array( 'np' ) );
mt_srand( $seed );
$o = new stdClass(); $o->a = array( 1 ); 
$vals = array( 0, 1, -5, '12', 'abc', '', null, false, true, 1.5, array(), array( 'a' => array( 1, null ) ), $o, str_repeat( 'x', 3000 ) );
$keys = array( 1, 2, 'k', 'a b', '1', 'x|y', '', ' ', null, 1.5 );
$groups = array( 'default', '', 'posts', 'users', 'np', 'a|b', 'site' );
$n = 0; $bad = 0; $log = array();
$pick = fn( $a ) => $a[ mt_rand( 0, count( $a ) - 1 ) ];
for ( $i = 0; $i < 200000 && $bad < 5; $i++ ) {
	$k = $pick( $keys ); $g = $pick( $groups ); $v = $pick( $vals );
	$op = $pick( array( 'get', 'get', 'get', 'force', 'add', 'set', 'set', 'replace', 'delete', 'incr', 'decr', 'get_multiple', 'set_multiple', 'delete_multiple', 'add_multiple', 'runtime', 'blog', 'group', 'flush', 'suspend' ) );
	if ( in_array( $op, array( 'flush', 'group' ), true ) && mt_rand( 0, 30 ) ) { continue; }
	$ks = array( 1, 'k', 'x|y' ); $by = mt_rand( -3, 9 ); $blog = mt_rand( 1, 3 );
	$run = function ( $c ) use ( $op, $k, $g, $v, $ks, $by, $blog, $ours ) {
		$GLOBALS['wrong'] = 0; $f = 'unset';
		switch ( $op ) {
			case 'get': $r = $c->get( $k, $g, false, $f ); break;
			case 'force': $r = $c->get( $k, $g, true, $f ); break;
			case 'add': case 'set': case 'replace': $r = $c->$op( $k, $v, $g ); break;
			case 'delete': $r = $c->delete( $k, $g ); break;
			case 'incr': case 'decr': $r = $c->$op( $k, $by, $g ); break;
			case 'get_multiple': case 'delete_multiple': $r = $c->$op( $ks, $g ); break;
			case 'set_multiple': case 'add_multiple': $r = $c->$op( array_fill_keys( $ks, $v ), $g ); break;
			case 'runtime': $r = null; if ( $c === $ours && 'np' !== $g ) { /* like a new request, for persistent groups */ $x = $c->cache; $c->cache = array_intersect_key( $x, array( 'np' => 1 ) ); } break;
			case 'blog': $r = $c->switch_to_blog( $blog ); break;
			case 'group': $r = $c->flush_group( $g ); break;
			case 'flush': $r = $c->flush(); break;
			case 'suspend': $r = null; break;
		}
		return serialize( array( $r, $f, $GLOBALS['wrong'] ) );
	};
	if ( 'suspend' === $op ) { $GLOBALS['suspend'] = ! mt_rand( 0, 4 ); continue; }
	$a = $run( $core ); $b = $run( $ours ); $n++;
	if ( $a !== $b ) { $bad++; echo "DIFF $op key=", var_export( $k, true ), " group=$g value=", substr( serialize( $v ), 0, 40 ), " by=$by\n  core $a\n  ours $b\n"; }
}
echo "seed $seed: $n calls, $bad differences\n";
exit( $bad ? 1 : 0 );
