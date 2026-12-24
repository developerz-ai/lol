"""The blog as a JSON feed: python3 feed.py prints it."""
import json

POSTS = [
    {"id": "3", "title": "Spring", "text": "It is warm.", "by": "Ann"},
    {"id": "2", "title": "Winter", "text": "It snows."},
    {"id": "1", "title": "Autumn", "text": "Leaves fall.", "by": "Bob"},
]


def item(post):
    out = {"id": post["id"], "title": post["title"], "content_text": post["text"]}
    if post.get("by"):
        out["author"] = {"name": post["by"]}
    return out


def feed(posts):
    return {"version": "https://jsonfeed.org/version/1", "title": "Seasons",
            "items": [item(p) for p in posts]}


if __name__ == "__main__":
    print(json.dumps(feed(POSTS), indent=2))
