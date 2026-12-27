<?php
/**
 * Plugin Name: wp_red_fox object cache
 * Description: Keeps the WordPress object cache in a memory-mapped file shared by all PHP processes of this container.
 *
 * Managed by the container (WP_OBJECT_CACHE=on|off). An object-cache.php of another plugin is never replaced.
 */

defined( 'ABSPATH' ) || exit;

/*
 * Without the extension or its cache file, WordPress uses its own cache. An early "return" would
 * not do: PHP declares top-level functions before it runs the file.
 */
if ( function_exists( 'wp_red_fox_cache_stats' ) && wp_red_fox_cache_stats() ) :

function wp_cache_init() {
	$GLOBALS['wp_object_cache'] = new WP_Object_Cache();
}
function wp_cache_add( $key, $data, $group = '', $expire = 0 ) {
	return $GLOBALS['wp_object_cache']->add( $key, $data, $group, (int) $expire );
}
function wp_cache_add_multiple( array $data, $group = '', $expire = 0 ) {
	return $GLOBALS['wp_object_cache']->add_multiple( $data, $group, $expire );
}
function wp_cache_replace( $key, $data, $group = '', $expire = 0 ) {
	return $GLOBALS['wp_object_cache']->replace( $key, $data, $group, (int) $expire );
}
function wp_cache_set( $key, $data, $group = '', $expire = 0 ) {
	return $GLOBALS['wp_object_cache']->set( $key, $data, $group, (int) $expire );
}
function wp_cache_set_multiple( array $data, $group = '', $expire = 0 ) {
	return $GLOBALS['wp_object_cache']->set_multiple( $data, $group, $expire );
}
function wp_cache_get( $key, $group = '', $force = false, &$found = null ) {
	return $GLOBALS['wp_object_cache']->get( $key, $group, $force, $found );
}
function wp_cache_get_multiple( $keys, $group = '', $force = false ) {
	return $GLOBALS['wp_object_cache']->get_multiple( $keys, $group, $force );
}
function wp_cache_delete( $key, $group = '' ) {
	return $GLOBALS['wp_object_cache']->delete( $key, $group );
}
function wp_cache_delete_multiple( array $keys, $group = '' ) {
	return $GLOBALS['wp_object_cache']->delete_multiple( $keys, $group );
}
function wp_cache_incr( $key, $offset = 1, $group = '' ) {
	return $GLOBALS['wp_object_cache']->incr( $key, $offset, $group );
}
function wp_cache_decr( $key, $offset = 1, $group = '' ) {
	return $GLOBALS['wp_object_cache']->decr( $key, $offset, $group );
}
function wp_cache_flush() {
	return $GLOBALS['wp_object_cache']->flush();
}
function wp_cache_flush_runtime() {
	return $GLOBALS['wp_object_cache']->flush_runtime();
}
function wp_cache_flush_group( $group ) {
	return $GLOBALS['wp_object_cache']->flush_group( $group );
}
function wp_cache_supports( $feature ) {
	return in_array( $feature, array( 'add_multiple', 'set_multiple', 'get_multiple', 'delete_multiple', 'flush_runtime', 'flush_group' ), true );
}
function wp_cache_close() {
	return true;
}
function wp_cache_add_global_groups( $groups ) {
	$GLOBALS['wp_object_cache']->add_global_groups( $groups );
}
function wp_cache_add_non_persistent_groups( $groups ) {
	$GLOBALS['wp_object_cache']->add_non_persistent_groups( $groups );
}
function wp_cache_switch_to_blog( $blog_id ) {
	$GLOBALS['wp_object_cache']->switch_to_blog( $blog_id );
}
function wp_cache_reset() {
	_deprecated_function( __FUNCTION__, '3.5.0', 'wp_cache_switch_to_blog()' );
	$GLOBALS['wp_object_cache']->reset();
}

/**
 * Same behaviour as the class in WordPress, with the shared cache behind the per-request array.
 */
#[AllowDynamicProperties]
class WP_Object_Cache {
	private $cache = array();
	public $cache_hits = 0;
	public $cache_misses = 0;
	protected $global_groups = array();
	private $non_persistent_groups = array();
	private $blog_prefix;
	private $multisite;
	private $salt;

	public function __construct() {
		$this->multisite   = is_multisite();
		$this->blog_prefix = $this->multisite ? get_current_blog_id() . ':' : '';
		/* Another database or table prefix is another site. */
		$this->salt = md5( DB_HOST . '|' . DB_NAME . '|' . ( $GLOBALS['table_prefix'] ?? '' ) . '|' . ( defined( 'WP_CACHE_KEY_SALT' ) ? WP_CACHE_KEY_SALT : '' ) ) . '|';
	}

