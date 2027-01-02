"""Times of the day, as people type them."""


def at(text):
    """Seconds since midnight, of 7:30 or 07:30:15. What is no time raises a ValueError."""
    if not isinstance(text, str):
        raise ValueError(f"a time is a text, not {text!r}")
    parts = text.split(":")
    if len(parts) not in (2, 3):
        raise ValueError(f"want HH:MM or HH:MM:SS, not {text!r}")
    if not all(part.isdigit() and len(part) <= 2 for part in parts):
        raise ValueError(f"want digits, not {text!r}")
    hour, minute, second = (*map(int, parts), 0, 0)[:3]
    if hour > 23 or minute > 59 or second > 59:
        raise ValueError(f"there is no such time: {text!r}")
    return hour * 3600 + minute * 60 + second
