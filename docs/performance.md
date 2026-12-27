# Performance

Measured on 27 December 2026 with [`tests/bench.sh`](../tests/bench.sh): WordPress 7.2 with its default theme, 25 posts and pages
with comments, no plugins, MariaDB in a container next to it. Everything ran in a Linux VM with 6 cores on a laptop with an
Apple M5 (arm64). Other computers give other numbers; the ratios are what matters.

- **official**: `wordpress:7.2-php8.6-apache`, as it comes (with OPcache)
- **ours, all off**: this image with `WP_RED_FOX=off`, `WP_PATCHES=off` and `WP_OBJECT_CACHE=off`, so only PHP and the web server differ
- **ours**: this image, as it comes
- **ours, page cache**: with `PAGE_CACHE=on`

## One visitor

Time to the first byte in ms, median of 40 requests. Lower is better.

| | official | ours, all off | ours | ours, page cache |
|---|---|---|---|---|
| Home page | 49.1 | 39.2 | 28.1 | 0.51 |
| Single post | 31.1 | 24.8 | 18.5 | 18.5 |
| Search | 34.7 | 29.0 | 20.9 | 20.8 |
| REST API, posts | 38.8 | 31.8 | 22.8 | 22.5 |
| Login page | 7.9 | 6.9 | 6.2 | 5.9 |
| Dashboard, logged in | 22.8 | 11.1 | 7.9 | 7.9 |
| Post list, logged in | 31.4 | 12.4 | 8.5 | 8.5 |

The page cache only applies to addresses without a query string and to visitors who aren't logged in, which is why it makes no
difference in the other rows.

## Under load

Requests per second, 8 at a time, best of 2 runs of 3 seconds. Higher is better.

| | official | ours, all off | ours | ours, page cache |
|---|---|---|---|---|
| Home page | 79 | 79 | 113 | 31093 |
| jquery.min.js | 2522 | 101364 | 114042 | 107200 |
| Small image | 64537 | 54077 | 53936 | 55168 |

The load generator and the database share the 6 cores with the web server. For pages, all of them are busy, so the
difference is smaller than for a single visitor. For a small image that is already compressed, Apache is a little faster:
Springbok checks the disk on every request to notice new uploads, and only keeps text files in memory.

## Size

Bytes sent to a browser that accepts Brotli and gzip:

| | official | ours |
|---|---|---|
| `/` | 18117 | 17492 |
| `/wp-includes/js/jquery/jquery.min.js` | 30368 | 29485 |
| `/wp-includes/css/dist/block-library/style.min.css` | 19533 | 17392 |

Memory of the container after the test, as shown by `docker stats`:

| official | ours, all off | ours | ours, page cache |
|---|---|---|---|
| 104.9MiB | 103.4MiB | 108.6MiB | 81.63MiB |

Compressed image: official 273 MB, ours 97 MB.

## Upload protection

Checking every PHP file against the [folders without PHP](../README.md#uploads-cant-run) takes about 0.2 ms per page: 13.9
instead of 13.7 ms for the home page of an empty site, 5.8 instead of 5.6 ms for the login page (medians of 320 requests).

## Measure it yourself

```bash
docker build --target build -t wrf-build . && docker build -t wrf .
sh tests/bench.sh wrf wrf-build
```

Building takes a while, because PHP is compiled twice. The benchmark itself takes about two minutes.
