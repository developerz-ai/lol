// batch (contracts § 3): the definition the model sees. The agent loop opens a batch into the
// calls it carries before anything runs (agent/batch.hpp), so this body answers only a caller that
// is no agent loop.

#include "lol/tools/builtin.hpp"

#include <format>

namespace lol::tools {

namespace {

boost::asio::awaitable<ToolResult> run_batch(const Args& /*args*/, Ctx& /*ctx*/) {
    co_return fail("batch: only an agent's loop opens a batch; send its calls one by one");
}

} // namespace

Tool batch_tool() {
    return Tool{
        .name = "batch",
        .description = "Many independent tool calls as one, not one per reply: reads run side by "
                       "side, the rest in order.",
        .schema = schema(std::format(R"({{
            "type": "object",
            "properties": {{
                "calls": {{
                    "type": "array", "maxItems": {},
                    "items": {{
                        "type": "object",
                        "properties": {{"tool": {{"type": "string"}}, "args": {{"type": "object"}}}},
                        "required": ["tool"]
                    }}
                }}
            }},
            "required": ["calls"]
        }})",
                                     kBatchMaxCalls)),
        .run = run_batch,
    };
}

} // namespace lol::tools
