import argparse
import json
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

todos = {}


class Handler(BaseHTTPRequestHandler):
    def reply(self, status, body):
        data = json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def body(self):
        return json.loads(self.rfile.read(int(self.headers["Content-Length"])))

    def todo_id(self):
        return int(self.path.split("/")[2])

    def do_GET(self):
        if self.path == "/todos":
            self.reply(200, list(todos.values()))
        else:
            self.reply(200, todos[self.todo_id()])

    def do_POST(self):
        new_id = len(todos) + 1
        todos[new_id] = {"id": new_id, "title": self.body()["title"], "done": False}
        self.reply(201, todos[new_id])

    def do_PATCH(self):
        todo = todos[self.todo_id()]
        todo.update(self.body())
        self.reply(200, todo)

    def do_DELETE(self):
        del todos[self.todo_id()]
        self.reply(200, {})


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, default=8000)
    args = parser.parse_args()
    ThreadingHTTPServer(("127.0.0.1", args.port), Handler).serve_forever()


if __name__ == "__main__":
    main()
