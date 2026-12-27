<?php
/* Prints one line per case for every patched WordPress function. The output for the original and
 * the patched files must be the same, also on a second run with a filled cache.
 * Usage: php patches.php /path/to/wordpress seed cases   (needs a working wp-config.php) */
[ , $root, $seed, $cases ] = $argv;
$_SERVER['HTTP_HOST'] = 'localhost'; $_SERVER['REQUEST_URI'] = '/';
require "$root/wp-load.php";
mt_srand( (int) $seed ); error_reporting( E_ALL );
$warn = array();
set_error_handler( function ( $n, $m ) use ( &$warn ) { $warn[] = $m; return true; } );
$pick = fn( $a ) => $a[ mt_rand( 0, count( $a ) - 1 ) ];
$atoms = array( "it's", '"quoted"', "'single'", "'99", "9'", '6"', '--', '---', ' - ', '...', '``', "''", ' (tm)', '9x9', '0x9999', '&', '&amp;', '&#8217;', '<b>', '</b>', '<pre>', '</pre>', '<code>', '</code>', '<script>', '</script>', '<!-- c -->', '<a href="x?a=1&b=2">', '</a>', '[gallery]', '[code]', '[/code]', '[[gallery]]', '[test a="1"]', '[/test]', ':)', ':-)', ':?:', ':???:', ':wink:', ';)', '8-)', ':', ')', ' ', ' ', ' ', "\n", "\n\n", "\t", 'é', '漢字', '😀', "\xc2\xa0", '&nbsp;', "\xff", "\0", 'plain words here ', 'xn--test', '<', '>', "'", '"', '-', 'Title One', '%20', '%zz', '.', '/', '€', '×' );
$text = function ( $max = 25 ) use ( $atoms, $pick ) { $s = ''; for ( $n = mt_rand( 0, $max ); $n > 0; $n-- ) { $s .= $pick( $atoms ); } return $s; };
$css = array( 'color:red', 'background:url(http://a.test/b.png)', 'background:url(javascript:alert(1))', 'width:calc(1px + var(--x))', '--my-var: 1px', '--g:linear-gradient(red,blue)', 'margin-top: 1em', 'expression(1)', 'a&b:c', 'position:fixed', '\\65:1', 'filter:url("data:x")', 'grid-template-columns:repeat(auto-fill, minmax(1px, 1fr))', ' ', '', 'color', "co\0lor:red", "color:\nred", 'transform:rotate(1deg) scale(2)', 'color:red}', 'background-image:url( "https://e.test/?a=(1)" )' );
$names = array( 'paragraph', 'core/group', 'template-part', 'my/block', 'list', 'heading', 'pattern', 'navigation' );
$attrs = array( '', '', ' {"a":1}', ' {"slug":"header"}', ' {"slug":"x","theme":"y"}', ' {"b":{"c":["d",null,1.5,true]}}', ' {"t":"a\u002d\u002db \u003c"}', ' {}', ' {broken', ' {"e":[]}', ' {"big":12345678901234567890}' );
$blocks = function ( $d = 3 ) use ( &$blocks, $names, $attrs, $pick, $text ) {
	$s = '';
	for ( $n = mt_rand( 0, 4 ); $n > 0; $n-- ) {
		$b = $pick( $names ); $a = $pick( $attrs );
		switch ( mt_rand( 0, 6 ) ) {
			case 0: $s .= "<!-- wp:$b$a /-->"; break;
			case 1: $s .= $text( 6 ); break;
			case 2: $s .= $pick( array( "<!-- wp:$b$a -->", "<!-- /wp:$b -->", '<!-- wp:', '<!-- more -->' ) ); break;
			default: $s .= "<!-- wp:$b$a -->" . $text( 4 ) . ( $d ? $blocks( $d - 1 ) : '' ) . "<!-- /wp:$b -->";
		}
	}
	return $s;
};
$style = fn() => array_filter( array( 'color' => $pick( array( null, array( 'text' => 'red', 'nope' => 1 ), array( 'background' => 'var:preset|color|x' ), 'str' ) ), 'spacing' => $pick( array( null, array( 'padding' => array( 'top' => '1px' ), 'blockGap' => '2em' ) ) ), 'css' => $pick( array( null, '& p{color:red}' ) ), 'junk' => $pick( array( null, 1 ) ), ':hover' => $pick( array( null, array( 'color' => array( 'text' => 'blue' ) ) ) ) ) );
$json = function () use ( $style, $pick ) {
	return array_filter( array(
		'version' => $pick( array( 1, 2, 3, 3, 3 ) ), 'title' => 'T', 'unknown' => 1,
		'blockTypes' => $pick( array( null, null, array( 'core/group', 'core/button' ) ) ),
		'settings' => $pick( array( null, 'x', array( 'color' => array( 'palette' => array( array( 'slug' => 'x', 'color' => '#123', 'name' => 'X' ), 'bad' ), 'custom' => false ), 'viewport' => $pick( array( null, array( 'mobile' => '400px' ), array( 'mobile' => '30em', 'tablet' => '900px' ), 'x' ) ), 'spacing' => array( 'spacingScale' => array( 'operator' => '*', 'increment' => 1.5, 'steps' => 7, 'mediumStep' => 1.5, 'unit' => 'rem' ) ), 'blocks' => array( 'core/button' => array( 'border' => array( 'radius' => true, 'zz' => 1 ) ), 'no/such' => array() ) ) ) ),
		'styles' => array_merge( $style(), array( 'elements' => array( 'link' => $style(), 'nope' => $style() ), 'blocks' => array( 'core/button' => $style() + array( 'variations' => array( 'outline' => $style(), 'zz' => $style() ) ), 'core/group' => $style() + array( 'variations' => array( 's0' => array( 'color' => array( 'text' => 'red' ) ), 's3000' => array( 'color' => array( 'text' => 'blue' ) ), 's7500' => array( 'color' => array( 'text' => 'green' ) ) ) ), 'no/such' => $style() ) ) ),
	), fn( $v ) => null !== $v );
};
/* Most inputs come from a pool, so that the same input returns after something else has changed. */
$pool = array();
$pooled = function ( $name, $make ) use ( &$pool, $pick ) {
	if ( ! isset( $pool[ $name ] ) ) { $pool[ $name ] = array(); for ( $i = 0; $i < 25; $i++ ) { $pool[ $name ][] = $make(); } }
	return mt_rand( 0, 4 ) ? $pick( $pool[ $name ] ) : $make();
};
$fresh_text = $text; $fresh_blocks = $blocks; $fresh_json = $json;
$text = fn( $max = 25 ) => $pooled( "text$max", fn() => $fresh_text( $max ) );
$doc  = fn() => $pooled( 'doc', fn() => $fresh_blocks() );
$json = fn() => $pooled( 'json', $fresh_json );
$tj = new ReflectionProperty( 'WP_Theme_JSON', 'theme_json' );
$tmp = tempnam( sys_get_temp_dir(), 'wpj' );
add_shortcode( 'test', '__return_empty_string' );
/* Things plugins do; each must keep having its effect. */
$toggle = array(
	array( 'no_texturize_tags', fn( $t ) => array( 'b', 'a' ) ), array( 'no_texturize_shortcodes', fn( $t ) => array( 'test' ) ),
	array( 'safe_style_css', fn( $a ) => array( 'color' ) ), array( 'safecss_filter_attr_allow_css', '__return_true' ),
	array( 'hooked_block_types', fn( $t, $pos, $anchor ) => 'after' === $pos && 'core/heading' === $anchor ? array_merge( $t, array( 'core/loginout' ) ) : $t, 10, 3 ),
	array( 'stylesheet', fn( $s ) => 'other-theme' ), array( 'smilies_src', fn( $s ) => $s . '?x' ), array( 'option_use_smilies', '__return_zero' ),
	array( 'run_wptexturize', '__return_true' ),
	array( 'block_parser_class', fn( $c ) => 'My_Parser' ),
);
class My_Parser extends WP_Block_Parser { public function parse( $d ) { $r = parent::parse( $d ); $r[] = array( 'blockName' => 'core/separator', 'attrs' => array(), 'innerBlocks' => array(), 'innerHTML' => '', 'innerContent' => array() ); return $r; } }
class My_Theme_JSON extends WP_Theme_JSON { const VALID_TOP_LEVEL_KEYS = array( 'version', 'styles' ); }
$run = array(
	'wptexturize' => fn() => wptexturize( $text() ),
	'convert_smilies' => fn() => convert_smilies( $text( mt_rand( 0, 1 ) ? 5 : 25 ) ),
	'sanitize_title_with_dashes' => fn() => sanitize_title_with_dashes( $pick( array( $text( 4 ), 'is-layout-flex', 'Flex' ) ), '', $pick( array( 'save', 'display', 'query' ) ) ),
	'safecss' => function () use ( $css, $pick, $pooled ) { if ( ! mt_rand( 0, 3 ) ) { return safecss_filter_attr( 'color:re&d' ); } $s = array(); for ( $n = mt_rand( 0, 4 ); $n >= 0; $n-- ) { $s[] = $pick( $css ); } return safecss_filter_attr( $pooled( 'css', fn() => implode( ';', $s ) ) ); },
	'parse_blocks' => fn() => parse_blocks( $doc() ),
	'hooks' => fn() => apply_block_hooks_to_content( $doc(), new WP_Post( (object) array( 'ID' => 0 ) ) ),
	'json_file' => function () use ( $pick, $tmp, $json ) { file_put_contents( $tmp, $pick( array( wp_json_encode( $json() ), '{"a":{}}', '[1,2', 'null', '5', '{"b":[]}' ) ) ); return array( wp_json_file_decode( $tmp, array( 'associative' => (bool) mt_rand( 0, 3 ) ) ), json_last_error() ); },
	'theme_json' => function () use ( $json, $pick, $tj ) { $c = $pick( array( 'WP_Theme_JSON', 'WP_Theme_JSON', 'My_Theme_JSON' ) ); $o = new $c( $json(), $pick( array( 'default', 'blocks', 'theme', 'custom' ) ) ); return array( $tj->getValue( $o ), 0 === mt_rand( 0, 9 ) ? $o->get_stylesheet() : '' ); },
	'media_queries' => fn() => WP_Theme_JSON::get_viewport_media_queries( $pick( array( null, array( 'mobile' => '400px' ), array( 'mobile' => '30em', 'tablet' => '900px' ), 'x' ) ), $pick( array( array(), array( 'include_desktop' => true ) ) ) ),
);
$weights = array( 'wptexturize', 'wptexturize', 'wptexturize', 'convert_smilies', 'convert_smilies', 'sanitize_title_with_dashes', 'safecss', 'safecss', 'parse_blocks', 'parse_blocks', 'hooks', 'hooks', 'json_file', 'theme_json', 'media_queries' );
add_filter( 'gettext_with_context', fn( $t, $x, $c ) => array( 'apostrophe' => $GLOBALS['apos'] ?? null, 'prime' => $GLOBALS['prime'] ?? null )[ $c ] ?? $t, 10, 3 );
$count = array();
for ( $i = 0; $i < $cases; $i++ ) {
	if ( 0 === $i % 50 ) {
		$t = $pick( $toggle );
		mt_rand( 0, 1 ) ? add_filter( $t[0], $t[1], $t[2] ?? 10, $t[3] ?? 1 ) : remove_filter( $t[0], $t[1], $t[2] ?? 10 );
	}
	if ( 0 === $i % 1500 ) { /* a plugin with its own smileys, dashes or a new block style */
		$GLOBALS['wpsmiliestrans'] = mt_rand( 0, 1 ) ? null : array( ':x1:' => 'icon.gif', ':)' => 'U' ); if ( null === $GLOBALS['wpsmiliestrans'] ) { unset( $GLOBALS['wpsmiliestrans'] ); } smilies_init();
		if ( ! mt_rand( 0, 2 ) ) { $GLOBALS['wp_smiliessearch'] = '/plain|:\)/'; $GLOBALS['wpsmiliestrans']['plain'] = 'PLAIN'; $GLOBALS['wpsmiliestrans'][':)'] = 'U'; }
		$GLOBALS['apos'] = $pick( array( null, '&#8217;', 'APOS', "'" ) ); $GLOBALS['prime'] = $pick( array( null, 'PRIME' ) );
		$GLOBALS['wp_cockneyreplace'] = mt_rand( 0, 1 ) ? array( "it's" => 'IT' ) : null; wptexturize( 'x', true );
		register_block_style( 'core/group', array( 'name' => "s$i", 'label' => 'S' ) );
	}
	$f = $pick( $weights ); $warn = array();
	try { $r = serialize( $run[ $f ]() ); } catch ( Throwable $e ) { $r = get_class( $e ) . ': ' . $e->getMessage(); }
	$count[ $f ] = ( $count[ $f ] ?? 0 ) + 1;
	echo "$i $f ", strlen( $r ) > 300 ? md5( $r ) : addcslashes( $r, "\0..\37\177..\377" ), ' ', implode( '|', array_unique( $warn ) ), "\n";
}
unlink( $tmp );
ksort( $count ); echo 'counters ', json_encode( $count ), "\n";
if ( function_exists( 'wp_red_fox_cache_stats' ) ) { fwrite( STDERR, json_encode( wp_red_fox_cache_stats() ) . "\n" ); }
