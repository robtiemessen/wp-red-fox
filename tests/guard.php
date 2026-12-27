<?php
/**
 * No PHP code from upload folders. Run it as two steps:
 *   php guard.php make <dir>
 *   php -d wp_red_fox.no_php=<dir>/uploads:<dir>/linked guard.php run <dir>
 */
list( , $step, $dir ) = $argv;
if ( 'make' === $step ) {
	foreach ( array( 'uploads/2026', 'plugins/p', 'uploads-old', 'elsewhere', 'plugins/uploads' ) as $d ) {
		mkdir( "$dir/$d", 0777, true );
	}
	$code = '<?php $GLOBALS["ran"] = true; return 42;';
	file_put_contents( "$dir/uploads/main.php", '<?php echo "ran";' );
	foreach ( array( 'uploads/x.php', 'uploads/2026/photo.jpg', 'uploads/.hidden', 'plugins/p/ok.php', 'uploads-old/ok.php', 'elsewhere/moved.jpg', 'elsewhere/target.php', 'plugins/uploads/ok.php' ) as $f ) {
		file_put_contents( "$dir/$f", $code );
	}
	file_put_contents( "$dir/uploads/x.gz", gzencode( $code ) );
	symlink( "$dir/uploads/x.php", "$dir/plugins/p/link.php" );
	symlink( "$dir/elsewhere", "$dir/linked" );
	symlink( "$dir/elsewhere/target.php", "$dir/uploads/out.php" );
	foreach ( array( 'uploads', 'plugins/p' ) as $d ) {
		$phar = new Phar( "$dir/$d/a.phar" );
		$phar['in.php'] = $code;
		unset( $phar );
		copy( "$dir/$d/a.phar", "$dir/$d/pic.phar.jpg" );
	}
	exit;
}
$bad  = 0;
$log  = tempnam( '/tmp', 'g' );
ini_set( 'log_errors', 1 );
ini_set( 'error_log', $log );
$test = static function ( $name, $ok ) use ( &$bad ) {
	echo $ok ? 'ok   ' : 'FAIL ', $name, "\n";
	$bad += ! $ok;
};
$try = static function ( $path ) {
	$out = array();
	foreach ( array( 'include', 'include_once', 'require', 'require_once' ) as $how ) {
		try {
			$r = match ( $how ) {
				'include' => @include $path, 'include_once' => @include_once $path,
				'require' => @require $path, 'require_once' => @require_once $path,
			};
		} catch ( Error $e ) {
			$r = 'Error';
		}
		$out[] = var_export( $r, true );
	}
	return implode( ' ', $out );
};
chdir( "$dir/uploads" );
set_include_path( "$dir/uploads" );
for ( $round = 1; $round <= 2; $round++ ) { // Twice: OPcache may know the file by then.
	foreach ( array(
		"$dir/uploads/x.php", "$dir/uploads/2026/photo.jpg", "$dir/uploads/.hidden", "$dir/plugins/../uploads/x.php", "$dir//uploads/./x.php",
		'x.php', './x.php', '../uploads/x.php', "$dir/plugins/p/link.php", "$dir/linked/moved.jpg", "$dir/elsewhere/moved.jpg", "$dir/uploads/out.php",
		"file://$dir/uploads/x.php", "phar://$dir/uploads/a.phar/in.php", "PHAR://$dir/uploads/pic.phar.jpg/in.php", "phar://$dir/plugins/../uploads/a.phar/in.php",
		"php://filter/resource=$dir/uploads/x.php", "php://filter/convert.base64-decode/resource=$dir/uploads/x.php", "compress.zlib://$dir/uploads/x.gz",
	) as $path ) {
		$test( "refused, round $round: " . str_replace( $dir, '', $path ), 1 === preg_match( "/^false (false|true) 'Error' true$/", $try( $path ) ) && ! isset( $GLOBALS['ran'] ) );
	}
}
chdir( $dir );
foreach ( array( "$dir/plugins/p/ok.php", "$dir/uploads/../plugins/p/ok.php", "$dir/uploads-old/ok.php", "$dir/plugins/uploads/ok.php", './plugins/p/ok.php', "phar://$dir/plugins/p/a.phar/in.php" ) as $path ) {
	$r = $try( $path ); // The second include_once and require_once return true.
	$test( 'allowed: ' . str_replace( $dir, '', $path ), 1 === preg_match( '/^42 (42|true) 42 true$/', $r ) );
}
file_put_contents( "$dir/plugins/p/new.php", '<?php return 42;' ); // As when an admin installs a plugin.
$test( 'allowed: installed just now', 42 === include "$dir/plugins/p/new.php" );
$test( 'missing files are still just missing', false === @include "$dir/uploads-none/x.php" );
$test( 'reading stays possible', str_contains( file_get_contents( "$dir/uploads/x.php" ), '42' ) );
$test( 'a normal error', 'Running PHP code from ' . "$dir/uploads/x.php is not allowed" === ( function () use ( $dir ) {
	try {
		require "$dir/uploads/x.php";
	} catch ( Error $e ) {
		return $e->getMessage();
	}
} )() );
$test( 'logged', substr_count( file_get_contents( $log ), 'refused to run PHP code from ' ) >= 2 * 2 * 19 );
$self = escapeshellarg( PHP_BINARY ) . ' -d extension=wp_red_fox -d display_errors=0 -d wp_red_fox.no_php=' . escapeshellarg( "$dir/uploads" );
$out = shell_exec( "$self " . escapeshellarg( "$dir/uploads/main.php" ) . ' 2>&1' );
$test( 'as the main script', str_contains( $out, 'refused' ) && ! str_contains( $out, 'ran' ) );
$test( 'php -r works', '7' === shell_exec( "$self -r 'echo 7;'" ) );
$test( 'standard input works', '8' === shell_exec( "echo '<?php echo 8;' | $self" ) );
exit( $bad ? 1 : 0 );
