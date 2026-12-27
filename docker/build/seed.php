<?php
/* Content for the training run. */
$_SERVER['HTTP_HOST'] = 'localhost:8099'; $_SERVER['REQUEST_URI'] = '/';
define( 'WP_INSTALLING', true );
require $argv[1] . '/wp-load.php';
require_once ABSPATH . 'wp-admin/includes/upgrade.php';
wp_install( 'Train', 'admin', 'a@example.test', true, '', 'train' );
$text = str_repeat( "It's a \"quoted\" paragraph -- with <strong>markup</strong>, <a href=\"https://example.test/?a=1&b=2\">links</a>, été and 漢字... ", 4 );
for ( $i = 0; $i < 25; $i++ ) {
	$c = '';
	for ( $j = 0; $j < 4 + $i % 5; $j++ ) {
		$c .= "<!-- wp:heading -->\n<h2 class=\"wp-block-heading\">Heading $j</h2>\n<!-- /wp:heading -->\n\n<!-- wp:paragraph {\"align\":\"center\",\"style\":{\"spacing\":{\"margin\":{\"top\":\"1em\"}}}} -->\n<p class=\"has-text-align-center\" style=\"margin-top:1em\">$text</p>\n<!-- /wp:paragraph -->\n\n"
			. "<!-- wp:columns -->\n<div class=\"wp-block-columns\"><!-- wp:column -->\n<div class=\"wp-block-column\"><!-- wp:list -->\n<ul class=\"wp-block-list\"><!-- wp:list-item -->\n<li>one</li>\n<!-- /wp:list-item --></ul>\n<!-- /wp:list --></div>\n<!-- /wp:column --></div>\n<!-- /wp:columns -->\n\n";
	}
	if ( 0 === $i % 4 ) {
		$c = "<p>$text</p>\n\n[gallery]\n\n$text\n\n$text"; // classic content
	}
	$id = wp_insert_post( array( 'post_title' => "Post $i & \"more\"", 'post_content' => wp_slash( $c ), 'post_status' => 'publish', 'post_author' => 1, 'post_type' => $i % 6 ? 'post' : 'page', 'tags_input' => array( 'a', "t$i" ) ) );
	for ( $k = 0; $k < 4; $k++ ) {
		wp_insert_comment( array( 'comment_post_ID' => $id, 'comment_author' => "C$k", 'comment_content' => $text, 'comment_approved' => 1 ) );
	}
}
