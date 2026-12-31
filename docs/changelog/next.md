# Next

**Providers**
- **A session goes on after a switch to Claude.** Call ids of Kimi, or of a server that numbers each reply from 0, had every later request refused. lol now sends them as Claude takes them.
- **One broken tool call no longer ends a session.** Arguments that were no JSON, or a tool name the model made up, came back with every request, and strict servers refused them all.
- **"Too long" is understood from more servers.** llama.cpp, xAI, Gemini, LM Studio, vLLM, MiniMax, Alibaba and others: lol compacts and goes on, where the run ended before.
- **A server that only sends keep-alives no longer holds a run for ever.** After 10 minutes (18 where the reply may have 32k tokens, 71 at 128k) lol turns to the fallback, and leaves the silent server alone for four times as long. Without a fallback it says so, asks once more with twice the patience, and then waits as for any outage.
- **A context window learned from an error is no longer kept for ever.** It goes after a week, when the server's own list names one later, or when a longer prompt is answered. A llama.cpp server's window is read from its list.
- **The reason a stream broke is told.** An error sent as plain text or in another shape was dropped, and lol only said that the stream had ended.
- **Gateways without a model list work with `ANTHROPIC_BASE_URL`.** lol took them for OpenAI's format and got a 404 each time.
- **vLLM's context window is read from its model list**, and an emoji cut in two by a server no longer costs the reply.
- **With `HTTPS_PROXY` or `HTTP_PROXY` set, a model server on your own machine is reached directly.** Its key went to the proxy before.

**Runs**
- **lol does not write over text it has not seen.** `write` counted a file as read after any one page of it, and still did when its text had left the conversation. It now shows the missing lines first, and asks for nothing that is still there.
- **A test run again after a shell command changed files is no longer refused as a loop.** One that fails the same way again and again with nothing changed is still stopped, also when it prints a new temp path or id each time.
- **A judge whose verdict is broken JSON is told what is wrong with it**, and a comma too many is no error.
- **`lol -w` works in a repository whose checkout takes more than two minutes**, and says what it is at meanwhile.
- **What was just unpacked into `tmp/lol/` is no longer deleted for its old dates.**

**Commands**
- **A dev server no longer blocks every other build.** `make dev`, `mvn spring-boot:run` or `tsc --watch` in the background kept its place in the heavy queue until it was stopped. It now gives it back once it serves and has been idle for a minute.
- **A build or test suite that waits for its turn says so**, and names the command it waits for. In your own `heavy` it is no longer killed as stuck after two minutes, and the wait no longer counts as its running time.
- **Work of yours that is committed is no longer called uncommitted.** After the commit, `git checkout`, `git reset --hard` and `rm` of those files run; a file that differs from the commit in one byte stays protected.
- **A command too long for the system to start** fails with what to do instead.

**Tools**
- **`grep` finds files for a glob that starts with `./`**, or has `//` or `..` in it; `glob` and `grep` look into a linked directory when the pattern names it. A link to `~/.lol` named in a glob is no way to its keys any more.
- **MCP servers that send ids back as text work**, a tool an HTTP server adds later is found, its ping during a call is answered, and an answer with a wrong id is told.
- **`web` opens addresses such as `bücher.example`**, logs in with `https://user:password@host/`, reads pages of servers that close without a TLS goodbye, and gives up on an endless stream after 2 minutes. It no longer repeats the password of a URL in an error, a look or a saved page.
