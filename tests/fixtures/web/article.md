# Ring buffers in practice

A **ring buffer** keeps the *last* N items in fixed memory, which is exactly what a build log tail needs. See [the queues post](https://blog.example/posts/queues) and [the spec](https://example.org/spec#ring).

## Why the tail

Compilers print the error at the end & test runners print the summary last.

- Bounded memory
- O(1) push
  - no realloc

1. Fill
2. Wrap

```cpp
std::deque<std::string> tail;
tail.push_back(line);
```

> Keep the tail, not the head.

| Size | Cost |
| --- | --- |
| 50 KB | cheap |
| 2 GB \| log | 58 KB |

Inline `push_back` and an image: ![ring diagram](https://blog.example/img/ring.png)