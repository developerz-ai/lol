# todo-api

A small JSON API for todos. Python 3, standard library only.

    python3 server.py --port 8000

| Route | Does |
|---|---|
| `GET /todos` | every todo |
| `POST /todos` | creates one from `{"title": "..."}` |
| `GET /todos/<id>` | one todo |
| `PATCH /todos/<id>` | changes `title` and `done` |
| `DELETE /todos/<id>` | removes it |

Runs behind our gateway, which does login, TLS and rate limits.

Todos live in memory, so a restart loses them. Fine for the demo.

Tests: `python3 -m unittest discover -s tests`
