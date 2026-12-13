// Free JTS GO AI gateway. Inference runs on Cloudflare Workers AI.
// Users need no account, no sign-in and no API key.

const MODEL = "@cf/qwen/qwen2.5-coder-32b-instruct";
const LIMIT = 15;
const WINDOW_SECONDS = 3600;

const SYSTEM = `You are a coding assistant for the JTS GO language.
JTS GO syntax: say(x) prints; ask(prompt) reads input; func name(a) ... end defines a function;
if cond / elif / else ... end; for i of 0 to n ... end; while cond ... end;
class Name ... end with func init(self, ...) and extends; try / catch e / finally / end;
throw "message"; lists [1,2,3], sets {1,2,3}, dicts {"k": 1}.
When changing a file, output one <edit file="name.jts">COMPLETE FILE</edit> block.
Be concise and correct.`;

const CORS = {
  "Access-Control-Allow-Origin": "*",
  "Access-Control-Allow-Methods": "GET, POST, OPTIONS",
  "Access-Control-Allow-Headers": "Content-Type",
};

function json(data, status = 200) {
  return new Response(JSON.stringify(data), {
    status,
    headers: { ...CORS, "content-type": "application/json" },
  });
}

export default {
  async fetch(request, env) {
    const url = new URL(request.url);
    if (request.method === "OPTIONS") return new Response(null, { headers: CORS });

    if (url.pathname === "/models") {
      return json({ models: [{ id: MODEL, name: "Qwen2.5 Coder 32B (free)" }] });
    }
    if (url.pathname !== "/chat" || request.method !== "POST") {
      return json({ error: "Use POST /chat" }, 404);
    }

    const ip = request.headers.get("CF-Connecting-IP") || "unknown";
    const key = "rate:" + ip;
    let state;
    try {
      state = JSON.parse(await env.JTS_AI_LIMITS.get(key) || "null");
    } catch (_) { state = null; }
    const now = Date.now();
    if (!state || now > state.reset) state = { count: 0, reset: now + WINDOW_SECONDS * 1000 };
    if (state.count >= LIMIT) {
      return json({ error: "Free hourly limit reached. Try again later." }, 429);
    }
    state.count++;
    await env.JTS_AI_LIMITS.put(key, JSON.stringify(state), { expirationTtl: WINDOW_SECONDS });

    let body;
    try { body = await request.json(); }
    catch (_) { return json({ error: "Invalid JSON" }, 400); }

    const incoming = Array.isArray(body.messages) ? body.messages : [];
    const messages = [{ role: "system", content: SYSTEM }]
      .concat(incoming.filter(m => m && (m.role === "user" || m.role === "assistant")))
      .slice(-14);

    try {
      const result = await env.AI.run(MODEL, {
        messages,
        max_tokens: 1200,
        temperature: 0.3,
      });
      const text = typeof result?.response === "string"
        ? result.response
        : (result?.result?.response || "");
      return json({ text, remaining: LIMIT - state.count });
    } catch (err) {
      return json({ error: String(err && err.message ? err.message : err) }, 502);
    }
  },
};
