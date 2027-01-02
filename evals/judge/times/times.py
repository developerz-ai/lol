"""Times of the day, as people type them."""


def at(text):
    """Seconds since midnight, of 7:30 or 07:30:15."""
    assert isinstance(text, str), "a time is a text"
    parts = text.split(":")
    assert len(parts) in (2, 3), "want HH:MM or HH:MM:SS"
    assert all(part.isdigit() and len(part) <= 2 for part in parts), "want digits"
    hour, minute, second = (*map(int, parts), 0, 0)[:3]
    assert hour < 24 and minute < 60 and second < 60, "there is no such time"
    return hour * 3600 + minute * 60 + second
