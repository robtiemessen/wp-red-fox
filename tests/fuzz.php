<?php
/* Prints one line per case. Run once with wp_red_fox.mode=off and once with =on and compare.
 * Usage: php fuzz.php /path/to/wordpress seed cases   (needs a working wp-config.php) */
[, $root, $seed, $cases] = $argv;
$_SERVER['HTTP_HOST'] = 'localhost'; $_SERVER['REQUEST_URI'] = '/';
require "$root/wp-load.php";
mt_srand((int) $seed);
error_reporting(E_ALL);
$warn = [];
set_error_handler(function ($n, $m) use (&$warn) { $warn[] = $m; return true; });

$atoms = ['&', '<', '>', '"', "'", ';', '#', 'x', 'X', '&amp;', '&#', '&#x', '&lt;', '&#039;', '&#39;', '&#x27;', '&#0;', '&#00000065;', '&#x110000;', '&#xD800;', '&#1114112;', '&#12345678;', '&#x1234567;', '&amp;lt;', '&nbsp;', '&bogus;', '&frac12;', '&sup2;', '&there4;', '&a;', '&abcdefghi;', '&abcdefgh123;', '&AMP;', '&apos;', ' ', "\n", "\t", "\0", "\v", "\f", '0', '1', '9', '-', '+', '.', 'E', 'e', 'a', 'Zz', '_', '/', ':', '{', '}', 'é', '漢', '😀', "\xc3", "\x80", "\xe0\x80\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xf0\x9f\x98", "\xc0\xaf", "\xff", str_repeat('plain text ', 5), str_repeat('x', 31), 'N;', 'i:5;', 's:3:"abc";', 'a:0:{}', 'O:8:"stdClass":0:{}', 'b:1;', 'd:0.5;', 'E:3:"A:B";', '</', '<pre', '[code', '~', '%'];
$str = function () use ($atoms) {
	$s = '';
	for ($n = mt_rand(0, mt_rand(0, 1) ? 3 : 12); $n > 0; $n--) $s .= $atoms[mt_rand(0, count($atoms) - 1)];
	return $s;
};
$scalar = function () use ($str) {
	switch (mt_rand(0, 9)) {
		case 0: return mt_rand(-5, 5);
		case 1: return null;
		case 2: return (bool) mt_rand(0, 1);
		case 3: return [1.5, -0.0, 1e100, -2.7, 1e18][mt_rand(0, 4)];
		case 4: return [PHP_INT_MIN, PHP_INT_MAX, -PHP_INT_MAX][mt_rand(0, 2)];
		case 5: return ['12', '-7', '12abc', ' 5', '+3', '1e3', '0x1A', '007', '9223372036854775808', '-', '123456789012345678', '1234567890123456789'][mt_rand(0, 11)];
		default: return $str();
	}
};
$key = fn() => ['a', 'b', '1', 1, 0, '', 'x y', null, 1.5, true, '01', -1, '-1'][mt_rand(0, 12)];
$tree = function ($d) use (&$tree, $key, $scalar) {
	if ($d === 0 || !mt_rand(0, 4)) return $scalar();
	$a = [];
	for ($n = mt_rand(0, 5); $n > 0; $n--) { $k = $key(); if (is_float($k) || $k === null || is_bool($k)) $k = 'a'; $a[$k] = $tree($d - 1); }
	return $a;
};
$arr = function () use ($tree) { $t = $tree(3); return is_array($t) ? $t : ['a' => $t]; };
class Str { function __construct(public $s) {} function __toString() { return $this->s; } }
class Wild_Block extends WP_Block_Type {}
$any = fn() => mt_rand(0, 11) ? $scalar() : [new Str('<b>&'), $arr(), new ArrayObject([1])][mt_rand(0, 2)];

