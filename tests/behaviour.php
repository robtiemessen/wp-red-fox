<?php
/* Things plugins and tools rely on around the patched functions. */
$_SERVER['HTTP_HOST'] = 'localhost'; $_SERVER['REQUEST_URI'] = '/';
require "$argv[1]/wp-load.php";
$fail = 0;
function ok($c, $m) { global $fail; echo $c ? 'ok   ' : 'FAIL ', $m, "\n"; $fail += !$c; }
$r = new ReflectionFunction('esc_html');
ok($r->isUserDefined() && str_ends_with($r->getFileName(), 'formatting.php') && str_contains($r->getDocComment(), 'Escaping for HTML'), 'reflection sees the PHP function');
ok(is_callable('esc_html') && array_map('esc_html', ['<', 'a']) === ['&lt;', 'a'] && call_user_func('esc_html', '&') === '&amp;', 'usable as a callback');
ok((esc_html(...))('<') === '&lt;', 'first-class callable');
add_filter('esc_html', $f = function ($s, $t) use (&$bt) { $bt = array_column(debug_backtrace(), 'function'); return "$s|$t"; }, 10, 2);
ok(esc_html('<') === '&lt;|<', 'filter added at runtime is honoured');
ok(array_slice($bt, 1, 3) === ['apply_filters', 'apply_filters', 'esc_html'], 'backtrace is unchanged');
remove_filter('esc_html', $f);
ok(esc_html('<') === '&lt;', 'filter removal is honoured');
add_filter('t', function () { throw new Exception('x'); });
try { apply_filters('t', 1); ok(false, 'exception'); } catch (Exception $e) { ok($e->getTrace()[1]['function'] === 'apply_filters', 'exceptions propagate'); }
array_pop($GLOBALS['wp_current_filter']);
$n = did_filter('nobody'); $o = new stdClass; $v = [1, $o];
ok(apply_filters('nobody', $v, 2) === $v && did_filter('nobody') === $n + 1, 'value passthrough and did_filter()');
do_action('nobody_act', 1); do_action('nobody_act');
ok(did_action('nobody_act') === 2, 'did_action()');
try { esc_html(); ok(false, 'arity'); } catch (ArgumentCountError $e) { ok(str_contains($e->getMessage(), 'esc_html()'), 'ArgumentCountError'); }
$a = ['k' => ['v' => [1]]]; $g = _wp_array_get($a, ['k', 'v']); $g[] = 2;
ok($a === ['k' => ['v' => [1]]], 'results are copy-on-write');
$x = 5; $ref = &$x; ok(apply_filters('nobody', $ref) === 5 && $x === 5, 'references untouched');
$big = str_repeat('é<&', 200000); ok(strlen(esc_html($big)) === 200000 * 11, 'large strings');
$fib = new Fiber(fn() => Fiber::suspend(esc_html('<'))); ok($fib->start() === '&lt;', 'inside a fiber');
for ($i = 0; $i < 300; $i++) { apply_filters("n$i", str_repeat('z', $i)); esc_attr("\"$i"); }
gc_collect_cycles(); $m = memory_get_usage();
for ($i = 0; $i < 30000; $i++) { apply_filters('nobody', [$i]); esc_attr("\"$i"); sanitize_key("A $i"); is_serialized(" i:$i; "); utf8_uri_encode("é$i"); maybe_unserialize("s$i "); }
ok(memory_get_usage() - $m < 4096, 'no leaks');
exit($fail ? 1 : 0);