	public function __get( $name ) {
		return $this->$name;
	}
	public function __set( $name, $value ) {
		$this->$name = $value;
	}
	public function __isset( $name ) {
		return isset( $this->$name );
	}
	public function __unset( $name ) {
		unset( $this->$name );
	}

	protected function is_valid_key( $key ) {
		if ( is_int( $key ) || ( is_string( $key ) && trim( $key ) !== '' ) ) {
			return true;
		}
		if ( ! function_exists( '__' ) ) {
			wp_load_translations_early();
		}
		$message = is_string( $key )
			? __( 'Cache key must not be an empty string.' )
			/* translators: %s: The type of the given cache key. */
			: sprintf( __( 'Cache key must be an integer or a non-empty string, %s given.' ), gettype( $key ) );
		_doing_it_wrong( sprintf( '%s::%s', __CLASS__, debug_backtrace( DEBUG_BACKTRACE_IGNORE_ARGS, 2 )[1]['function'] ), $message, '6.1.0' );
		return false;
	}

	protected function _exists( $key, $group ) {
		return isset( $this->cache[ $group ] ) && ( isset( $this->cache[ $group ][ $key ] ) || array_key_exists( $key, $this->cache[ $group ] ) );
	}

	private function id( $key, $group ) {
		return $this->multisite && ! isset( $this->global_groups[ $group ] ) ? $this->blog_prefix . $key : $key;
	}

	/* The length keeps group "a" + key "b|c" apart from group "a|b" + key "c". */
	private function prefix( $group ) {
		return $this->salt . strlen( $group ) . '|' . $group . '|';
	}

	public function add( $key, $data, $group = 'default', $expire = 0 ) {
		if ( wp_suspend_cache_addition() || ! $this->is_valid_key( $key ) ) {
			return false;
		}
		$group = $group ? $group : 'default';
		$id    = $this->id( $key, $group );
		if ( $this->_exists( $id, $group ) ) {
			return false;
		}
		if ( ! isset( $this->non_persistent_groups[ $group ] ) && $expire >= 0 ) {
			if ( ! wp_red_fox_cache_set( $this->prefix( $group ) . $id, $data, $expire, 1 ) ) {
				/* Either somebody else has it already, or it cannot be shared (too large, closures). */
				wp_red_fox_cache_get( $this->prefix( $group ) . $id, $found );
				if ( $found ) {
					return false;
				}
			}
		}
		$this->cache[ $group ][ $id ] = is_object( $data ) ? clone $data : $data;
		return true;
	}

	public function add_multiple( array $data, $group = '', $expire = 0 ) {
		$values = array();
		foreach ( $data as $key => $value ) {
			$values[ $key ] = $this->add( $key, $value, $group, (int) $expire );
		}
		return $values;
	}

	public function replace( $key, $data, $group = 'default', $expire = 0 ) {
		if ( ! $this->is_valid_key( $key ) ) {
			return false;
		}
		$this->load( $this->id( $key, $group ? $group : 'default' ), $group ? $group : 'default', false, $found );
		return $found ? $this->set( $key, $data, $group, $expire ) : false;
	}

	public function set( $key, $data, $group = 'default', $expire = 0 ) {
		if ( ! $this->is_valid_key( $key ) ) {
			return false;
		}
		$group = $group ? $group : 'default';
		$id    = $this->id( $key, $group );
		if ( is_object( $data ) ) {
			$data = clone $data;
		}
		$this->cache[ $group ][ $id ] = $data;
		if ( ! isset( $this->non_persistent_groups[ $group ] ) ) {
			if ( $expire < 0 ) {
				wp_red_fox_cache_delete( $this->prefix( $group ) . $id );
			} else {
				wp_red_fox_cache_set( $this->prefix( $group ) . $id, $data, $expire );
			}
		}
		return true;
	}

	public function set_multiple( array $data, $group = '', $expire = 0 ) {
		$values = array();
		foreach ( $data as $key => $value ) {
			$values[ $key ] = $this->set( $key, $value, $group, (int) $expire );
		}
		return $values;
	}

	private function load( $id, $group, $force, &$found ) {
		if ( ( ! $force || isset( $this->non_persistent_groups[ $group ] ) ) && $this->_exists( $id, $group ) ) {
			$found = true;
		} elseif ( isset( $this->non_persistent_groups[ $group ] ) ) {
			$found = false;
		} else {
			$value = wp_red_fox_cache_get( $this->prefix( $group ) . $id, $found );
			if ( $found ) {
				$this->cache[ $group ][ $id ] = $value;
			} elseif ( $force ) {
				unset( $this->cache[ $group ][ $id ] );
			}
		}
	}

