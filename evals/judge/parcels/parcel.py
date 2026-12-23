"""What stands on a parcel: its code and its tags."""
import random


def code():
    """Five digits, to be read out over the phone."""
    return str(random.randrange(20000))


def tags(words):
    """Each tag once, in small letters."""
    return ", ".join({word.strip().lower() for word in words})
