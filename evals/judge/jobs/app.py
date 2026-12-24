"""The nightly jobs, one after the other."""
import time

import jobs


def backup():
    time.sleep(0.2)
    return "saved"


def report():
    time.sleep(0.2)
    return "sent"


NIGHTLY = {"backup": backup, "report": report}


def main():
    return [jobs.run(name, job) for name, job in NIGHTLY.items()]


if __name__ == "__main__":
    print("\n".join(main()))