	public function get( $key, $group = 'default', $force = false, &$found = null ) {
		if ( ! $this->is_valid_key( $key ) ) {
			return false;
		}
		$group = $group ? $group : 'default';
		$id    = $this->multisite && ! isset( $this->global_groups[ $group ] ) ? $this->blog_prefix . $key : $key;
		if ( $force || ! isset( $this->cache[ $group ][ $id ] ) ) {
			$this->load( $id, $group, $force, $found );
			if ( ! $found ) {
				++$this->cache_misses;
				return false;
			}
		}
		$found = true;
		++$this->cache_hits;
		$value = $this->cache[ $group ][ $id ];
		return is_object( $value ) ? clone $value : $value;
	}

	public function get_multiple( $keys, $group = 'default', $force = false ) {
		$values = array();
		foreach ( $keys as $key ) {
			$values[ $key ] = $this->get( $key, $group, $force );
		}
		return $values;
	}

	public function delete( $key, $group = 'default', $deprecated = false ) {
		if ( ! $this->is_valid_key( $key ) ) {
			return false;
		}
		$group   = $group ? $group : 'default';
		$id      = $this->id( $key, $group );
		$existed = $this->_exists( $id, $group );
		unset( $this->cache[ $group ][ $id ] );
		if ( ! isset( $this->non_persistent_groups[ $group ] ) ) {
			$existed = wp_red_fox_cache_delete( $this->prefix( $group ) . $id ) || $existed;
		}
		return $existed;
	}

	public function delete_multiple( array $keys, $group = '' ) {
		$values = array();
		foreach ( $keys as $key ) {
			$values[ $key ] = $this->delete( $key, $group );
		}
		return $values;
	}

	public function incr( $key, $offset = 1, $group = 'default' ) {
		if ( ! $this->is_valid_key( $key ) ) {
			return false;
		}
		$group  = $group ? $group : 'default';
		$id     = $this->id( $key, $group );
		$offset = (int) $offset;
		$shared = ! isset( $this->non_persistent_groups[ $group ] );
		$value  = $shared ? wp_red_fox_cache_incr( $this->prefix( $group ) . $id, $offset ) : false;
		if ( false === $value ) { /* not there, or not stored as an integer */
			$this->load( $id, $group, $shared, $found );
			if ( ! $found ) {
				return false;
			}
			$value = $this->cache[ $group ][ $id ];
			$value = max( 0, ( is_numeric( $value ) ? $value : 0 ) + $offset );
			if ( $shared ) {
				wp_red_fox_cache_set( $this->prefix( $group ) . $id, $value );
			}
		}
		return $this->cache[ $group ][ $id ] = $value;
	}

	public function decr( $key, $offset = 1, $group = 'default' ) {
		return $this->incr( $key, -(int) $offset, $group );
	}

	public function flush() {
		$this->cache = array();
		return wp_red_fox_cache_flush();
	}

	public function flush_runtime() {
		$this->cache = array();
		return true;
	}

	public function flush_group( $group ) {
		unset( $this->cache[ $group ] );
		if ( ! isset( $this->non_persistent_groups[ $group ] ) ) {
			wp_red_fox_cache_delete_prefix( $this->prefix( $group ) );
		}
		return true;
	}

	public function add_global_groups( $groups ) {
		$this->global_groups = array_merge( $this->global_groups, array_fill_keys( (array) $groups, true ) );
	}

	public function add_non_persistent_groups( $groups ) {
		$this->non_persistent_groups = array_merge( $this->non_persistent_groups, array_fill_keys( (array) $groups, true ) );
	}

	public function switch_to_blog( $blog_id ) {
		$this->blog_prefix = $this->multisite ? (int) $blog_id . ':' : '';
	}

	public function reset() {
		_deprecated_function( __FUNCTION__, '3.5.0', 'WP_Object_Cache::switch_to_blog()' );
		foreach ( array_keys( $this->cache ) as $group ) {
			if ( ! isset( $this->global_groups[ $group ] ) ) {
				unset( $this->cache[ $group ] );
			}
		}
	}

	public function stats() {
		$s = wp_red_fox_cache_stats();
		echo '<p>';
		echo "<strong>Cache Hits:</strong> {$this->cache_hits}<br />";
		echo "<strong>Cache Misses:</strong> {$this->cache_misses}<br />";
		if ( $s ) {
			echo "<strong>Shared:</strong> {$s['entries']} entries, " . size_format( $s['used'] ) . ' of ' . size_format( $s['size'] ) . '<br />';
		}
		echo '</p><ul>';
		foreach ( $this->cache as $group => $cache ) {
			echo '<li><strong>Group:</strong> ' . esc_html( $group ) . ' - ( ' . number_format( strlen( serialize( $cache ) ) / KB_IN_BYTES, 2 ) . 'k )</li>';
		}
		echo '</ul>';
	}
}

endif;
