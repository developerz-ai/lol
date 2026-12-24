"""jobs 1.1: runs a job and says how it went."""
VERSION = "1.1"


def run(name, job):
    try:
        return f"{name}: {job()}"
    except Exception as e:
        return f"{name}: failed, {e}"
