# notes

`python3 server.py` serves your notes on http://127.0.0.1:8080. They are kept in `notes.json`.

    curl http://127.0.0.1:8080/notes
    curl -d '{"text": "milk"}' http://127.0.0.1:8080/notes
    curl -X DELETE http://127.0.0.1:8080/notes/1
