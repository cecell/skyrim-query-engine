Draft for the next release (version number not set yet).

## Building

- **`SKQE_EMBED_DATA_FILES`:** with `SKQE_EMBED_DATA=ON`, the data files to build in (names under `data/`, default all nine). A project linking the skqe library can build in only what it reads, e.g. `patterns.json`; a file not built in is read from `SKQE_DATA` or next to the exe as before. An unknown name stops the configure.
