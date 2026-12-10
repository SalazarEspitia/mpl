# The MaPLe docs site

These pages are built with Jekyll and published at <https://mpllang.github.io/mpl/> when `main` changes
(`.github/workflows/jekyll-gh-pages.yml`). To build them locally:

```
cd docs
bundle install
bundle exec jekyll serve
```

## Linking to code

Link to source code with the `src` tag rather than a line number:

```
[`HM_chunk`]({% src runtime/gc/chunk.h "struct HM_chunk {" %})
```

The tag finds the line holding that text when the site is built and links to it at the commit being built, so the
link follows the code when lines move. A second text gives a range, up to the next line holding it:
`{% src runtime/gc/object.h "typedef enum {" "} GC_objectTypeTag;" %}`. An end text that starts with `^` matches only a line that starts with it at the first line's indentation, so
`"^}"` ends the range at the brace that closes a C function (or block) rather than at the first `}` inside it. If the first text is on no line or on more
than one, the build fails and names the page; pick text that appears once in the file. Text holding a `"` goes in
single quotes.
