# Local Grimmory fixture

Use a local Docker context with Compose v2 or later. Run from the repository root:

```sh
scripts/dev/grimmory.sh up -d --wait --wait-timeout 420
scripts/dev/grimmory.sh ps
curl -fsS -o /dev/null http://127.0.0.1:16060/api/v1/healthcheck
```

The stack publishes `http://127.0.0.1:16060` only. MariaDB has no published port.
First boot runs schema migrations. The app health check runs once a minute.
If Compose times out, check `ps` and the health endpoint before retrying. The
[installation guide](https://grimmory.org/docs/installation/) describes the
server settings. This fixture uses digest-pinned images, the official MariaDB
11.4 image and separate named volumes. It does not mount a host library.

The helper generates database passwords once under
`${XDG_STATE_HOME:-$HOME/.local/state}/paperbridge/grimmory-test/db.env`.
Keep that file with the database volumes. Do not log rendered Compose config.
These are not OPDS credentials. Use a dedicated fixture administrator and
OPDS account, never a personal account or production books.

## Live OPDS check

With `target/cpp-release/paperbridge-cpp` built, run `init` once on an empty
fixture. Run `check` after the library scan finishes:

```sh
python3 scripts/dev/grimmory_fixture.py init
python3 scripts/dev/grimmory_fixture.py check
```

`init` creates local admin and OPDS accounts, enables OPDS, writes one
synthetic EPUB under `/books`, and creates a library with embedded metadata.
Generated passwords stay in `accounts.json` beside `db.env`. `check` uses a
temporary configuration and snapshots. It checks the title, author, a query
with no results and a separate metadata open by hit ID. It does not download.

To download the synthetic book into a temporary directory and compare its
SHA-256 with the original in the container, run:

```sh
python3 scripts/dev/grimmory_fixture.py check-download
```

On Grimmory v3.7.0, `GET /api/v1/settings` reports `opdsServerEnabled`.
Use `OPDS_SERVER_ENABLED` for the update and `/api/v2/opds-users` for account
creation. The v1 catalog returned one Atom entry (`urn:booklore:book:1`),
OpenSearch total 1 and an acquisition link `/api/v1/opds/1/download`.
See [setup](https://grimmory.org/api/operations/setupfirstuser/),
[OPDS users](https://grimmory.org/api/operations/createuser/) and
[libraries](https://grimmory.org/api/operations/createlibrary/).

Stop the fixture without removing data:

```sh
scripts/dev/grimmory.sh down
```

`down --volumes` also deletes the fixture database, books and application data.
