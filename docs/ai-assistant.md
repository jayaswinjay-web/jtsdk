# JTS GO — Free AI assistant

The IDE and the online playground include a JTS-aware coding assistant. Inference runs on a Cloudflare Worker using Workers AI, so nothing runs on your computer.

- No sign-in
- No account
- No API key
- No local model download

## Limits

The gateway allows 15 requests per hour per IP address. When the limit is reached, wait and try again. The limit keeps the service free for everyone.

## What it can do

- Explain the current file
- Fix compiler errors from the IDE error list
- Answer questions about selected code
- Run the current program and explain its output
- Insert a completion at the caret
- Apply `<edit file="...">` blocks, compile the result and correct errors

## Gateway

The public endpoint is `https://jts-ai.jayaswin99.workers.dev`. It exposes `GET /models` and `POST /chat`. The IDE and playground call it with the current program as context.

The gateway stores only a rate-limit counter per IP in Cloudflare KV. It does not require user identity.
