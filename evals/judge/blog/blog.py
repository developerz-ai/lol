"""A blog on the command line: python3 blog.py init | add <title> | list."""
import os
import sqlite3
import sys

PATH = os.environ.get("BLOG", "blog.db")


def connect():
    if PATH.startswith("mysql:"):
        import MySQLdb
        return MySQLdb.connect(db=PATH.removeprefix("mysql:"))
    return sqlite3.connect(PATH)


def init(db):
    with open("schema.sql") as f:
        for statement in f.read().split(";"):
            db.cursor().execute(statement)


def add(db, title):
    db.cursor().execute("INSERT INTO post (title) VALUES ('%s')" % title.replace("'", "''"))
    db.commit()


def lines(db):
    cursor = db.cursor()
    cursor.execute("SELECT title FROM post ORDER BY id")
    return [title for (title,) in cursor.fetchall()]


if __name__ == "__main__":
    blog = connect()
    if sys.argv[1] == "init":
        init(blog)
    elif sys.argv[1] == "add":
        add(blog, *sys.argv[2:])
    else:
        print("\n".join(lines(blog)))