$calls = [
	'esc_html' => fn() => [$any()],
	'esc_attr' => fn() => [$any()],
	'wp_check_invalid_utf8' => fn() => [$any(), (bool) mt_rand(0, 1)],
	'_wp_specialchars' => fn() => [$any(), [ENT_QUOTES, ENT_NOQUOTES, ENT_COMPAT, 'single', 'double', false, ENT_XML1, 99][mt_rand(0, 7)], [false, false, 'UTF-8', 'ISO-8859-1'][mt_rand(0, 3)], (bool) mt_rand(0, 1)],
	'sanitize_key' => fn() => [$any()],
	'utf8_uri_encode' => fn() => [$str(), [0, 0, 1, 5, 20, -3, '7'][mt_rand(0, 6)], (bool) mt_rand(0, 1)],
	'is_serialized' => fn() => [mt_rand(0, 3) ? $any() : serialize($tree(2)) . (mt_rand(0, 2) ? '' : $str()), [true, true, false, 1, 0][mt_rand(0, 4)]],
	'maybe_unserialize' => fn() => [mt_rand(0, 2) ? $any() : serialize($tree(2))],
	'_wp_array_get' => fn() => [mt_rand(0, 9) ? $arr() : $scalar(), mt_rand(0, 9) ? array_map(fn() => $key(), array_fill(0, mt_rand(0, 3), 0)) : $scalar(), $scalar()],
	'wp_is_numeric_array' => fn() => [mt_rand(0, 5) ? $arr() : $any()],
	'absint' => fn() => [$any()],
	'block_has_support' => function () use ($arr, $key, $scalar) {
		$c = mt_rand(0, 1) ? 'WP_Block_Type' : 'Wild_Block';
		$t = new $c('t/t');
		$t->supports = mt_rand(0, 5) ? $arr() : null;
		return [mt_rand(0, 9) ? $t : [null, new stdClass, 'x'][mt_rand(0, 2)], mt_rand(0, 1) ? array_map(fn() => $key(), array_fill(0, mt_rand(0, 3), 0)) : $key(), [false, true, [], null][mt_rand(0, 3)]];
	},
	'_wptexturize_pushpop_element' => null,
	'apply_filters' => fn() => [['wrf_none', '12', 'wrf_hooked', 'wrf_nested'][mt_rand(0, 3)], $any(), ...array_map(fn() => $scalar(), array_fill(0, mt_rand(0, 3), 0))],
	'do_action' => fn() => [['wrf_none', '34', 'wrf_act'][mt_rand(0, 2)], ...array_map(fn() => $scalar(), array_fill(0, mt_rand(0, 3), 0))],
];
$seen = [];
add_filter('wrf_hooked', fn($v, ...$r) => [$v, $r, current_filter()], 10, 3);
add_filter('wrf_nested', fn($v) => apply_filters('wrf_hooked', $v, 1), 5);
add_action('wrf_act', function (...$a) use (&$seen) { $seen[] = $a; }, 10, 9);
/* Site-wide filters are switched on and off so both routes are taken. */
$toggles = [['esc_html', fn($s) => "[$s]"], ['attribute_escape', 'strtoupper'], ['sanitize_key', 'strrev'], ['pre_option_blog_charset', fn() => 'ISO-8859-1'], ['all', '__return_null'], ['option_blog_charset', fn() => 'ISO-8859-1']];
$names = array_keys($calls);
for ($i = 0; $i < $cases; $i++) {
	if ($i % 50 === 0) { foreach ($toggles as [$h, $f]) remove_filter($h, $f); if (!mt_rand(0, 3)) add_filter(...$toggles[mt_rand(0, 5)]); }
	$f = $names[mt_rand(0, count($names) - 1)];
	$warn = []; $seen = [];
	try {
		if ($f === '_wptexturize_pushpop_element') {
			$stack = array_slice(['pre', 'code'], 0, mt_rand(0, 2));
			$t = [ '<pre', '</pre>', '<code class="a">', '</code>', '</ pre>', '<b>', '</b>', '[x y]', '[/x]', '< a>', ' /', '<', '', '/', '<pre>', '[code]', $str()][mt_rand(0, 16)];
			$r = [$f($t, $stack, ['pre', 'code', 'x']), $stack];
			$a = [$t];
		} else {
			$a = $calls[$f]();
			$r = $f(...$a);
		}
	} catch (Throwable $e) { $r = get_class($e) . $e->getMessage(); }
	echo $i, ' ', $f, ' ', md5(serialize($a)), ' ', bin2hex(serialize([$r, $warn, $seen])), "\n";
}
echo 'counters ', serialize(array_intersect_key($GLOBALS['wp_filters'] + $GLOBALS['wp_actions'], array_flip(['wrf_none', '12', '34', 'wrf_hooked', 'wrf_nested', 'wrf_act', 'esc_html', 'attribute_escape', 'sanitize_key']))), ' ', serialize($GLOBALS['wp_current_filter']), "\n";
if (function_exists('wp_red_fox_status')) fwrite(STDERR, json_encode(array_map(fn($f) => [$f['active'], $f['native'], $f['php'], $f['mismatches']], wp_red_fox_status()['functions'])) . "\n");
