<?php
/* Hammers the shared cache from several processes, one of which is killed at random.
 * Usage: php -d wp_red_fox.cache_file=/tmp/c -d wp_red_fox.cache_size=2M cache.php */
$bad = 0;
$ok = function ( $c, $m ) use ( &$bad ) { echo $c ? 'ok   ' : 'FAIL ', $m, "\n"; $bad += ! $c; };
$o = (object) array( 'a' => array( 1, null, 1.5, "b\0c" ) );
foreach ( array( 'obj' => $o, 'int' => 7, 'str' => '', 'false' => false, 'null' => null ) as $k => $v ) {
	wp_red_fox_cache_set( $k, $v );
	$ok( wp_red_fox_cache_get( $k, $f ) == $v && gettype( wp_red_fox_cache_get( $k ) ) === gettype( $v ) && $f, "roundtrip $k" );
}
$ok( ! wp_red_fox_cache_set( 'int', 1, 0, 1 ) && wp_red_fox_cache_get( 'int' ) === 7, 'add keeps an existing value' );
$ok( ! wp_red_fox_cache_set( 'nope', 1, 0, 2 ), 'replace needs an existing value' );
$ok( wp_red_fox_cache_incr( 'int', -10 ) === 0 && wp_red_fox_cache_incr( 'str', 1 ) === false, 'incr' );
wp_red_fox_cache_set( 'ttl', 1, 1 ); sleep( 2 ); wp_red_fox_cache_get( 'ttl', $f ); $ok( ! $f, 'expiry' );
wp_red_fox_cache_set( 'obj', fn() => 1 ); wp_red_fox_cache_get( 'obj', $f ); $ok( ! $f, 'unserializable value removes the old one' );
wp_red_fox_cache_set( 'int', str_repeat( 'x', 1 << 20 ) ); wp_red_fox_cache_get( 'int', $f ); $ok( ! $f, 'oversized value removes the old one' );
wp_red_fox_cache_flush();
foreach ( array( 'a|1', 'a|2', 'b|1' ) as $k ) { wp_red_fox_cache_set( $k, $k ); }
$ok( wp_red_fox_cache_delete_prefix( 'a|' ) === 2 && wp_red_fox_cache_get( 'b|1' ) === 'b|1' && ! wp_red_fox_cache_get( 'a|1' ), 'delete by prefix' );
$tree = array( 'x' => array( 1, 'two', array( 'y' => null, 'z' => array() ) ), 5 => 1.5, '' => str_repeat( 'é', 50 ), 'b' => true );
$ok( wp_red_fox_memo_get( 'k', 'in' ) === null && wp_red_fox_memo_set( 'k', 'in', $tree ), 'memo miss, set' );
$m = wp_red_fox_memo_get( 'k', 'in' );
$ok( $m === $tree && wp_red_fox_memo_get( 'k2', 'in' ) === null, 'memo hit' );
$m['x'][2]['z'][] = 1; $m['b'] = 2; foreach ( $m['x'] as &$r ) { $r = 0; } unset( $r ); sort( $m['x'] ); $m['']  .= 'x';
$ok( wp_red_fox_memo_get( 'k', 'in' ) === $tree, 'memo result is not changed by its users' );
$ref = 1; $withref = array( &$ref );
$ok( ! wp_red_fox_memo_set( 'k', 'o', array( new stdClass() ) ) && ! wp_red_fox_memo_set( 'k', 'r', $withref ), 'memo refuses objects and references' );
for ( $i = 0; $i < 3000; $i++ ) { wp_red_fox_memo_set( 'bulk', "t$i", array( str_repeat( chr( 65 + $i % 26 ), $i ), $i ) ); }
$good = true;
for ( $i = 0; $i < 3000; $i++ ) { $v = wp_red_fox_memo_get( 'bulk', "t$i" ); $good = $good && ( null === $v || $v === array( str_repeat( chr( 65 + $i % 26 ), $i ), $i ) ); }
$ok( $good, 'memo beyond its size limit' );
wp_red_fox_cache_flush();
if ( in_array( 'quick', $argv, true ) ) { exit( $bad ? 1 : 0 ); }
$code = 'mt_srand((int)$argv[1]);$e=microtime(true)+8;$bad=0;while(microtime(true)<$e){for($i=0;$i<500;$i++){$k="k".mt_rand(0,3000);if(mt_rand(0,2)){$v=wp_red_fox_cache_get($k,$f);if($f&&($v[0]!==$k||$v[2]!==md5($v[1])))$bad++;}elseif(mt_rand(0,9)){$s=str_repeat(chr(mt_rand(65,90)),mt_rand(0,6000));wp_red_fox_cache_set($k,[$k,$s,md5($s)]);}else wp_red_fox_cache_delete($k);}}exit($bad?1:0);';
$ini = array( '-d', 'extension=wp_red_fox', '-d', 'wp_red_fox.cache_file=' . ini_get( 'wp_red_fox.cache_file' ), '-d', 'wp_red_fox.cache_size=' . ini_get( 'wp_red_fox.cache_size' ) );
$start = fn( $i ) => proc_open( array( PHP_BINARY, ...$ini, '-r', $code, '--', (string) $i ), array(), $pipes );
$p = array_map( $start, range( 1, 4 ) );
for ( $kills = 0, $end = microtime( true ) + 7; microtime( true ) < $end; $kills++ ) { $v = $start( 99 ); usleep( 60000 ); proc_terminate( $v, 9 ); proc_close( $v ); }
$fail = 0;
foreach ( $p as $x ) { $fail += 0 !== proc_close( $x ); }
$s = wp_red_fox_cache_stats();
$ok( 0 === $fail && $s['hits'] > 1000 && $s['evictions'] > 1000, "4 processes, $kills killed: {$s['hits']} hits, {$s['evictions']} evictions, {$s['resets']} resets, no corrupt value" );
exit( $bad ? 1 : 0 );
