<?php
// Asks PHP-FPM for its ping page, as a web server would.
$fpm = @stream_socket_client( 'unix:///run/php-fpm.sock', $code, $message, 3 ) or exit( 1 );
stream_set_timeout( $fpm, 3 );
$record = fn( $type, $data ) => pack( 'CCnnCC', 1, $type, 1, strlen( $data ), 0, 0 ) . $data;
$params = '';
foreach ( array( 'REQUEST_METHOD' => 'GET', 'SCRIPT_NAME' => '/fpm-ping', 'SCRIPT_FILENAME' => '/fpm-ping' ) as $name => $value ) {
	$params .= chr( strlen( $name ) ) . chr( strlen( $value ) ) . $name . $value;
}
fwrite( $fpm, $record( 1, "\0\1\0\0\0\0\0\0" ) . $record( 4, $params ) . $record( 4, '' ) . $record( 5, '' ) );
exit( str_contains( (string) stream_get_contents( $fpm ), 'pong' ) ? 0 : 1 );
