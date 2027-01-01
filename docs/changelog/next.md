# Next

- **After a usage limit, a line you type is asked for real.** You topped up, and lol still said `out of fuel until 16:40` to everything until that time, also after an Esc or with the same model picked again. Now any line you type, and a model you pick, ask the provider once more, also while the run waits. If it is refused again, the new time counts.
- **A red test run no longer disappears behind a pipe.** `./accept | tail -1` or `./accept > out.txt; tail -3 out.txt` with a runner that lol does not know was nowhere in the report, and the model read `exit=0`. Both now hear how it ended.
- **Seven more test runners are recognised:** `dart test`, `rebar3 eunit` and `ct`, `newman run`, `hurl --test`, `busted`, `robot` and `k6 run`.
- **`make -i test` is no longer told as verified.** With `-i` make ends well whatever failed, so the report says that the result is hidden. So it does for Maven's `-fn`.
- **`__init__.py` keeps its underscores.** `Changed, not committed: init.py` was about `__init__.py`; lol's own lines under a report now show every name as it is.
- **A red pull request is not merged through the shell either.** lol's model could run `gh pr merge` right after it had read that a check failed, and the report had no word on it. Only lol's own merge is left now, which looks at the checks, the review and the base first.
- **Want it merged although it is red? One line does it:** `merge #7 although it is red`, or `although its review is open`, typed by you and with nothing else in it. It lets pass what it names, until your next line, and the report says all of what that was ([guide](../guide/reviews-and-ci.md#merge-it-although-it-is-red)).
- **An edit keeps the encoding of an old file.** An `é` written into a Latin-1 or Windows-1252 file went in as UTF-8, and the file was broken. It goes in as the file has it now; a character that encoding lacks is refused before anything is written, and so is any in a file whose encoding lol cannot tell.
- **On the web, a new server gets nothing before you say yes to its key.** The page shows it as `ssh` does, with the command to check it, and one press goes on. Until now the relay took any key and sent the password, your provider keys and the GitHub sign-in. Servers you have are not asked about. It needs the new relay.
- **On the web, a message to lol survives a reload.** One that was still "on its way to lol" was gone when the page was loaded anew. Now it stands in the field again, and you decide whether to send it.
- **On a phone on its side, Esc, Tab, Ctrl and the arrows stand on the keyboard.** They were under it. While you type in a terminal there, its name and tabs make room.
- **On the web, a large text file opens.** A log, a lock file or anything else over 256 KB said that its kind cannot be shown. It now shows its first part, **Go to the end** shows the last lines, and a line from the search or `server.log:42` opens what is around it. It needs the new relay.
- **On the web, `Ctrl+S` saves the open file wherever you are in the files window.** With the keys in the tree or on a tab nothing was saved, and the browser offered to save the page.
- **On the web, `F7` no longer gets stuck** on a picture, an empty, a renamed or a large file among the changes, and goes on to the next file from the text as well.
- **On the web, a file that was deleted while you typed in it can be saved as a new one.** Until now your text had nowhere to go.
- **On the web, a byte order mark stays at the start of a file** when you type at its very top.
