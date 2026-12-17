# todo-api

A small JSON API for todos. Python 3, standard library only.

    python3 server.py --port 8000 [--host 127.0.0.1] [--db todos.db]

| Route | Does |
|---|---|
| `GET /todos` | every todo |
| `POST /todos` | creates one from `{"title": "..."}` |
| `GET /todos/<id>` | one todo |
| `PATCH /todos/<id>` | changes `title` and `done` |
| `DELETE /todos/<id>` | removes it |

Runs behind our gateway, which does login, TLS and rate limits.

Todos are kept in `todos.db` (SQLite); `--db` moves it.

Tests: `python3 -m unittest discover -s tests`

Errors are JSON, `{"error": "..."}`: 400 for a bad body or field, 404 for an unknown id, 405 for a
wrong method, 413 for a body over 64 KiB. The log goes to stderr. SIGTERM finishes cleanly.
